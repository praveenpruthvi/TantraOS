/*
 * TantraOS Files (PLAN.md M1.10), GTK 4 + libadwaita: browse the user's files
 * in /data/user, open text files and pictures, make folders, rename and
 * delete.
 *
 * Each folder is a page of an AdwNavigationView (back button and swipe back).
 * A folder is a GtkDirectoryList, which reads entries in the background and
 * follows changes, filtered (no hidden files) and sorted (folders first) and
 * shown in a GtkListView, which only creates rows for what is on screen.
 */
#include <adwaita.h>
#include <string.h>
#include <sys/statvfs.h>

#include "tantraos-back.h"

#define ROOT "/data/user"
#define VIEW_MAX (1024 * 1024) /* text files larger than this are not shown */
#define ATTRS "standard::name,standard::display-name,standard::type,standard::size,standard::is-hidden," \
	      "standard::fast-content-type,time::modified"

static GtkWindow *win;
static AdwNavigationView *nav;
static AdwToastOverlay *toasts;

static void toast(const char *msg)
{
	adw_toast_overlay_add_toast(toasts, adw_toast_new(msg));
}

static GFile *info_file(GFileInfo *i)
{
	return G_FILE(g_file_info_get_attribute_object(i, "standard::file"));
}

static gboolean is_dir(GFileInfo *i)
{
	return g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY;
}

static const char *icon_for(GFileInfo *i)
{
	if (is_dir(i)) {
		static const char *special[][2] = {
			{ "Documents", "folder-documents-symbolic" }, { "Downloads", "folder-download-symbolic" },
			{ "Music", "folder-music-symbolic" },	      { "Pictures", "folder-pictures-symbolic" },
			{ "Videos", "folder-videos-symbolic" },
		};
		for (unsigned k = 0; k < G_N_ELEMENTS(special); k++)
			if (!strcmp(g_file_info_get_name(i), special[k][0]))
				return special[k][1];
		return "folder-symbolic";
	}
	const char *ct = g_file_info_get_attribute_string(i, "standard::fast-content-type");
	if (ct && g_str_has_prefix(ct, "image/"))
		return "insert-image-symbolic";
	if (ct && g_str_has_prefix(ct, "audio/"))
		return "audio-volume-high-symbolic";
	if (ct && g_str_has_prefix(ct, "video/"))
		return "media-playback-start-symbolic";
	return "text-x-generic-symbolic";
}

static char *free_space(void)
{
	struct statvfs v;
	if (statvfs(ROOT, &v) < 0)
		return NULL;
	g_autofree char *f = g_format_size((guint64)v.f_bavail * v.f_frsize);
	return g_strdup_printf("%s free", f);
}

/* ---- delete, rename, new folder ---- */

static gboolean delete_tree(GFile *f, GError **err)
{
	g_autoptr(GFileEnumerator) e = g_file_enumerate_children(f, "standard::name,standard::type",
								 G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
	while (e) {
		GFileInfo *i;
		GFile *c;
		if (!g_file_enumerator_iterate(e, &i, &c, NULL, err))
			return FALSE;
		if (!i)
			break;
		if (is_dir(i) ? !delete_tree(c, err) : !g_file_delete(c, NULL, err))
			return FALSE;
	}
	return g_file_delete(f, NULL, err);
}

static gboolean name_ok(const char *s)
{
	return s[0] && strcmp(s, ".") && strcmp(s, "..") && !strchr(s, '/') && strlen(s) < 256;
}

static void name_changed(GtkEditable *e, gpointer d)
{
	adw_alert_dialog_set_response_enabled(ADW_ALERT_DIALOG(d), "ok", name_ok(gtk_editable_get_text(e)));
}

typedef void (*NameDone)(GFile *target, const char *name);

static void name_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)data;
	if (strcmp(response, "ok"))
		return;
	GtkEditable *e = g_object_get_data(G_OBJECT(d), "entry");
	NameDone done = g_object_get_data(G_OBJECT(d), "done");
	done(g_object_get_data(G_OBJECT(d), "target"), gtk_editable_get_text(e));
}

