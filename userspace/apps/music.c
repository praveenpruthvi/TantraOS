/*
 * TantraOS Music: plays the songs in the Music folder (/data/user/Music and
 * its folders). One list, newest first or by name; tap a song to play it, and
 * the player bar at the bottom pauses, skips and seeks. Playback is GStreamer's
 * playbin (audio only) to the sound card through ALSA.
 *
 * A song's title and artist come from its tags once it plays; before that the
 * list shows the file name and the folder it is in (reading every file's tags
 * up front would cost time and memory on a 2 GB phone).
 *
 * Music stops when the window closes. Playing on with the screen off waits for
 * app wakelocks (M5.4): tantraos-powerd may suspend the phone.
 */
#include <adwaita.h>
#include <glib/gstdio.h>
#include <gst/gst.h>

#include "tantraos-back.h"

#define ROOT "/data/user/Music"
#define MAX_DEPTH 4

enum { PLAY_FLAG_AUDIO = 1 << 1, PLAY_FLAG_SOFT_VOLUME = 1 << 4 };

static GtkWindow *win;
static GtkWidget *stack, *list, *bar, *title_label, *artist_label, *play_button, *scale, *pos_label, *dur_label;
static GPtrArray *songs; /* char * paths, in list order */
static int current = -1;
static GstElement *player;
static gboolean playing, seeking_by_user;
static guint tick_id;
static GPtrArray *monitors;
static guint rescan_id;

static gboolean is_song(const char *name)
{
	static const char *const ext[] = { ".mp3", ".ogg", ".oga", ".opus", ".flac", ".wav", NULL };
	g_autofree char *l = g_ascii_strdown(name, -1);
	for (int i = 0; ext[i]; i++)
		if (g_str_has_suffix(l, ext[i]))
			return TRUE;
	return FALSE;
}

static char *song_title(const char *path)
{
	g_autofree char *base = g_path_get_basename(path);
	char *dot = strrchr(base, '.');
	if (dot)
		*dot = 0;
	g_strdelimit(base, "_", ' ');
	return g_strdup(base);
}

static char *song_folder(const char *path)
{
	g_autofree char *dir = g_path_get_dirname(path);
	if (!strcmp(dir, ROOT))
		return g_strdup("Music");
	return g_path_get_basename(dir);
}

/* ---- the library ---- */

struct found {
	char *path;
	char *key; /* sort key: folder then title, folded */
};

static void rescan(void);

static void dir_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, gpointer d)
{
	(void)m;
	(void)f;
	(void)o;
	(void)d;
	if (e == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || e == G_FILE_MONITOR_EVENT_CREATED ||
	    e == G_FILE_MONITOR_EVENT_DELETED || e == G_FILE_MONITOR_EVENT_MOVED_IN || e == G_FILE_MONITOR_EVENT_MOVED_OUT)
		rescan();
}

static void scan_dir(const char *dir, int depth, GArray *out)
{
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	if (!d)
		return;
	g_autoptr(GFile) gf = g_file_new_for_path(dir);
	GFileMonitor *m = g_file_monitor_directory(gf, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (m) {
		g_signal_connect(m, "changed", G_CALLBACK(dir_changed), NULL);
		g_ptr_array_add(monitors, m);
	}
	const char *name;
	while ((name = g_dir_read_name(d))) {
		if (name[0] == '.')
			continue;
		g_autofree char *p = g_build_filename(dir, name, NULL);
		if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
			if (depth < MAX_DEPTH)
				scan_dir(p, depth + 1, out);
		} else if (is_song(name)) {
			g_autofree char *folder = song_folder(p), *title = song_title(p);
			g_autofree char *k = g_strdup_printf("%s\x01%s", folder, title);
			struct found f = { g_strdup(p), g_utf8_collate_key_for_filename(k, -1) };
			g_array_append_val(out, f);
		}
	}
}

static int found_cmp(gconstpointer a, gconstpointer b)
{
	return strcmp(((const struct found *)a)->key, ((const struct found *)b)->key);
}

static void mark_current(void)
{
	for (int i = 0;; i++) {
		GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), i);
		if (!row)
			break;
		GtkWidget *icon = g_object_get_data(G_OBJECT(row), "icon");
		gtk_image_set_from_icon_name(GTK_IMAGE(icon), i == current ? (playing ? "media-playback-start-symbolic"
										      : "media-playback-pause-symbolic")
									    : "folder-music-symbolic");
		if (i == current)
			gtk_widget_add_css_class(GTK_WIDGET(row), "now-playing");
		else
			gtk_widget_remove_css_class(GTK_WIDGET(row), "now-playing");
	}
}

