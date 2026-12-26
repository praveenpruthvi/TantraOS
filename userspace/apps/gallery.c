/*
 * TantraOS Gallery, GTK 4 + libadwaita: the pictures in /data/user/Pictures
 * (and its folders), newest first, as a grid; tap one to see it, swipe left
 * or right for the next one.
 *
 * Memory, for 2 GB phones: the grid (GtkGridView) only makes cells for what
 * is on screen. Each cell loads a small thumbnail in a worker thread; a cell
 * scrolled away drops its thumbnail and cancels a load still running.
 * Thumbnails are kept as PNG files in $HOME/thumbnails (the app's own data),
 * so a large photo is decoded only once. The viewer decodes a picture at no
 * more than twice the screen's size, not the camera's full resolution.
 *
 * Needs the user-files permission (X-TantraOS-Permissions).
 */
#include <adwaita.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#include "tantraos-back.h"

#define ROOT "/data/user/Pictures"
#define THUMB_DP 128
#define CELL_MIN 112 /* smallest cell side; at least 3 columns */
#define VIEW_MAX_PX 2048
#define SWIPE_SPEED 300.0 /* px/s */

static GtkWindow *win;
static AdwNavigationView *nav;
static GListStore *store;	/* GFileInfo, newest first */
static GtkWidget *stack, *grid;
static char *thumb_dir;
static guint reload_timer;
static GPtrArray *monitors;
static GPtrArray *cells;	/* the grid's cell widgets, to resize them all */
static int cell_px = CELL_MIN, n_cols;

/* ---- finding pictures ---- */

/* By name: the image has no MIME database (shared-mime-info), so GIO cannot
 * tell a picture's type; gdk-pixbuf reads the real format from the file. */
static gboolean is_picture(GFileInfo *i)
{
	static const char *const ext[] = { ".jpg", ".jpeg", ".png", ".gif", ".webp", ".bmp", ".tif", ".tiff", NULL };
	if (g_file_info_get_is_hidden(i))
		return FALSE;
	g_autofree char *name = g_utf8_strdown(g_file_info_get_name(i), -1);
	for (int k = 0; ext[k]; k++)
		if (g_str_has_suffix(name, ext[k]))
			return TRUE;
	const char *ct = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
	return ct && g_str_has_prefix(ct, "image/");
}

static void changed_cb(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, gpointer d);

static void scan(GFile *dir, GPtrArray *out, int depth)
{
	g_autoptr(GFileEnumerator) en = g_file_enumerate_children(dir,
		"standard::name,standard::type,standard::fast-content-type,standard::is-hidden,time::modified",
		G_FILE_QUERY_INFO_NONE, NULL, NULL);
	if (!en)
		return;
	GFileMonitor *m = g_file_monitor_directory(dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (m) {
		g_signal_connect(m, "changed", G_CALLBACK(changed_cb), NULL);
		g_ptr_array_add(monitors, m);
	}
	GFileInfo *i;
	while ((i = g_file_enumerator_next_file(en, NULL, NULL))) {
		GFile *child = g_file_get_child(dir, g_file_info_get_name(i));
		if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY && depth < 4 &&
		    !g_file_info_get_is_hidden(i)) {
			scan(child, out, depth + 1);
		} else if (is_picture(i)) {
			g_file_info_set_attribute_object(i, "standard::file", G_OBJECT(child));
			g_ptr_array_add(out, g_object_ref(i));
		}
		g_object_unref(child);
		g_object_unref(i);
	}
}

static int newest_first(gconstpointer a, gconstpointer b)
{
	guint64 ta = g_file_info_get_attribute_uint64(*(GFileInfo **)a, G_FILE_ATTRIBUTE_TIME_MODIFIED);
	guint64 tb = g_file_info_get_attribute_uint64(*(GFileInfo **)b, G_FILE_ATTRIBUTE_TIME_MODIFIED);
	return ta < tb ? 1 : ta > tb ? -1 : 0;
}