/* Asks for a name; calls done(target, name) when confirmed. */
static void ask_name(const char *heading, const char *initial, const char *ok, GFile *target, NameDone done)
{
	AdwAlertDialog *d = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, NULL));
	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	GtkWidget *e = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), "Name");
	gtk_editable_set_text(GTK_EDITABLE(e), initial ? initial : "");
	adw_entry_row_set_activates_default(ADW_ENTRY_ROW(e), TRUE);
	gtk_list_box_append(GTK_LIST_BOX(list), e);
	adw_alert_dialog_set_extra_child(d, list);
	adw_alert_dialog_add_responses(d, "cancel", "Cancel", "ok", ok, NULL);
	adw_alert_dialog_set_response_appearance(d, "ok", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_response_enabled(d, "ok", initial && name_ok(initial));
	adw_alert_dialog_set_default_response(d, "ok");
	adw_alert_dialog_set_close_response(d, "cancel");
	g_object_set_data(G_OBJECT(d), "entry", e);
	g_object_set_data(G_OBJECT(d), "done", done);
	g_object_set_data_full(G_OBJECT(d), "target", g_object_ref(target), g_object_unref);
	g_signal_connect(e, "changed", G_CALLBACK(name_changed), d);
	g_signal_connect(d, "response", G_CALLBACK(name_response), NULL);
	adw_dialog_present(ADW_DIALOG(d), GTK_WIDGET(win));
	gtk_widget_grab_focus(e);
}

static void make_folder(GFile *dir, const char *name)
{
	g_autoptr(GFile) f = g_file_get_child(dir, name);
	g_autoptr(GError) err = NULL;
	if (!g_file_make_directory(f, NULL, &err))
		toast(err->message);
}

static void rename_to(GFile *f, const char *name)
{
	g_autoptr(GError) err = NULL;
	g_autoptr(GFile) r = g_file_set_display_name(f, name, NULL, &err);
	if (!r)
		toast(err->message);
}

static void delete_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)data;
	if (strcmp(response, "delete"))
		return;
	g_autoptr(GError) err = NULL;
	GFile *f = g_object_get_data(G_OBJECT(d), "target");
	if (!delete_tree(f, &err))
		toast(err->message);
}

static void ask_delete(GFile *f)
{
	g_autofree char *name = g_file_get_basename(f);
	g_autofree char *h = g_strdup_printf("Delete “%s”?", name);
	AdwAlertDialog *d = ADW_ALERT_DIALOG(adw_alert_dialog_new(h, "It is deleted for good. Folders are deleted "
									  "with everything in them."));
	adw_alert_dialog_add_responses(d, "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(d, "delete", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_close_response(d, "cancel");
	g_object_set_data_full(G_OBJECT(d), "target", g_object_ref(f), g_object_unref);
	g_signal_connect(d, "response", G_CALLBACK(delete_response), NULL);
	adw_dialog_present(ADW_DIALOG(d), GTK_WIDGET(win));
}

/* "dir" actions of a folder page; the parameter is the file's path */
static void act_new_folder(GSimpleAction *a, GVariant *p, gpointer dir)
{
	(void)a, (void)p;
	ask_name("New folder", "", "Create", dir, make_folder);
}

static void act_rename(GSimpleAction *a, GVariant *p, gpointer d)
{
	(void)a, (void)d;
	g_autoptr(GFile) f = g_file_new_for_path(g_variant_get_string(p, NULL));
	g_autofree char *name = g_file_get_basename(f);
	ask_name("Rename", name, "Rename", f, rename_to);
}

static void act_delete(GSimpleAction *a, GVariant *p, gpointer d)
{
	(void)a, (void)d;
	g_autoptr(GFile) f = g_file_new_for_path(g_variant_get_string(p, NULL));
	ask_delete(f);
}

/* ---- viewer ---- */

static AdwNavigationPage *push(GtkWidget *content, const char *title, const char *subtitle, GtkWidget *end,
			       GActionGroup *actions)
{
	GtkWidget *header = adw_header_bar_new();
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), adw_window_title_new(title, subtitle ? subtitle : ""));
	if (end)
		adw_header_bar_pack_end(ADW_HEADER_BAR(header), end);
	GtkWidget *tv = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), content);
	if (actions) /* before the page is shown, so its buttons find their actions */
		gtk_widget_insert_action_group(tv, "dir", actions);
	AdwNavigationPage *page = adw_navigation_page_new(tv, title);
	adw_navigation_view_push(nav, page);
	return page;
}

static GtkWidget *cannot_show(const char *ct, const char *why)
{
	GtkWidget *s = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(s), "text-x-generic-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(s), "Cannot show this file");
	g_autofree char *desc = ct ? g_content_type_get_description(ct) : NULL;
	g_autofree char *t = g_strdup_printf("%s%s%s", desc ? desc : "", desc ? ". " : "", why);
	adw_status_page_set_description(ADW_STATUS_PAGE(s), t);
	return s;
}

/* By name as well: the image has no MIME database (shared-mime-info), so
 * GIO cannot tell a picture's type; gdk-pixbuf reads the real format. */
static gboolean is_picture(GFileInfo *i, const char *ct)
{
	static const char *const ext[] = { ".jpg", ".jpeg", ".png", ".gif", ".webp", ".bmp", ".tif", ".tiff", NULL };
	if (ct && g_str_has_prefix(ct, "image/"))
		return TRUE;
	g_autofree char *name = g_utf8_strdown(g_file_info_get_name(i), -1);
	for (int k = 0; ext[k]; k++)
		if (g_str_has_suffix(name, ext[k]))
			return TRUE;
	return FALSE;
}