static gboolean do_rescan(gpointer d)
{
	(void)d;
	rescan_id = 0;
	g_autofree char *playing_path = current >= 0 ? g_strdup(g_ptr_array_index(songs, current)) : NULL;
	g_ptr_array_set_size(monitors, 0);
	GArray *found = g_array_new(FALSE, FALSE, sizeof(struct found));
	g_mkdir_with_parents(ROOT, 0755);
	scan_dir(ROOT, 0, found);
	g_array_sort(found, found_cmp);

	g_ptr_array_set_size(songs, 0);
	gtk_list_box_remove_all(GTK_LIST_BOX(list));
	current = -1;
	for (guint i = 0; i < found->len; i++) {
		struct found *f = &g_array_index(found, struct found, i);
		g_ptr_array_add(songs, f->path);
		if (playing_path && !strcmp(playing_path, f->path))
			current = (int)i;
		g_autofree char *title = song_title(f->path), *folder = song_folder(f->path);
		GtkWidget *row = adw_action_row_new();
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), folder);
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
		GtkWidget *icon = gtk_image_new_from_icon_name("folder-music-symbolic");
		adw_action_row_add_prefix(ADW_ACTION_ROW(row), icon);
		g_object_set_data(G_OBJECT(row), "icon", icon);
		gtk_list_box_append(GTK_LIST_BOX(list), row);
		g_free(f->key);
	}
	g_array_free(found, TRUE);
	if (playing_path && current < 0 && player) { /* the song playing was deleted */
		gst_element_set_state(player, GST_STATE_NULL);
		playing = FALSE;
		gtk_widget_set_visible(bar, FALSE);
	}
	mark_current();
	gtk_stack_set_visible_child_name(GTK_STACK(stack), songs->len ? "list" : "empty");
	return G_SOURCE_REMOVE;
}

static void rescan(void)
{
	if (!rescan_id)
		rescan_id = g_timeout_add(300, do_rescan, NULL);
}

/* ---- playback ---- */

static char *clock_text(gint64 ns)
{
	if (ns < 0)
		return g_strdup("–:––");
	gint64 s = ns / GST_SECOND;
	return s >= 3600 ? g_strdup_printf("%" G_GINT64_FORMAT ":%02d:%02d", s / 3600, (int)(s / 60 % 60), (int)(s % 60))
			 : g_strdup_printf("%d:%02d", (int)(s / 60), (int)(s % 60));
}

static gboolean tick(gpointer d)
{
	(void)d;
	gint64 pos = -1, dur = -1;
	if (!player)
		return G_SOURCE_CONTINUE;
	gst_element_query_position(player, GST_FORMAT_TIME, &pos);
	gst_element_query_duration(player, GST_FORMAT_TIME, &dur);
	g_autofree char *p = clock_text(pos), *t = clock_text(dur);
	gtk_label_set_text(GTK_LABEL(pos_label), p);
	gtk_label_set_text(GTK_LABEL(dur_label), t);
	if (!seeking_by_user && dur > 0 && pos >= 0) {
		gtk_range_set_range(GTK_RANGE(scale), 0, (double)dur / GST_SECOND);
		gtk_range_set_value(GTK_RANGE(scale), (double)pos / GST_SECOND);
	}
	return G_SOURCE_CONTINUE;
}

static void set_playing(gboolean p)
{
	playing = p;
	gst_element_set_state(player, p ? GST_STATE_PLAYING : GST_STATE_PAUSED);
	gtk_button_set_icon_name(GTK_BUTTON(play_button), p ? "media-playback-pause-symbolic" : "media-playback-start-symbolic");
	gtk_widget_set_tooltip_text(play_button, p ? "Pause" : "Play");
	if (p && !tick_id)
		tick_id = g_timeout_add(500, tick, NULL);
	else if (!p && tick_id) {
		g_source_remove(tick_id);
		tick_id = 0;
		tick(NULL);
	}
	mark_current();
}

static void play_index(int i)
{
	if (i < 0 || i >= (int)songs->len)
		return;
	current = i;
	const char *path = g_ptr_array_index(songs, i);
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	gst_element_set_state(player, GST_STATE_NULL);
	g_object_set(player, "uri", uri, NULL);
	g_autofree char *title = song_title(path), *folder = song_folder(path);
	gtk_label_set_text(GTK_LABEL(title_label), title);
	gtk_label_set_text(GTK_LABEL(artist_label), folder);
	gtk_range_set_value(GTK_RANGE(scale), 0);
	gtk_widget_set_visible(bar, TRUE);
	set_playing(TRUE);
	GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), i);
	if (row)
		gtk_widget_grab_focus(GTK_WIDGET(row));
}

