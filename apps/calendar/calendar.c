/*
 * TantraOS Calendar, GTK 4 + libadwaita: a month view and the events of the
 * chosen day.
 *
 * Events live on the phone, in $HOME/events.ini (the app's own data, inside
 * its sandbox): one group per event with date (YYYY-MM-DD), an optional time
 * (HH:MM; none means all day) and a title. Days with events are marked in
 * the month. Reminders need a wake-up alarm from powerd, which comes later
 * (PLAN.md M5.4).
 */
#include <adwaita.h>
#include <string.h>

#include <tantraos/back.h>

static GtkWindow *win;
static GtkWidget *cal, *day_title, *events, *events_stack;
static GKeyFile *kf;
static char *file;

static char *date_key(GDateTime *d)
{
	return g_date_time_format(d, "%Y-%m-%d");
}

static void save(void)
{
	g_autoptr(GError) err = NULL;
	if (!g_key_file_save_to_file(kf, file, &err))
		g_warning("calendar: cannot save %s: %s", file, err->message);
}

static gboolean valid_time(const char *t)
{
	int h, m;
	char end;
	return !t[0] || (sscanf(t, "%d:%d%c", &h, &m, &end) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60);
}

static char *norm_time(const char *t)
{
	int h, m;
	return t[0] && sscanf(t, "%d:%d", &h, &m) == 2 ? g_strdup_printf("%02d:%02d", h, m) : g_strdup("");
}

/* ---- month marks and the day's list ---- */

static void mark_month(void)
{
	g_autoptr(GDateTime) shown = gtk_calendar_get_date(GTK_CALENDAR(cal));
	g_autofree char *prefix = g_date_time_format(shown, "%Y-%m-");
	gtk_calendar_clear_marks(GTK_CALENDAR(cal));
	g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
	for (int i = 0; groups[i]; i++) {
		g_autofree char *d = g_key_file_get_string(kf, groups[i], "date", NULL);
		if (d && g_str_has_prefix(d, prefix))
			gtk_calendar_mark_day(GTK_CALENDAR(cal), atoi(d + 8));
	}
}

struct ev {
	char *id, *time, *title;
};

static int by_time(gconstpointer a, gconstpointer b)
{
	const struct ev *x = *(struct ev **)a, *y = *(struct ev **)b;
	return strcmp(x->time, y->time);
}

static void ev_free(gpointer p)
{
	struct ev *e = p;
	g_free(e->id), g_free(e->time), g_free(e->title), g_free(e);
}

static void show_day(void);

static void delete_event(GtkButton *b, gpointer d)
{
	(void)d;
	g_key_file_remove_group(kf, g_object_get_data(G_OBJECT(b), "id"), NULL);
	save();
	mark_month();
	show_day();
}

static void show_day(void)
{
	g_autoptr(GDateTime) day = gtk_calendar_get_date(GTK_CALENDAR(cal));
	g_autofree char *key = date_key(day);
	g_autofree char *title = g_date_time_format(day, "%A, %-d %B");
	gtk_label_set_text(GTK_LABEL(day_title), title);

	gtk_list_box_remove_all(GTK_LIST_BOX(events));
	g_autoptr(GPtrArray) day_events = g_ptr_array_new_with_free_func(ev_free);
	g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
	for (int i = 0; groups[i]; i++) {
		g_autofree char *d = g_key_file_get_string(kf, groups[i], "date", NULL);
		if (!d || strcmp(d, key))
			continue;
		struct ev *e = g_new0(struct ev, 1);
		e->id = g_strdup(groups[i]);
		e->time = g_key_file_get_string(kf, groups[i], "time", NULL);
		e->title = g_key_file_get_string(kf, groups[i], "title", NULL);
		if (!e->time)
			e->time = g_strdup("");
		if (!e->title)
			e->title = g_strdup("");
		g_ptr_array_add(day_events, e);
	}
	g_ptr_array_sort(day_events, by_time);
	for (guint i = 0; i < day_events->len; i++) {
		struct ev *e = day_events->pdata[i];
		GtkWidget *row = adw_action_row_new();
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), e->title);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), e->time[0] ? e->time : "All day");
		GtkWidget *del = gtk_button_new_from_icon_name("user-trash-symbolic");
		gtk_widget_set_valign(del, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(del, "flat");
		gtk_widget_set_tooltip_text(del, "Delete event");
		g_object_set_data_full(G_OBJECT(del), "id", g_strdup(e->id), g_free);
		g_signal_connect(del, "clicked", G_CALLBACK(delete_event), NULL);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), del);
		gtk_list_box_append(GTK_LIST_BOX(events), row);
	}
	gtk_stack_set_visible_child_name(GTK_STACK(events_stack), day_events->len ? "list" : "empty");
}

static void day_changed(GObject *o, GParamSpec *p, gpointer d)
{
	(void)o, (void)p, (void)d;
	mark_month();
	show_day();
}

static void today_clicked(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	gtk_calendar_set_date(GTK_CALENDAR(cal), now);
}

/* ---- new event ---- */

struct add {
	GtkWidget *title, *time;
	AdwAlertDialog *dlg;
};

static void add_check(GtkEditable *e, gpointer d)
{
	(void)e;
	struct add *a = d;
	const char *t = gtk_editable_get_text(GTK_EDITABLE(a->title));
	const char *tm = gtk_editable_get_text(GTK_EDITABLE(a->time));
	g_autofree char *stripped = g_strstrip(g_strdup(t));
	gboolean time_ok = valid_time(tm);
	if (time_ok)
		gtk_widget_remove_css_class(a->time, "error");
	else
		gtk_widget_add_css_class(a->time, "error");
	adw_alert_dialog_set_response_enabled(a->dlg, "add", stripped[0] && time_ok);
}