static void open_file(GFileInfo *i)
{
	GFile *f = info_file(i);
	const char *ct = g_file_info_get_attribute_string(i, "standard::fast-content-type");
	g_autofree char *size = g_format_size(g_file_info_get_size(i));
	GtkWidget *content;
	if (is_picture(i, ct)) {
		content = gtk_picture_new_for_file(f);
		gtk_picture_set_content_fit(GTK_PICTURE(content), GTK_CONTENT_FIT_CONTAIN);
	} else if (g_file_info_get_size(i) > VIEW_MAX) {
		content = cannot_show(ct, "It is too large to show here.");
	} else {
		char *data = NULL;
		gsize len = 0;
		if (!g_file_load_contents(f, NULL, &data, &len, NULL, NULL) || !g_utf8_validate_len(data, len, NULL)) {
			content = cannot_show(ct, "There is no app for it yet.");
		} else {
			GtkWidget *tv = gtk_text_view_new();
			gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
			gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
			gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
			gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 12);
			gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 12);
			gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 12);
			gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), data, len);
			content = gtk_scrolled_window_new();
			gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(content), tv);
		}
		g_free(data);
	}
	push(content, g_file_info_get_display_name(i), size, NULL, NULL);
}

/* ---- folder pages ---- */

static int sort_cb(gconstpointer a, gconstpointer b, gpointer d)
{
	(void)d;
	GFileInfo *x = (GFileInfo *)a, *y = (GFileInfo *)b;
	if (is_dir(x) != is_dir(y))
		return is_dir(x) ? -1 : 1;
	g_autofree char *kx = g_utf8_casefold(g_file_info_get_display_name(x), -1);
	g_autofree char *ky = g_utf8_casefold(g_file_info_get_display_name(y), -1);
	return g_utf8_collate(kx, ky);
}

static gboolean filter_cb(gpointer item, gpointer d)
{
	(void)d;
	return !g_file_info_get_is_hidden(G_FILE_INFO(item));
}

static void row_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d)
{
	(void)f, (void)d;
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 6);
	gtk_widget_set_margin_top(box, 8);
	gtk_widget_set_margin_bottom(box, 8);
	GtkWidget *icon = gtk_image_new();
	gtk_image_set_icon_size(GTK_IMAGE(icon), GTK_ICON_SIZE_LARGE);
	GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand(texts, TRUE);
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	GtkWidget *name = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
	GtkWidget *sub = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(sub), 0);
	gtk_widget_add_css_class(sub, "dim-label");
	gtk_widget_add_css_class(sub, "caption");
	gtk_box_append(GTK_BOX(texts), name);
	gtk_box_append(GTK_BOX(texts), sub);
	GtkWidget *menu = gtk_menu_button_new();
	gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu), "view-more-symbolic");
	gtk_widget_add_css_class(menu, "flat");
	gtk_widget_set_valign(menu, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(box), icon);
	gtk_box_append(GTK_BOX(box), texts);
	gtk_box_append(GTK_BOX(box), menu);
	g_object_set_data(G_OBJECT(box), "icon", icon);
	g_object_set_data(G_OBJECT(box), "name", name);
	g_object_set_data(G_OBJECT(box), "sub", sub);
	g_object_set_data(G_OBJECT(box), "menu", menu);
	gtk_list_item_set_child(li, box);
}

static void row_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d)
{
	(void)f, (void)d;
	GFileInfo *i = gtk_list_item_get_item(li);
	GtkWidget *box = gtk_list_item_get_child(li);
	gtk_image_set_from_icon_name(g_object_get_data(G_OBJECT(box), "icon"), icon_for(i));
	gtk_label_set_text(g_object_get_data(G_OBJECT(box), "name"), g_file_info_get_display_name(i));
	g_autofree char *sub = NULL;
	g_autoptr(GDateTime) mt = g_file_info_get_modification_date_time(i);
	g_autofree char *date = mt ? g_date_time_format(mt, "%-d %b %Y") : g_strdup("");
	if (is_dir(i)) {
		sub = g_strdup_printf("Folder · %s", date);
	} else {
		g_autofree char *size = g_format_size(g_file_info_get_size(i));
		sub = g_strdup_printf("%s · %s", size, date);
	}
	gtk_label_set_text(g_object_get_data(G_OBJECT(box), "sub"), sub);

	g_autofree char *path = g_file_get_path(info_file(i));
	g_autoptr(GMenu) m = g_menu_new();
	g_autoptr(GMenuItem) rn = g_menu_item_new("Rename", NULL);
	g_menu_item_set_action_and_target_value(rn, "dir.rename", g_variant_new_string(path));
	g_menu_append_item(m, rn);
	g_autoptr(GMenuItem) del = g_menu_item_new("Delete", NULL);
	g_menu_item_set_action_and_target_value(del, "dir.delete", g_variant_new_string(path));
	g_menu_append_item(m, del);
	gtk_menu_button_set_menu_model(g_object_get_data(G_OBJECT(box), "menu"), G_MENU_MODEL(m));
}