static void reload(void)
{
	g_ptr_array_set_size(monitors, 0);
	g_autoptr(GPtrArray) found = g_ptr_array_new_with_free_func(g_object_unref);
	g_autoptr(GFile) root = g_file_new_for_path(ROOT);
	scan(root, found, 0);
	g_ptr_array_sort(found, newest_first);
	g_list_store_splice(store, 0, g_list_model_get_n_items(G_LIST_MODEL(store)), found->pdata, found->len);
	gtk_stack_set_visible_child_name(GTK_STACK(stack), found->len ? "grid" : "empty");
}

static gboolean reload_cb(gpointer d)
{
	(void)d;
	reload_timer = 0;
	reload();
	return G_SOURCE_REMOVE;
}

static void changed_cb(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, gpointer d)
{
	(void)m, (void)f, (void)o, (void)d;
	if (e == G_FILE_MONITOR_EVENT_CHANGED || e == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED)
		return; /* wait for CHANGES_DONE: a file still being written */
	if (reload_timer)
		g_source_remove(reload_timer);
	reload_timer = g_timeout_add(500, reload_cb, NULL); /* many files at once: one reload */
}

/* ---- loading pictures in a worker thread ---- */

struct load {
	char *path, *cache; /* cache: thumbnail PNG to read or write, or NULL (viewer) */
	int size;
};

static void load_free(gpointer p)
{
	struct load *l = p;
	g_free(l->path), g_free(l->cache), g_free(l);
}

static GdkTexture *texture_for(GdkPixbuf *pb)
{
	g_autoptr(GBytes) bytes = g_bytes_new(gdk_pixbuf_read_pixels(pb),
		(gsize)gdk_pixbuf_get_rowstride(pb) * (gdk_pixbuf_get_height(pb) - 1) +
		gdk_pixbuf_get_width(pb) * ((gdk_pixbuf_get_n_channels(pb) * gdk_pixbuf_get_bits_per_sample(pb) + 7) / 8));
	return gdk_memory_texture_new(gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb),
				      gdk_pixbuf_get_has_alpha(pb) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
				      bytes, gdk_pixbuf_get_rowstride(pb));
}

static void load_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	struct load *l = data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GdkPixbuf) pb = NULL;
	if (l->cache)
		pb = gdk_pixbuf_new_from_file(l->cache, NULL);
	if (!pb && !g_cancellable_is_cancelled(c)) {
		/* only ever scaled down: a small picture is not blown up to the screen's size */
		int w = 0, h = 0;
		gdk_pixbuf_get_file_info(l->path, &w, &h);
		g_autoptr(GdkPixbuf) raw = w > 0 && h > 0 && w <= l->size && h <= l->size
			? gdk_pixbuf_new_from_file(l->path, &err)
			: gdk_pixbuf_new_from_file_at_scale(l->path, l->size, l->size, TRUE, &err);
		if (raw)
			pb = gdk_pixbuf_apply_embedded_orientation(raw); /* camera pictures stored sideways */
		if (pb && l->cache) {
			g_autofree char *tmp = g_strconcat(l->cache, ".tmp", NULL);
			if (gdk_pixbuf_save(pb, tmp, "png", NULL, NULL))
				g_rename(tmp, l->cache);
		}
	}
	if (!pb) {
		g_task_return_error(t, err ? g_steal_pointer(&err)
					   : g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "cannot read"));
		return;
	}
	g_task_return_pointer(t, texture_for(pb), g_object_unref);
}

static void load_async(const char *path, const char *cache, int size, GCancellable *c, GAsyncReadyCallback cb,
		       gpointer data)
{
	struct load *l = g_new0(struct load, 1);
	l->path = g_strdup(path);
	l->cache = g_strdup(cache);
	l->size = size;
	GTask *t = g_task_new(NULL, c, cb, data);
	g_task_set_task_data(t, l, load_free);
	g_task_run_in_thread(t, load_thread);
	g_object_unref(t);
}

