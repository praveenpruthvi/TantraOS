/*
 * TantraOS Notes, GTK 4 + libadwaita: plain-text notes.
 *
 * Each note is a text file in $HOME/notes (the app's own data,
 * /data/appdata/org.tantraos.apps.Notes, inside its sandbox); its first line
 * is its title. The list shows the newest first. A note saves itself a
 * moment after the last change, when it is closed and when the app quits; a
 * note left empty is removed.
 */
#include <adwaita.h>
#include <glib/gstdio.h>
#include <string.h>

#include <tantraos/back.h>
#include <tantraos/clock.h>

#define SAVE_DELAY_MS 800

static GtkWindow *win;
static AdwNavigationView *nav;
static GtkWidget *list, *list_stack;
static char *dir;

struct note {
	char *path;		/* NULL until something is typed */
	GtkTextBuffer *buf;
	guint save_timer;
	gboolean dirty;
};
static struct note *open_note;

static char *buffer_text(GtkTextBuffer *b)
{
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(b, &s, &e);
	return gtk_text_buffer_get_text(b, &s, &e, FALSE);
}

static char *title_of(const char *text)
{
	while (*text == '\n' || *text == ' ')
		text++;
	const char *nl = strchr(text, '\n');
	char *t = nl ? g_strndup(text, nl - text) : g_strdup(text);
	g_strstrip(t);
	if (g_utf8_strlen(t, -1) > 60) {
		char *cut = g_utf8_substring(t, 0, 60);
		g_free(t);
		t = cut;
	}
	return t;
}

static void note_save(struct note *n)
{
	if (n->save_timer) {
		g_source_remove(n->save_timer);
		n->save_timer = 0;
	}
	if (!n->dirty)
		return;
	n->dirty = FALSE;
	g_autofree char *text = buffer_text(n->buf);
	g_autofree char *stripped = g_strstrip(g_strdup(text));
	if (!stripped[0]) {
		if (n->path)
			g_unlink(n->path);
		g_clear_pointer(&n->path, g_free);
		return;
	}
	if (!n->path)
		n->path = g_strdup_printf("%s/%" G_GINT64_FORMAT ".txt", dir, g_get_real_time() / 1000);
	g_autoptr(GError) err = NULL;
	if (!g_file_set_contents(n->path, text, -1, &err))
		g_warning("notes: cannot save %s: %s", n->path, err->message);
}

static gboolean save_cb(gpointer d)
{
	struct note *n = d;
	n->save_timer = 0;
	note_save(n);
	return G_SOURCE_REMOVE;
}

static void changed_cb(GtkTextBuffer *b, gpointer d)
{
	(void)b;
	struct note *n = d;
	n->dirty = TRUE;
	if (n->save_timer)
		g_source_remove(n->save_timer);
	n->save_timer = g_timeout_add(SAVE_DELAY_MS, save_cb, n);
}

static void note_free(struct note *n)
{
	note_save(n);
	g_signal_handlers_disconnect_by_data(n->buf, n);
	g_object_unref(n->buf);
	g_free(n->path);
	g_free(n);
	if (open_note == n)
		open_note = NULL;
}

/* ---- list ---- */

static void open_editor(const char *path);

static int newest_first(gconstpointer a, gconstpointer b)
{
	gint64 ta = g_file_info_get_attribute_uint64(*(GFileInfo **)a, G_FILE_ATTRIBUTE_TIME_MODIFIED);
	gint64 tb = g_file_info_get_attribute_uint64(*(GFileInfo **)b, G_FILE_ATTRIBUTE_TIME_MODIFIED);
	return ta < tb ? 1 : ta > tb ? -1 : 0;
}

static void row_activated(GtkListBox *lb, GtkListBoxRow *row, gpointer d)
{
	(void)lb, (void)d;
	open_editor(g_object_get_data(G_OBJECT(row), "path"));
}

static char *when(guint64 secs)
{
	g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(secs);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	if (g_date_time_get_year(t) == g_date_time_get_year(now) &&
	    g_date_time_get_day_of_year(t) == g_date_time_get_day_of_year(now))
		return g_date_time_format(t, tantraos_clock_24h() ? "%H:%M" : "%-I:%M %p");
	if (g_date_time_get_year(t) == g_date_time_get_year(now))
		return g_date_time_format(t, "%-d %b");
	return g_date_time_format(t, "%-d %b %Y");
}

static void reload(void)
{
	gtk_list_box_remove_all(GTK_LIST_BOX(list));
	g_autoptr(GFile) d = g_file_new_for_path(dir);
	g_autoptr(GFileEnumerator) en = g_file_enumerate_children(d, "standard::name,time::modified",
								   G_FILE_QUERY_INFO_NONE, NULL, NULL);
	g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);
	GFileInfo *i;
	while (en && (i = g_file_enumerator_next_file(en, NULL, NULL))) {
		if (g_str_has_suffix(g_file_info_get_name(i), ".txt"))
			g_ptr_array_add(items, i);
		else
			g_object_unref(i);
	}
	g_ptr_array_sort(items, newest_first);
	for (guint k = 0; k < items->len; k++) {
		GFileInfo *fi = items->pdata[k];
		g_autofree char *path = g_build_filename(dir, g_file_info_get_name(fi), NULL);
		g_autofree char *text = NULL;
		if (!g_file_get_contents(path, &text, NULL, NULL))
			continue;
		g_autofree char *title = title_of(text);
		const char *rest = strchr(text, '\n');
		g_autofree char *snippet = rest ? title_of(rest) : g_strdup("");
		g_autofree char *date = when(g_file_info_get_attribute_uint64(fi, G_FILE_ATTRIBUTE_TIME_MODIFIED));
		g_autofree char *sub = snippet[0] ? g_strdup_printf("%s  %s", date, snippet) : g_strdup(date);
		GtkWidget *row = adw_action_row_new();
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub);
		adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 1);
		adw_action_row_set_title_lines(ADW_ACTION_ROW(row), 1);
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
		g_object_set_data_full(G_OBJECT(row), "path", g_strdup(path), g_free);
		gtk_list_box_append(GTK_LIST_BOX(list), row);
	}
	gtk_stack_set_visible_child_name(GTK_STACK(list_stack), items->len ? "list" : "empty");
}