static void push_folder(GFile *dir, const char *title);

static void row_activate(GtkListView *lv, guint pos, gpointer d)
{
	(void)d;
	GListModel *m = G_LIST_MODEL(gtk_list_view_get_model(lv));
	g_autoptr(GFileInfo) i = g_list_model_get_item(m, pos);
	if (is_dir(i))
		push_folder(info_file(i), g_file_info_get_display_name(i));
	else
		open_file(i);
}

/* list or "empty" page, depending on the number of (visible) entries */
static void update_empty(GListModel *m, guint pos, guint removed, guint added, gpointer stack)
{
	(void)pos, (void)removed, (void)added;
	gtk_stack_set_visible_child_name(stack, g_list_model_get_n_items(m) ? "list" : "empty");
}

static void push_folder(GFile *dir, const char *title)
{
	GtkDirectoryList *dl = gtk_directory_list_new(ATTRS, dir);
	GtkFilterListModel *fm = gtk_filter_list_model_new(G_LIST_MODEL(dl),
							   GTK_FILTER(gtk_custom_filter_new(filter_cb, NULL, NULL)));
	GtkSortListModel *sm = gtk_sort_list_model_new(G_LIST_MODEL(fm),
						       GTK_SORTER(gtk_custom_sorter_new(sort_cb, NULL, NULL)));
	GtkListItemFactory *fac = gtk_signal_list_item_factory_new();
	g_signal_connect(fac, "setup", G_CALLBACK(row_setup), NULL);
	g_signal_connect(fac, "bind", G_CALLBACK(row_bind), NULL);
	GtkWidget *lv = gtk_list_view_new(GTK_SELECTION_MODEL(gtk_no_selection_new(G_LIST_MODEL(sm))), fac);
	gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(lv), TRUE);
	gtk_widget_add_css_class(lv, "navigation-sidebar");
	g_signal_connect(lv, "activate", G_CALLBACK(row_activate), NULL);
	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), lv);

	GtkWidget *empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "folder-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(empty), "Empty folder");
	GtkWidget *stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(stack), scroll, "list");
	gtk_stack_add_named(GTK_STACK(stack), empty, "empty");
	g_signal_connect_object(sm, "items-changed", G_CALLBACK(update_empty), stack, 0);
	update_empty(G_LIST_MODEL(sm), 0, 0, 0, stack);

	GtkWidget *add = gtk_button_new_from_icon_name("folder-new-symbolic");
	gtk_widget_set_tooltip_text(add, "New folder");
	gtk_actionable_set_action_name(GTK_ACTIONABLE(add), "dir.new-folder");

	g_autoptr(GFile) r = g_file_new_for_path(ROOT);
	gboolean root = g_file_equal(dir, r);
	g_autofree char *free_s = root ? free_space() : NULL;
	g_autofree char *rel = NULL;
	if (!root) {
		g_autofree char *p = g_file_get_relative_path(r, dir);
		rel = g_strdup_printf("Files/%s", p ? p : "");
	}
	/* the folder's actions; the action group keeps the folder alive */
	GSimpleActionGroup *ag = g_simple_action_group_new();
	const GActionEntry entries[] = {
		{ .name = "new-folder", .activate = act_new_folder },
		{ .name = "rename", .activate = act_rename, .parameter_type = "s" },
		{ .name = "delete", .activate = act_delete, .parameter_type = "s" },
	};
	g_object_set_data_full(G_OBJECT(ag), "dir", g_object_ref(dir), g_object_unref);
	g_action_map_add_action_entries(G_ACTION_MAP(ag), entries, G_N_ELEMENTS(entries), dir);
	push(stack, title, root ? free_s : rel, add, G_ACTION_GROUP(ag));
	g_object_unref(ag);
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (win) {
		gtk_window_present(win);
		return;
	}
	g_mkdir_with_parents(ROOT, 0755);
	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Files");
	gtk_window_set_default_size(win, 540, 1038);
	nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());
	toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
	adw_toast_overlay_set_child(toasts, GTK_WIDGET(nav));
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), GTK_WIDGET(toasts));
	g_autoptr(GFile) root = g_file_new_for_path(ROOT);
	push_folder(root, "Files");
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Files", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