static char *thumb_path(GFileInfo *i, int size)
{
	GFile *f = G_FILE(g_file_info_get_attribute_object(i, "standard::file"));
	g_autofree char *uri = g_file_get_uri(f);
	g_autofree char *key = g_strdup_printf("%s %" G_GUINT64_FORMAT " %d", uri,
		g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED), size);
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, key, -1);
	return g_strdup_printf("%s/%s.png", thumb_dir, md5);
}

/* ---- grid cells ---- */

static void thumb_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src;
	g_autoptr(GError) err = NULL;
	GdkTexture *tex = g_task_propagate_pointer(G_TASK(res), &err);
	if (!tex)
		return; /* cancelled (the cell went away) or unreadable: leave it blank */
	gtk_picture_set_paintable(GTK_PICTURE(data), GDK_PAINTABLE(tex));
	g_object_unref(tex);
}

/* Square cells: the side follows the grid's width (gallery_resize). */
static void cell_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d)
{
	(void)f, (void)d;
	GtkWidget *pic = gtk_picture_new();
	gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_COVER);
	gtk_widget_set_overflow(pic, GTK_OVERFLOW_HIDDEN);
	gtk_widget_set_size_request(pic, cell_px, cell_px);
	gtk_widget_add_css_class(pic, "thumb");
	gtk_list_item_set_child(li, pic);
	g_ptr_array_add(cells, pic);
}

static void cell_teardown(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d)
{
	(void)f, (void)d;
	g_ptr_array_remove_fast(cells, gtk_list_item_get_child(li));
}

static void gallery_resize(GtkDrawingArea *da, int w, int h, gpointer d)
{
	(void)da, (void)h, (void)d;
	int cols = MAX(3, w / CELL_MIN), side = w / cols - 2; /* 1 px padding around each cell */
	if (cols == n_cols && side == cell_px)
		return;
	n_cols = cols;
	cell_px = side;
	gtk_grid_view_set_min_columns(GTK_GRID_VIEW(grid), cols);
	gtk_grid_view_set_max_columns(GTK_GRID_VIEW(grid), cols);
	for (guint i = 0; i < cells->len; i++)
		gtk_widget_set_size_request(cells->pdata[i], side, side);
}

static void cell_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d)
{
	(void)f, (void)d;
	GFileInfo *i = gtk_list_item_get_item(li);
	GtkWidget *pic = gtk_list_item_get_child(li);
	int size = THUMB_DP * gtk_widget_get_scale_factor(GTK_WIDGET(win));
	GFile *file = G_FILE(g_file_info_get_attribute_object(i, "standard::file"));
	g_autofree char *path = g_file_get_path(file);
	g_autofree char *cache = thumb_path(i, size);
	GCancellable *c = g_cancellable_new();
	g_object_set_data_full(G_OBJECT(li), "cancel", c, g_object_unref);
	load_async(path, cache, size, c, thumb_done, pic);
}

static void cell_unbind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d)
{
	(void)f, (void)d;
	GCancellable *c = g_object_get_data(G_OBJECT(li), "cancel");
	if (c)
		g_cancellable_cancel(c);
	g_object_set_data(G_OBJECT(li), "cancel", NULL);
	GtkWidget *pic = gtk_list_item_get_child(li);
	gtk_picture_set_paintable(GTK_PICTURE(pic), NULL);
}

/* ---- viewer ---- */

static struct {
	GtkWidget *pic, *title;
	AdwNavigationPage *page;
	GCancellable *cancel;
	guint pos;
} V;

static void view_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src, (void)data;
	g_autoptr(GError) err = NULL;
	GdkTexture *tex = g_task_propagate_pointer(G_TASK(res), &err);
	if (!tex) {
		if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED) && V.pic)
			gtk_picture_set_paintable(GTK_PICTURE(V.pic), NULL);
		return;
	}
	if (V.pic)
		gtk_picture_set_paintable(GTK_PICTURE(V.pic), GDK_PAINTABLE(tex));
	g_object_unref(tex);
}

