/*
 * TantraOS Clock (PLAN.md M1.10), GTK 4 + libadwaita: the time, a stopwatch
 * with laps and a countdown timer.
 *
 * Stopwatch and timer count on CLOCK_BOOTTIME, so time spent in suspend is
 * counted. The app only redraws while something is running, and at most 10
 * times a second. A finished timer posts an urgent notification
 * (org.freedesktop.Notifications, tantraos-notifyd), which shows even in do
 * not disturb. Alarms that must wake a sleeping phone need a system service
 * with an RTC wake-up timer; that comes with power management (M2).
 */
#include <adwaita.h>
#include <time.h>

#include <tantraos/back.h>
#include <tantraos/clock.h>

static GtkWindow *win;

static gint64 now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (gint64)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static GtkWidget *big_label(const char *css)
{
	GtkWidget *l = gtk_label_new("");
	gtk_widget_add_css_class(l, css);
	gtk_widget_add_css_class(l, "numeric");
	return l;
}

static GtkWidget *pill(const char *label, const char *style)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	gtk_widget_add_css_class(b, "pill");
	if (style)
		gtk_widget_add_css_class(b, style);
	gtk_widget_set_size_request(b, 140, -1);
	return b;
}

static GtkWidget *button_box(GtkWidget *a, GtkWidget *b)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(box), a);
	gtk_box_append(GTK_BOX(box), b);
	return box;
}

/* ---- clock ---- */

static struct {
	GtkWidget *time, *date, *zone;
	guint timer;
} C;

static gboolean clock_tick(gpointer data);

static void clock_schedule(void)
{
	/* wake on the next second boundary rather than polling */
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	int ms = 1000 - g_date_time_get_microsecond(now) / 1000;
	C.timer = g_timeout_add(ms + 5, clock_tick, NULL);
}

static gboolean clock_tick(gpointer data)
{
	(void)data;
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *t = g_date_time_format(now, tantraos_clock_24h() ? "%H:%M:%S" : "%-I:%M:%S %p");
	g_autofree char *d = g_date_time_format(now, "%A, %-d %B %Y");
	g_autofree char *off = g_date_time_format(now, "%:z");
	g_autofree char *z = g_strdup_printf("%s (UTC%s)", g_date_time_get_timezone_abbreviation(now), off);
	gtk_label_set_text(GTK_LABEL(C.time), t);
	gtk_label_set_text(GTK_LABEL(C.date), d);
	gtk_label_set_text(GTK_LABEL(C.zone), z);
	clock_schedule();
	return G_SOURCE_REMOVE;
}

static GtkWidget *clock_page(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
	C.time = big_label("clock-time");
	C.date = gtk_label_new("");
	gtk_widget_add_css_class(C.date, "title-3");
	C.zone = gtk_label_new("");
	gtk_widget_add_css_class(C.zone, "dim-label");
	gtk_box_append(GTK_BOX(box), C.time);
	gtk_box_append(GTK_BOX(box), C.date);
	gtk_box_append(GTK_BOX(box), C.zone);
	clock_tick(NULL);
	return box;
}

/* ---- stopwatch ---- */

static struct {
	GtkWidget *label, *start, *lap, *laps, *laps_scroll;
	gint64 base_ms, acc_ms, last_lap_ms;
	gboolean running;
	int n_laps;
	guint timer;
} W;

static char *fmt_ms(gint64 ms, gboolean tenths)
{
	gint64 h = ms / 3600000, m = ms / 60000 % 60, s = ms / 1000 % 60;
	if (h)
		return tenths ? g_strdup_printf("%" G_GINT64_FORMAT ":%02d:%02d.%d", h, (int)m, (int)s, (int)(ms / 100 % 10))
			      : g_strdup_printf("%" G_GINT64_FORMAT ":%02d:%02d", h, (int)m, (int)s);
	return tenths ? g_strdup_printf("%02d:%02d.%d", (int)m, (int)s, (int)(ms / 100 % 10))
		      : g_strdup_printf("%02d:%02d", (int)m, (int)s);
}

static gint64 sw_elapsed(void)
{
	return W.acc_ms + (W.running ? now_ms() - W.base_ms : 0);
}

static gboolean sw_tick(gpointer data)
{
	(void)data;
	g_autofree char *s = fmt_ms(sw_elapsed(), TRUE);
	gtk_label_set_text(GTK_LABEL(W.label), s);
	return G_SOURCE_CONTINUE;
}

static void sw_buttons(void)
{
	gtk_button_set_label(GTK_BUTTON(W.start), W.running ? "Pause" : sw_elapsed() ? "Resume" : "Start");
	gtk_widget_remove_css_class(W.start, W.running ? "suggested-action" : "destructive-action");
	gtk_widget_add_css_class(W.start, W.running ? "destructive-action" : "suggested-action");
	gtk_button_set_label(GTK_BUTTON(W.lap), W.running || !sw_elapsed() ? "Lap" : "Reset");
	gtk_widget_set_sensitive(W.lap, sw_elapsed() > 0 || W.running);
}