static void add_response(AdwAlertDialog *dlg, const char *response, gpointer d)
{
	(void)dlg;
	struct add *a = d;
	if (!strcmp(response, "add")) {
		g_autoptr(GDateTime) day = gtk_calendar_get_date(GTK_CALENDAR(cal));
		g_autofree char *key = date_key(day);
		g_autofree char *title = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(a->title))));
		g_autofree char *tm = norm_time(gtk_editable_get_text(GTK_EDITABLE(a->time)));
		g_autofree char *id = g_strdup_printf("event-%" G_GINT64_FORMAT, g_get_real_time());
		g_key_file_set_string(kf, id, "date", key);
		g_key_file_set_string(kf, id, "time", tm);
		g_key_file_set_string(kf, id, "title", title);
		save();
		mark_month();
		show_day();
	}
	g_free(a);
}

static void add_clicked(GtkButton *b, gpointer d)
{
	(void)b, (void)d;
	struct add *a = g_new0(struct add, 1);
	g_autoptr(GDateTime) day = gtk_calendar_get_date(GTK_CALENDAR(cal));
	g_autofree char *when = g_date_time_format(day, "%A, %-d %B %Y");
	a->dlg = ADW_ALERT_DIALOG(adw_alert_dialog_new("New event", when));
	adw_alert_dialog_add_responses(a->dlg, "cancel", "Cancel", "add", "Add", NULL);
	adw_alert_dialog_set_response_appearance(a->dlg, "add", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(a->dlg, "add");
	adw_alert_dialog_set_close_response(a->dlg, "cancel");
	adw_alert_dialog_set_response_enabled(a->dlg, "add", FALSE);

	GtkWidget *box = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(box), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(box, "boxed-list");
	a->title = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(a->title), "Title");
	a->time = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(a->time), "Time (HH:MM, empty for all day)");
	adw_entry_row_set_input_purpose(ADW_ENTRY_ROW(a->time), GTK_INPUT_PURPOSE_NUMBER);
	adw_entry_row_set_activates_default(ADW_ENTRY_ROW(a->title), TRUE);
	adw_entry_row_set_activates_default(ADW_ENTRY_ROW(a->time), TRUE);
	gtk_list_box_append(GTK_LIST_BOX(box), a->title);
	gtk_list_box_append(GTK_LIST_BOX(box), a->time);
	g_signal_connect(a->title, "changed", G_CALLBACK(add_check), a);
	g_signal_connect(a->time, "changed", G_CALLBACK(add_check), a);
	adw_alert_dialog_set_extra_child(a->dlg, box);
	g_signal_connect(a->dlg, "response", G_CALLBACK(add_response), a);
	adw_dialog_present(ADW_DIALOG(a->dlg), GTK_WIDGET(win));
	gtk_widget_grab_focus(a->title);
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (win) {
		gtk_window_present(win);
		return;
	}
	file = g_build_filename(g_get_home_dir(), "events.ini", NULL);
	kf = g_key_file_new();
	g_key_file_load_from_file(kf, file, G_KEY_FILE_KEEP_COMMENTS, NULL);

	/* day cells big enough for a finger (GtkCalendar's own are text-sized) */
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, "calendar > grid > label.day-number { min-height: 40px; }"
					       " calendar > grid > label.day-name { min-height: 28px; }"
					       " calendar > header { min-height: 44px; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Calendar");
	gtk_window_set_default_size(win, 540, 1038);

	cal = gtk_calendar_new();
	gtk_widget_set_margin_start(cal, 12);
	gtk_widget_set_margin_end(cal, 12);
	gtk_widget_set_margin_top(cal, 12);
	g_signal_connect(cal, "notify::year", G_CALLBACK(day_changed), NULL);
	g_signal_connect(cal, "notify::month", G_CALLBACK(day_changed), NULL);
	g_signal_connect(cal, "notify::day", G_CALLBACK(day_changed), NULL);

	day_title = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(day_title), 0);
	gtk_widget_add_css_class(day_title, "heading");
	gtk_widget_set_margin_start(day_title, 18);
	gtk_widget_set_margin_top(day_title, 18);
	gtk_widget_set_margin_bottom(day_title, 6);

	events = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(events), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(events, "boxed-list");
	gtk_widget_set_valign(events, GTK_ALIGN_START);
	gtk_widget_set_margin_start(events, 12);
	gtk_widget_set_margin_end(events, 12);
	gtk_widget_set_margin_bottom(events, 12);
	GtkWidget *none = gtk_label_new("No events");
	gtk_widget_add_css_class(none, "dim-label");
	gtk_widget_set_valign(none, GTK_ALIGN_START);
	gtk_widget_set_margin_top(none, 12);
	events_stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(events_stack), events, "list");
	gtk_stack_add_named(GTK_STACK(events_stack), none, "empty");

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(box), cal);
	gtk_box_append(GTK_BOX(box), day_title);
	gtk_box_append(GTK_BOX(box), events_stack);
	GtkWidget *sw = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), box);

	GtkWidget *header = adw_header_bar_new();
	GtkWidget *today = gtk_button_new_with_label("Today");
	g_signal_connect(today, "clicked", G_CALLBACK(today_clicked), NULL);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), today);
	GtkWidget *add = gtk_button_new_from_icon_name("list-add-symbolic");
	gtk_widget_set_tooltip_text(add, "New event");
	g_signal_connect(add, "clicked", G_CALLBACK(add_clicked), NULL);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), add);
	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), sw);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), view);

	mark_month();
	show_day();
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Calendar", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