static void view_show(guint pos)
{
	guint n = g_list_model_get_n_items(G_LIST_MODEL(store));
	if (!n) {
		adw_navigation_view_pop(nav);
		return;
	}
	V.pos = MIN(pos, n - 1);
	g_autoptr(GFileInfo) i = g_list_model_get_item(G_LIST_MODEL(store), V.pos);
	GFile *file = G_FILE(g_file_info_get_attribute_object(i, "standard::file"));
	g_autofree char *path = g_file_get_path(file);
	g_autofree char *sub = g_strdup_printf("%u of %u", V.pos + 1, n);
	adw_window_title_set_title(ADW_WINDOW_TITLE(V.title), g_file_info_get_name(i));
	adw_window_title_set_subtitle(ADW_WINDOW_TITLE(V.title), sub);
	if (V.cancel) {
		g_cancellable_cancel(V.cancel);
		g_clear_object(&V.cancel);
	}
	V.cancel = g_cancellable_new();
	int scale = gtk_widget_get_scale_factor(GTK_WIDGET(win));
	int screen = MAX(gtk_widget_get_width(GTK_WIDGET(win)), gtk_widget_get_height(GTK_WIDGET(win))) * scale;
	load_async(path, NULL, CLAMP(screen * 2, 512, VIEW_MAX_PX), V.cancel, view_done, NULL);
}

static void swipe_cb(GtkGestureSwipe *g, double vx, double vy, gpointer d)
{
	(void)g, (void)d;
	if (fabs(vx) < SWIPE_SPEED || fabs(vx) < fabs(vy))
		return;
	guint n = g_list_model_get_n_items(G_LIST_MODEL(store));
	if (vx < 0 && V.pos + 1 < n)
		view_show(V.pos + 1);
	else if (vx > 0 && V.pos > 0)
		view_show(V.pos - 1);
}

static void key_cb(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType st, gpointer d)
{
	(void)k, (void)code, (void)st, (void)d;
	guint n = g_list_model_get_n_items(G_LIST_MODEL(store));
	if (keyval == GDK_KEY_Right && V.pos + 1 < n)
		view_show(V.pos + 1);
	else if (keyval == GDK_KEY_Left && V.pos > 0)
		view_show(V.pos - 1);
}

static void delete_response(AdwAlertDialog *dlg, const char *response, gpointer d)
{
	(void)dlg, (void)d;
	if (strcmp(response, "delete"))
		return;
	g_autoptr(GFileInfo) i = g_list_model_get_item(G_LIST_MODEL(store), V.pos);
	GFile *file = G_FILE(g_file_info_get_attribute_object(i, "standard::file"));
	g_autoptr(GError) err = NULL;
	if (!g_file_delete(file, NULL, &err)) {
		g_warning("gallery: cannot delete: %s", err->message);
		return;
	}
	g_list_store_remove(store, V.pos);
	gtk_stack_set_visible_child_name(GTK_STACK(stack),
					 g_list_model_get_n_items(G_LIST_MODEL(store)) ? "grid" : "empty");
	view_show(V.pos);
}

static void delete_clicked(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	AdwDialog *dlg = adw_alert_dialog_new("Delete this picture?", "It is removed from the phone.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dlg), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dlg), "delete", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dlg), "cancel");
	g_signal_connect(dlg, "response", G_CALLBACK(delete_response), NULL);
	adw_dialog_present(dlg, GTK_WIDGET(win));
}

static void viewer_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	if (V.cancel) {
		g_cancellable_cancel(V.cancel);
		g_clear_object(&V.cancel);
	}
	V.pic = NULL; /* the page and its picture go away: the full-size picture is freed */
	V.page = NULL;
}