static void sw_start(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	if (W.running) {
		W.acc_ms += now_ms() - W.base_ms;
		W.running = FALSE;
		g_clear_handle_id(&W.timer, g_source_remove);
	} else {
		W.base_ms = now_ms();
		W.running = TRUE;
		W.timer = g_timeout_add(100, sw_tick, NULL);
	}
	sw_tick(NULL);
	sw_buttons();
}

static void sw_lap(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	if (!W.running) { /* reset */
		W.acc_ms = W.last_lap_ms = 0;
		W.n_laps = 0;
		gtk_list_box_remove_all(GTK_LIST_BOX(W.laps));
		gtk_widget_set_visible(W.laps_scroll, FALSE);
		sw_tick(NULL);
		sw_buttons();
		return;
	}
	gint64 t = sw_elapsed();
	g_autofree char *title = g_strdup_printf("Lap %d", ++W.n_laps);
	g_autofree char *lap = fmt_ms(t - W.last_lap_ms, TRUE), *tot = fmt_ms(t, TRUE);
	W.last_lap_ms = t;
	GtkWidget *r = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(r), tot);
	GtkWidget *l = gtk_label_new(lap);
	gtk_widget_add_css_class(l, "numeric");
	adw_action_row_add_suffix(ADW_ACTION_ROW(r), l);
	gtk_list_box_prepend(GTK_LIST_BOX(W.laps), r);
	gtk_widget_set_visible(W.laps_scroll, TRUE);
}

static GtkWidget *stopwatch_page(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
	gtk_widget_set_margin_top(box, 48);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	W.label = big_label("clock-time");
	gtk_box_append(GTK_BOX(box), W.label);
	W.start = pill("Start", "suggested-action");
	W.lap = pill("Lap", NULL);
	g_signal_connect(W.start, "clicked", G_CALLBACK(sw_start), NULL);
	g_signal_connect(W.lap, "clicked", G_CALLBACK(sw_lap), NULL);
	gtk_box_append(GTK_BOX(box), button_box(W.lap, W.start));
	W.laps = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(W.laps), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(W.laps, "boxed-list");
	gtk_widget_set_valign(W.laps, GTK_ALIGN_START);
	W.laps_scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(W.laps_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(W.laps_scroll), W.laps);
	gtk_widget_set_vexpand(W.laps_scroll, TRUE);
	gtk_widget_set_visible(W.laps_scroll, FALSE);
	gtk_box_append(GTK_BOX(box), W.laps_scroll);
	sw_tick(NULL);
	sw_buttons();
	return box;
}

/* ---- timer ---- */

static struct {
	GtkWidget *stack, *min, *sec, *label, *pause, *start;
	gint64 end_ms, left_ms, total_ms;
	gboolean running;
	guint timer;
} T;

static void notify_done(void)
{
	GApplication *app = g_application_get_default();
	GDBusConnection *bus = app ? g_application_get_dbus_connection(app) : NULL;
	if (!bus)
		return;
	g_autofree char *len = fmt_ms(T.total_ms, FALSE);
	g_autofree char *body = g_strdup_printf("%s timer is done", len);
	GVariantBuilder hints;
	g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&hints, "{sv}", "urgency", g_variant_new_byte(2)); /* critical: shows in DND */
	g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string("org.tantraos.apps.Clock"));
	const char *actions[] = { NULL };
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "Notify",
			       g_variant_new("(susss^asa{sv}i)", "Clock", 0u, "", "Timer finished", body, actions,
					     &hints, -1),
			       NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL, NULL);
}

static void timer_show(void)
{
	gint64 left = T.running ? T.end_ms - now_ms() : T.left_ms;
	if (left < 0)
		left = 0;
	g_autofree char *s = fmt_ms(left + 999, FALSE); /* 0.4 s left still shows 00:01 */
	gtk_label_set_text(GTK_LABEL(T.label), s);
	gtk_button_set_label(GTK_BUTTON(T.pause), T.running ? "Pause" : "Resume");
}

static void timer_stop(void)
{
	T.running = FALSE;
	g_clear_handle_id(&T.timer, g_source_remove);
	gtk_stack_set_visible_child_name(GTK_STACK(T.stack), "set");
}

static gboolean timer_tick(gpointer data)
{
	(void)data;
	if (T.end_ms - now_ms() <= 0) {
		T.timer = 0;
		timer_stop();
		notify_done();
		gtk_window_present(win);
		return G_SOURCE_REMOVE;
	}
	timer_show();
	return G_SOURCE_CONTINUE;
}

static void timer_run(void)
{
	T.end_ms = now_ms() + T.left_ms;
	T.running = TRUE;
	T.timer = g_timeout_add(200, timer_tick, NULL);
	timer_show();
}