static void on_tags(GstTagList *tags)
{
	g_autofree char *title = NULL, *artist = NULL;
	if (gst_tag_list_get_string(tags, GST_TAG_TITLE, &title) && *title)
		gtk_label_set_text(GTK_LABEL(title_label), title);
	if (gst_tag_list_get_string(tags, GST_TAG_ARTIST, &artist) && *artist)
		gtk_label_set_text(GTK_LABEL(artist_label), artist);
}

static gboolean bus_message(GstBus *bus, GstMessage *m, gpointer d)
{
	(void)bus;
	(void)d;
	switch (GST_MESSAGE_TYPE(m)) {
	case GST_MESSAGE_EOS:
		if (current + 1 < (int)songs->len)
			play_index(current + 1);
		else {
			set_playing(FALSE);
			gst_element_seek_simple(player, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, 0);
		}
		break;
	case GST_MESSAGE_ERROR: {
		g_autoptr(GError) err = NULL;
		g_autofree char *dbg = NULL;
		gst_message_parse_error(m, &err, &dbg);
		g_message("cannot play: %s (%s)", err->message, dbg ? dbg : "");
		set_playing(FALSE);
		gst_element_set_state(player, GST_STATE_NULL);
		gtk_label_set_text(GTK_LABEL(artist_label), "Can't play this song");
		break;
	}
	case GST_MESSAGE_TAG: {
		GstTagList *tags = NULL;
		gst_message_parse_tag(m, &tags);
		on_tags(tags);
		gst_tag_list_unref(tags);
		break;
	}
	default:
		break;
	}
	return G_SOURCE_CONTINUE;
}

static void row_activated(GtkListBox *lb, GtkListBoxRow *row, gpointer d)
{
	(void)lb;
	(void)d;
	int i = gtk_list_box_row_get_index(row);
	if (i == current)
		set_playing(!playing);
	else
		play_index(i);
}

static void play_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	(void)d;
	if (current >= 0)
		set_playing(!playing);
}

static void prev_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	(void)d;
	gint64 pos = 0;
	gst_element_query_position(player, GST_FORMAT_TIME, &pos);
	if (pos > 3 * GST_SECOND || current == 0) /* like other players: back to the start first */
		gst_element_seek_simple(player, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0);
	else
		play_index(current - 1);
}

static void next_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	(void)d;
	if (current + 1 < (int)songs->len)
		play_index(current + 1);
}

static gboolean scale_change(GtkRange *r, GtkScrollType t, double v, gpointer d)
{
	(void)r;
	(void)t;
	(void)d;
	gst_element_seek_simple(player, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
				(gint64)(MAX(v, 0) * GST_SECOND));
	return FALSE;
}

static void drag_begin(GtkGestureDrag *g, double x, double y, gpointer d)
{
	(void)g;
	(void)x;
	(void)y;
	(void)d;
	seeking_by_user = TRUE;
}

static void drag_end(GtkGestureDrag *g, double x, double y, gpointer d)
{
	(void)g;
	(void)x;
	(void)y;
	(void)d;
	seeking_by_user = FALSE;
}