/* ---- editor ---- */

static void editor_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p;
	note_free(d);
	reload();
}

static void delete_response(AdwAlertDialog *dlg, const char *response, gpointer d)
{
	(void)dlg;
	struct note *n = d;
	if (strcmp(response, "delete"))
		return;
	g_signal_handlers_block_by_func(n->buf, changed_cb, n);
	gtk_text_buffer_set_text(n->buf, "", -1);
	g_signal_handlers_unblock_by_func(n->buf, changed_cb, n);
	n->dirty = TRUE; /* saving an empty note removes it */
	adw_navigation_view_pop(nav);
}

static void delete_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	AdwDialog *dlg = adw_alert_dialog_new("Delete this note?", "It cannot be brought back.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dlg), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dlg), "delete", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dlg), "cancel");
	g_signal_connect(dlg, "response", G_CALLBACK(delete_response), d);
	adw_dialog_present(dlg, GTK_WIDGET(win));
}

static void open_editor(const char *path)
{
	struct note *n = g_new0(struct note, 1);
	n->buf = gtk_text_buffer_new(NULL);
	g_autofree char *text = NULL;
	if (path && g_file_get_contents(path, &text, NULL, NULL)) {
		n->path = g_strdup(path);
		gtk_text_buffer_set_text(n->buf, text, -1);
		GtkTextIter start;
		gtk_text_buffer_get_start_iter(n->buf, &start);
		gtk_text_buffer_place_cursor(n->buf, &start);
	}
	g_signal_connect(n->buf, "changed", G_CALLBACK(changed_cb), n);
	open_note = n;

	GtkWidget *tv = gtk_text_view_new_with_buffer(n->buf);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 16);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 16);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 12);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 12);
	gtk_text_view_set_input_hints(GTK_TEXT_VIEW(tv), GTK_INPUT_HINT_SPELLCHECK | GTK_INPUT_HINT_UPPERCASE_SENTENCES);
	gtk_widget_add_css_class(tv, "note-text");
	GtkWidget *sw = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), tv);
	gtk_widget_set_vexpand(sw, TRUE);

	GtkWidget *header = adw_header_bar_new();
	GtkWidget *del = gtk_button_new_from_icon_name("user-trash-symbolic");
	gtk_widget_set_tooltip_text(del, "Delete note");
	g_signal_connect(del, "clicked", G_CALLBACK(delete_clicked), n);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), del);
	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), sw);
	AdwNavigationPage *page = adw_navigation_page_new(view, path ? "Note" : "New note");
	g_signal_connect(page, "hidden", G_CALLBACK(editor_hidden), n);
	adw_navigation_view_push(nav, page);
	gtk_widget_grab_focus(tv);
}

static void new_clicked(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	open_editor(NULL);
}

static gboolean close_request(GtkWindow *w, gpointer d)
{
	(void)w, (void)d;
	if (open_note)
		note_save(open_note);
	return FALSE;
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (win) {
		gtk_window_present(win);
		return;
	}
	dir = g_build_filename(g_get_home_dir(), "notes", NULL);
	g_mkdir_with_parents(dir, 0700);

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, ".note-text { font-size: 1.1em; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Notes");
	gtk_window_set_default_size(win, 540, 1038);
	g_signal_connect(win, "close-request", G_CALLBACK(close_request), NULL);
	nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());

	list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	gtk_widget_set_valign(list, GTK_ALIGN_START);
	g_signal_connect(list, "row-activated", G_CALLBACK(row_activated), NULL);
	GtkWidget *clamp = adw_clamp_new();
	adw_clamp_set_child(ADW_CLAMP(clamp), list);
	gtk_widget_set_margin_top(clamp, 12);
	gtk_widget_set_margin_bottom(clamp, 12);
	gtk_widget_set_margin_start(clamp, 12);
	gtk_widget_set_margin_end(clamp, 12);
	GtkWidget *sw = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), clamp);

	GtkWidget *empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "text-x-generic-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(empty), "No notes");
	adw_status_page_set_description(ADW_STATUS_PAGE(empty), "Tap + to write one.");

	list_stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(list_stack), sw, "list");
	gtk_stack_add_named(GTK_STACK(list_stack), empty, "empty");

	GtkWidget *header = adw_header_bar_new();
	GtkWidget *add = gtk_button_new_from_icon_name("list-add-symbolic");
	gtk_widget_set_tooltip_text(add, "New note");
	g_signal_connect(add, "clicked", G_CALLBACK(new_clicked), NULL);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), add);
	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), list_stack);
	adw_navigation_view_push(nav, adw_navigation_page_new(view, "Notes"));

	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), GTK_WIDGET(nav));
	reload();
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Notes", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