static void timer_start(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	T.total_ms = T.left_ms = ((gint64)adw_spin_row_get_value(ADW_SPIN_ROW(T.min)) * 60 +
				  (gint64)adw_spin_row_get_value(ADW_SPIN_ROW(T.sec))) * 1000;
	if (T.left_ms <= 0)
		return;
	gtk_stack_set_visible_child_name(GTK_STACK(T.stack), "run");
	timer_run();
}

static void timer_preset(GtkButton *b, gpointer d)
{
	(void)b;
	adw_spin_row_set_value(ADW_SPIN_ROW(T.min), GPOINTER_TO_INT(d));
	adw_spin_row_set_value(ADW_SPIN_ROW(T.sec), 0);
	timer_start(NULL, NULL);
}

static void timer_pause(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	if (T.running) {
		T.left_ms = T.end_ms - now_ms();
		T.running = FALSE;
		g_clear_handle_id(&T.timer, g_source_remove);
		timer_show();
	} else {
		timer_run();
	}
}

static void timer_cancel(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	timer_stop();
}

static GtkWidget *timer_page(void)
{
	T.stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(T.stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);

	/* set: minutes, seconds, presets, start */
	GtkWidget *set = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
	gtk_widget_set_margin_top(set, 36);
	gtk_widget_set_margin_start(set, 12);
	gtk_widget_set_margin_end(set, 12);
	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	T.min = adw_spin_row_new_with_range(0, 600, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(T.min), "Minutes");
	adw_spin_row_set_value(ADW_SPIN_ROW(T.min), 5);
	T.sec = adw_spin_row_new_with_range(0, 59, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(T.sec), "Seconds");
	gtk_list_box_append(GTK_LIST_BOX(list), T.min);
	gtk_list_box_append(GTK_LIST_BOX(list), T.sec);
	gtk_box_append(GTK_BOX(set), list);

	/* a flow box wraps on narrow screens: a window wider than the screen is a
	 * protocol error in a full-screen shell */
	GtkWidget *presets = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(presets), GTK_SELECTION_NONE);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(presets), 8);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(presets), 8);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(presets), 5);
	gtk_widget_set_halign(presets, GTK_ALIGN_CENTER);
	static const int mins[] = { 1, 3, 5, 10, 15 };
	for (unsigned i = 0; i < G_N_ELEMENTS(mins); i++) {
		g_autofree char *l = g_strdup_printf("%d min", mins[i]);
		GtkWidget *b = gtk_button_new_with_label(l);
		gtk_widget_add_css_class(b, "pill");
		g_signal_connect(b, "clicked", G_CALLBACK(timer_preset), GINT_TO_POINTER(mins[i]));
		gtk_flow_box_append(GTK_FLOW_BOX(presets), b);
	}
	gtk_box_append(GTK_BOX(set), presets);
	T.start = pill("Start", "suggested-action");
	gtk_widget_set_halign(T.start, GTK_ALIGN_CENTER);
	g_signal_connect(T.start, "clicked", G_CALLBACK(timer_start), NULL);
	gtk_box_append(GTK_BOX(set), T.start);
	gtk_stack_add_named(GTK_STACK(T.stack), set, "set");

	/* run: remaining time, pause/resume, cancel */
	GtkWidget *run = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
	gtk_widget_set_valign(run, GTK_ALIGN_CENTER);
	T.label = big_label("clock-time");
	gtk_box_append(GTK_BOX(run), T.label);
	T.pause = pill("Pause", NULL);
	GtkWidget *cancel = pill("Cancel", "destructive-action");
	g_signal_connect(T.pause, "clicked", G_CALLBACK(timer_pause), NULL);
	g_signal_connect(cancel, "clicked", G_CALLBACK(timer_cancel), NULL);
	gtk_box_append(GTK_BOX(run), button_box(cancel, T.pause));
	gtk_stack_add_named(GTK_STACK(T.stack), run, "run");
	gtk_stack_set_visible_child_name(GTK_STACK(T.stack), "set");
	return T.stack;
}

/* ---- window ---- */

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (win) {
		gtk_window_present(win);
		return;
	}
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, ".clock-time { font-size: 64px; font-weight: 300; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Clock");
	gtk_window_set_default_size(win, 540, 1038);

	GtkWidget *stack = adw_view_stack_new();
	adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(stack), clock_page(), "clock", "Clock",
					    "document-open-recent-symbolic");
	adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(stack), stopwatch_page(), "stopwatch", "Stopwatch",
					    "media-playback-start-symbolic");
	adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(stack), timer_page(), "timer", "Timer",
					    "media-playlist-repeat-symbolic");

	GtkWidget *header = adw_header_bar_new();

	GtkWidget *bar = adw_view_switcher_bar_new();
	adw_view_switcher_bar_set_stack(ADW_VIEW_SWITCHER_BAR(bar), ADW_VIEW_STACK(stack));
	adw_view_switcher_bar_set_reveal(ADW_VIEW_SWITCHER_BAR(bar), TRUE);

	GtkWidget *tv = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), header);
	adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(tv), bar);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), stack);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), tv);
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Clock", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