static void open_viewer(guint pos)
{
	V.pic = gtk_picture_new();
	gtk_picture_set_content_fit(GTK_PICTURE(V.pic), GTK_CONTENT_FIT_CONTAIN);
	gtk_widget_add_css_class(V.pic, "viewer");
	GtkGesture *swipe = gtk_gesture_swipe_new();
	g_signal_connect(swipe, "swipe", G_CALLBACK(swipe_cb), NULL);
	gtk_widget_add_controller(V.pic, GTK_EVENT_CONTROLLER(swipe));
	GtkEventController *keys = gtk_event_controller_key_new();
	g_signal_connect(keys, "key-pressed", G_CALLBACK(key_cb), NULL);

	GtkWidget *header = adw_header_bar_new();
	V.title = adw_window_title_new("", "");
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), V.title);
	GtkWidget *del = gtk_button_new_from_icon_name("user-trash-symbolic");
	gtk_widget_set_tooltip_text(del, "Delete picture");
	g_signal_connect(del, "clicked", G_CALLBACK(delete_clicked), NULL);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), del);
	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), V.pic);
	gtk_widget_add_controller(view, keys);
	V.page = adw_navigation_page_new(view, "Picture");
	g_signal_connect(V.page, "hidden", G_CALLBACK(viewer_hidden), NULL);
	adw_navigation_view_push(nav, V.page);
	view_show(pos);
}

static void grid_activate(GtkGridView *gv, guint pos, gpointer d)
{
	(void)gv, (void)d;
	open_viewer(pos);
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (win) {
		gtk_window_present(win);
		return;
	}
	g_mkdir_with_parents(ROOT, 0755);
	thumb_dir = g_build_filename(g_get_home_dir(), "thumbnails", NULL);
	g_mkdir_with_parents(thumb_dir, 0700);
	monitors = g_ptr_array_new_with_free_func(g_object_unref);
	cells = g_ptr_array_new();

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, ".thumb { background: alpha(currentColor, 0.08); }"
					       " .viewer { background: black; }"
					       " gridview > child { padding: 1px; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Gallery");
	gtk_window_set_default_size(win, 540, 1038);
	nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());

	store = g_list_store_new(G_TYPE_FILE_INFO);
	GtkListItemFactory *f = gtk_signal_list_item_factory_new();
	g_signal_connect(f, "setup", G_CALLBACK(cell_setup), NULL);
	g_signal_connect(f, "bind", G_CALLBACK(cell_bind), NULL);
	g_signal_connect(f, "unbind", G_CALLBACK(cell_unbind), NULL);
	g_signal_connect(f, "teardown", G_CALLBACK(cell_teardown), NULL);
	grid = gtk_grid_view_new(GTK_SELECTION_MODEL(gtk_no_selection_new(G_LIST_MODEL(g_object_ref(store)))), f);
	gtk_grid_view_set_min_columns(GTK_GRID_VIEW(grid), 3);
	gtk_grid_view_set_max_columns(GTK_GRID_VIEW(grid), 3);
	gtk_grid_view_set_single_click_activate(GTK_GRID_VIEW(grid), TRUE);
	g_signal_connect(grid, "activate", G_CALLBACK(grid_activate), NULL);
	GtkWidget *sw = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), grid);

	GtkWidget *empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "folder-pictures-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(empty), "No pictures");
	adw_status_page_set_description(ADW_STATUS_PAGE(empty), "Pictures in the Pictures folder show here.");

	/* an empty drawing area under the grid, only for its resize signal:
	 * the grid's width, from which the cells' size follows */
	GtkWidget *sizer = gtk_drawing_area_new();
	g_signal_connect(sizer, "resize", G_CALLBACK(gallery_resize), NULL);
	GtkWidget *overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(overlay), sizer);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), sw);

	stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(stack), overlay, "grid");
	gtk_stack_add_named(GTK_STACK(stack), empty, "empty");

	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), stack);
	adw_navigation_view_push(nav, adw_navigation_page_new(view, "Gallery"));
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), GTK_WIDGET(nav));
	reload();
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Gallery", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