static gboolean key_pressed(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType mods, gpointer d)
{
	(void)k;
	(void)code;
	(void)mods;
	(void)d;
	if (keyval == GDK_KEY_AudioPlay || keyval == GDK_KEY_AudioPause) {
		play_clicked(NULL, NULL);
		return TRUE;
	}
	if (keyval == GDK_KEY_AudioNext) {
		next_clicked(NULL, NULL);
		return TRUE;
	}
	if (keyval == GDK_KEY_AudioPrev) {
		prev_clicked(NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *icon_button(const char *icon, const char *tip, GCallback cb)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_add_css_class(b, "flat");
	gtk_widget_add_css_class(b, "circular");
	g_signal_connect(b, "clicked", cb, NULL);
	return b;
}

static GtkWidget *build_bar(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	gtk_widget_set_margin_top(box, 6);
	gtk_widget_set_margin_bottom(box, 10);
	title_label = gtk_label_new("");
	gtk_widget_add_css_class(title_label, "heading");
	gtk_label_set_ellipsize(GTK_LABEL(title_label), PANGO_ELLIPSIZE_END);
	artist_label = gtk_label_new("");
	gtk_widget_add_css_class(artist_label, "dim-label");
	gtk_label_set_ellipsize(GTK_LABEL(artist_label), PANGO_ELLIPSIZE_END);

	GtkWidget *seek = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	pos_label = gtk_label_new("0:00");
	dur_label = gtk_label_new("–:––");
	gtk_widget_add_css_class(pos_label, "caption");
	gtk_widget_add_css_class(pos_label, "numeric");
	gtk_widget_add_css_class(dur_label, "caption");
	gtk_widget_add_css_class(dur_label, "numeric");
	scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 1);
	gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
	gtk_widget_set_hexpand(scale, TRUE);
	g_signal_connect(scale, "change-value", G_CALLBACK(scale_change), NULL);
	GtkGesture *drag = gtk_gesture_drag_new();
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drag), GTK_PHASE_CAPTURE);
	g_signal_connect(drag, "drag-begin", G_CALLBACK(drag_begin), NULL);
	g_signal_connect(drag, "drag-end", G_CALLBACK(drag_end), NULL);
	gtk_widget_add_controller(scale, GTK_EVENT_CONTROLLER(drag));
	gtk_box_append(GTK_BOX(seek), pos_label);
	gtk_box_append(GTK_BOX(seek), scale);
	gtk_box_append(GTK_BOX(seek), dur_label);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
	gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
	play_button = icon_button("media-playback-start-symbolic", "Play", G_CALLBACK(play_clicked));
	gtk_widget_remove_css_class(play_button, "flat");
	gtk_widget_add_css_class(play_button, "suggested-action");
	gtk_widget_add_css_class(play_button, "play-button");
	gtk_box_append(GTK_BOX(buttons), icon_button("go-previous-symbolic", "Previous", G_CALLBACK(prev_clicked)));
	gtk_box_append(GTK_BOX(buttons), play_button);
	gtk_box_append(GTK_BOX(buttons), icon_button("go-next-symbolic", "Next", G_CALLBACK(next_clicked)));

	gtk_box_append(GTK_BOX(box), title_label);
	gtk_box_append(GTK_BOX(box), artist_label);
	gtk_box_append(GTK_BOX(box), seek);
	gtk_box_append(GTK_BOX(box), buttons);
	return box;
}

static void shutdown_cb(GApplication *app, gpointer d)
{
	(void)app;
	(void)d;
	if (player) {
		gst_element_set_state(player, GST_STATE_NULL);
		gst_object_unref(player);
		player = NULL;
	}
}

static void activate(GtkApplication *app, gpointer d)
{
	(void)d;
	if (win) {
		gtk_window_present(win);
		return;
	}
	songs = g_ptr_array_new_with_free_func(g_free);
	monitors = g_ptr_array_new_with_free_func(g_object_unref);

	player = gst_element_factory_make("playbin", "player");
	if (player) {
		g_object_set(player, "flags", PLAY_FLAG_AUDIO | PLAY_FLAG_SOFT_VOLUME, NULL);
		GstBus *bus = gst_element_get_bus(player);
		gst_bus_add_watch(bus, bus_message, NULL);
		gst_object_unref(bus);
	} else
		g_warning("GStreamer's playbin is missing");

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, ".play-button { min-width: 56px; min-height: 56px; }"
					       "row.now-playing { font-weight: bold; }"
					       ".player-bar { border-top: 1px solid alpha(currentColor, 0.15); }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Music");
	gtk_window_set_default_size(win, 540, 1038);
	GtkEventController *keys = gtk_event_controller_key_new();
	g_signal_connect(keys, "key-pressed", G_CALLBACK(key_pressed), NULL);
	gtk_widget_add_controller(GTK_WIDGET(win), keys);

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
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "folder-music-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(empty), "No music");
	adw_status_page_set_description(ADW_STATUS_PAGE(empty), "Put songs in the Music folder (MP3, Ogg, Opus, FLAC or WAV).");

	stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(stack), sw, "list");
	gtk_stack_add_named(GTK_STACK(stack), empty, "empty");

	bar = build_bar();
	gtk_widget_add_css_class(bar, "player-bar");
	gtk_widget_set_visible(bar, FALSE);

	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), stack);
	adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(view), bar);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), view);
	do_rescan(NULL);
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	gst_init(&argc, &argv);
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Music", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	g_signal_connect(app, "shutdown", G_CALLBACK(shutdown_cb), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
