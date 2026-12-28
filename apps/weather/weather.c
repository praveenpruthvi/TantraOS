/*
 * TantraOS Weather: the weather now, for the next 24 hours and the next 7
 * days, from Open-Meteo (free, no key). There is no location service yet, so
 * the user searches for a city; the places they pick are kept.
 *
 * $HOME/weather.ini (a GKeyFile):
 *   [Weather]   current=<place group>, updated=<unix time of forecast.json>
 *   [place-<id>] name, region, lat, lon
 *   [Server]    geocoding=, forecast= (optional: make test points them at a
 *               local fake server)
 * $HOME/forecast.json is the last forecast, shown when there is no network.
 *
 * The weather pictures are drawn here (the built-in icon set has none).
 */
#include <adwaita.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <math.h>

#include <tantraos/back.h>
#include <tantraos/clock.h>

#define GEOCODING "https://geocoding-api.open-meteo.com/v1/search"
#define FORECAST "https://api.open-meteo.com/v1/forecast"
#define STALE_SECONDS (30 * 60)

static GtkWindow *win;
static AdwNavigationView *nav;
static AdwNavigationPage *search_page;
static AdwToastOverlay *toasts;
static GtkWidget *stack, *place_label, *updated_label, *now_icon, *temp_label, *cond_label, *details_label;
static GtkWidget *hourly_box, *daily_list, *search_entry, *results_list, *saved_group, *saved_list, *search_status;
static GtkWidget *refresh_button;
static GKeyFile *conf;
static char *conf_path, *cache_path;
static SoupSession *session;
static GCancellable *fetch_cancel, *search_cancel;

/* ---- conditions (WMO weather codes) ---- */

enum sky { SKY_CLEAR, SKY_PARTLY, SKY_CLOUDY, SKY_FOG, SKY_DRIZZLE, SKY_RAIN, SKY_SNOW, SKY_THUNDER };

static enum sky sky_of(int code)
{
	if (code <= 1) return SKY_CLEAR;
	if (code == 2) return SKY_PARTLY;
	if (code == 3) return SKY_CLOUDY;
	if (code == 45 || code == 48) return SKY_FOG;
	if (code >= 51 && code <= 57) return SKY_DRIZZLE;
	if ((code >= 61 && code <= 67) || (code >= 80 && code <= 82)) return SKY_RAIN;
	if ((code >= 71 && code <= 77) || code == 85 || code == 86) return SKY_SNOW;
	if (code >= 95) return SKY_THUNDER;
	return SKY_CLOUDY;
}

static const char *describe(int code)
{
	switch (code) {
	case 0: return "Clear";
	case 1: return "Mainly clear";
	case 2: return "Partly cloudy";
	case 3: return "Overcast";
	case 45: case 48: return "Fog";
	case 51: case 53: case 55: return "Drizzle";
	case 56: case 57: return "Freezing drizzle";
	case 61: return "Light rain";
	case 63: return "Rain";
	case 65: return "Heavy rain";
	case 66: case 67: return "Freezing rain";
	case 71: return "Light snow";
	case 73: return "Snow";
	case 75: return "Heavy snow";
	case 77: return "Snow grains";
	case 80: case 81: case 82: return "Rain showers";
	case 85: case 86: return "Snow showers";
	case 95: return "Thunderstorm";
	case 96: case 99: return "Thunderstorm with hail";
	default: return "Unknown";
	}
}

static void rgb(cairo_t *cr, guint32 c)
{
	cairo_set_source_rgb(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0);
}

static void draw_sun(cairo_t *cr, double x, double y, double r)
{
	rgb(cr, 0xf59e0b);
	cairo_arc(cr, x, y, r, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_set_line_width(cr, r * 0.22);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	for (int i = 0; i < 8; i++) {
		double a = i * G_PI / 4;
		cairo_move_to(cr, x + cos(a) * r * 1.35, y + sin(a) * r * 1.35);
		cairo_line_to(cr, x + cos(a) * r * 1.75, y + sin(a) * r * 1.75);
	}
	cairo_stroke(cr);
}

static void draw_moon(cairo_t *cr, double x, double y, double r)
{
	cairo_push_group(cr);
	rgb(cr, 0xcbd5e1);
	cairo_arc(cr, x, y, r, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_arc(cr, x + r * 0.55, y - r * 0.35, r * 0.85, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_pop_group_to_source(cr);
	cairo_paint(cr);
}

static void draw_cloud(cairo_t *cr, double x, double y, double s, guint32 colour)
{
	/* x, y: the middle of the cloud's flat bottom; s: its width */
	rgb(cr, colour);
	cairo_new_path(cr);
	cairo_arc(cr, x - s * 0.25, y - s * 0.16, s * 0.16, 0, 2 * G_PI);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + s * 0.02, y - s * 0.26, s * 0.24, 0, 2 * G_PI);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + s * 0.28, y - s * 0.14, s * 0.15, 0, 2 * G_PI);
	cairo_new_sub_path(cr);
	cairo_rectangle(cr, x - s * 0.25, y - s * 0.16, s * 0.53, s * 0.16);
	cairo_fill(cr);
}

static void draw_sky(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data)
{
	(void)area;
	(void)data;
	int code = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(area), "code")) - 1;
	gboolean day = !g_object_get_data(G_OBJECT(area), "night");
	if (code < 0)
		return;
	double s = MIN(w, h);
	cairo_translate(cr, (w - s) / 2, (h - s) / 2);
	enum sky k = sky_of(code);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	switch (k) {
	case SKY_CLEAR:
		if (day)
			draw_sun(cr, s / 2, s / 2, s * 0.24);
		else
			draw_moon(cr, s / 2, s / 2, s * 0.32);
		return;
	case SKY_PARTLY:
		if (day)
			draw_sun(cr, s * 0.38, s * 0.36, s * 0.17);
		else
			draw_moon(cr, s * 0.38, s * 0.36, s * 0.22);
		draw_cloud(cr, s * 0.56, s * 0.82, s * 0.78, 0xcbd5e1);
		return;
	case SKY_CLOUDY:
		draw_cloud(cr, s * 0.5, s * 0.76, s * 0.9, 0x94a3b8);
		return;
	case SKY_FOG:
		rgb(cr, 0x94a3b8);
		cairo_set_line_width(cr, s * 0.07);
		for (int i = 0; i < 4; i++) {
			double y = s * (0.3 + i * 0.14), o = (i % 2) * s * 0.08;
			cairo_move_to(cr, s * 0.16 + o, y);
			cairo_line_to(cr, s * 0.76 + o, y);
		}
		cairo_stroke(cr);
		return;
	default:
		break;
	}
	draw_cloud(cr, s * 0.5, s * 0.6, s * 0.9, k == SKY_THUNDER ? 0x64748b : 0x94a3b8);
	if (k == SKY_THUNDER) {
		rgb(cr, 0xfacc15);
		cairo_move_to(cr, s * 0.54, s * 0.58);
		cairo_line_to(cr, s * 0.38, s * 0.78);
		cairo_line_to(cr, s * 0.5, s * 0.78);
		cairo_line_to(cr, s * 0.42, s * 0.96);
		cairo_line_to(cr, s * 0.64, s * 0.72);
		cairo_line_to(cr, s * 0.52, s * 0.72);
		cairo_line_to(cr, s * 0.6, s * 0.58);
		cairo_close_path(cr);
		cairo_fill(cr);
		return;
	}
	for (int i = 0; i < 3; i++) {
		double x = s * (0.32 + i * 0.18), y = s * 0.7;
		if (k == SKY_SNOW) {
			rgb(cr, 0x7dd3fc);
			cairo_arc(cr, x, y + s * 0.06, s * 0.045, 0, 2 * G_PI);
			cairo_arc(cr, x - s * 0.06, y + s * 0.2, s * 0.045, 0, 2 * G_PI);
			cairo_fill(cr);
		} else {
			rgb(cr, 0x3b82f6);
			cairo_set_line_width(cr, s * (k == SKY_DRIZZLE ? 0.04 : 0.06));
			cairo_move_to(cr, x, y);
			cairo_line_to(cr, x - s * 0.06, y + s * (k == SKY_DRIZZLE ? 0.12 : 0.22));
			cairo_stroke(cr);
		}
	}
}

static GtkWidget *sky_new(int size)
{
	GtkWidget *a = gtk_drawing_area_new();
	gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(a), size);
	gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(a), size);
	gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a), draw_sky, NULL, NULL);
	return a;
}

static void sky_set(GtkWidget *a, int code, gboolean day)
{
	g_object_set_data(G_OBJECT(a), "code", GINT_TO_POINTER(code + 1));
	g_object_set_data(G_OBJECT(a), "night", GINT_TO_POINTER(!day));
	gtk_widget_queue_draw(a);
}

/* ---- settings ---- */

static void conf_save(void)
{
	g_key_file_save_to_file(conf, conf_path, NULL);
}

static char *server(const char *key, const char *fallback)
{
	char *s = g_key_file_get_string(conf, "Server", key, NULL);
	return s && *s ? s : (g_free(s), g_strdup(fallback));
}

static char *current_place(void)
{
	char *g = g_key_file_get_string(conf, "Weather", "current", NULL);
	if (g && !g_key_file_has_group(conf, g)) {
		g_free(g);
		return NULL;
	}
	return g;
}

static void toast(const char *text)
{
	adw_toast_overlay_add_toast(toasts, adw_toast_new(text));
}

/* ---- the forecast ---- */

static void clear_box(GtkWidget *box)
{
	GtkWidget *c;
	while ((c = gtk_widget_get_first_child(box)))
		gtk_widget_unparent(c);
}

static double num(JsonArray *a, guint i)
{
	return a && i < json_array_get_length(a) ? json_array_get_double_element(a, i) : NAN;
}

static int code_at(JsonArray *a, guint i)
{
	return a && i < json_array_get_length(a) ? (int)json_array_get_int_element(a, i) : -1;
}

static char *degrees(double t)
{
	return isnan(t) ? g_strdup("–") : g_strdup_printf("%.0f°", t);
}

static JsonArray *array(JsonObject *o, const char *m)
{
	return o && json_object_has_member(o, m) ? json_object_get_array_member(o, m) : NULL;
}

static double member(JsonObject *o, const char *m)
{
	return o && json_object_has_member(o, m) ? json_object_get_double_member(o, m) : NAN;
}

static char *day_name(const char *date, guint i)
{
	if (i == 0)
		return g_strdup("Today");
	int y, m, d;
	if (sscanf(date, "%d-%d-%d", &y, &m, &d) != 3)
		return g_strdup(date);
	g_autoptr(GDateTime) t = g_date_time_new_utc(y, m, d, 12, 0, 0);
	return t ? g_date_time_format(t, i == 1 ? "Tomorrow" : "%A") : g_strdup(date);
}

/* Shows a forecast (Open-Meteo's JSON); FALSE if it is not one. */
static gboolean show_forecast(const char *json, gsize len)
{
	g_autoptr(JsonParser) p = json_parser_new();
	if (!json_parser_load_from_data(p, json, len, NULL))
		return FALSE;
	JsonNode *root = json_parser_get_root(p);
	if (!JSON_NODE_HOLDS_OBJECT(root))
		return FALSE;
	JsonObject *o = json_node_get_object(root);
	JsonObject *now = json_object_has_member(o, "current") ? json_object_get_object_member(o, "current") : NULL;
	JsonObject *hourly = json_object_has_member(o, "hourly") ? json_object_get_object_member(o, "hourly") : NULL;
	JsonObject *daily = json_object_has_member(o, "daily") ? json_object_get_object_member(o, "daily") : NULL;
	if (!now || !json_object_has_member(now, "weather_code"))
		return FALSE;

	int code = (int)json_object_get_int_member(now, "weather_code");
	gboolean day = !json_object_has_member(now, "is_day") || json_object_get_int_member(now, "is_day");
	sky_set(now_icon, code, day);
	g_autofree char *t = degrees(member(now, "temperature_2m"));
	gtk_label_set_text(GTK_LABEL(temp_label), t);
	gtk_label_set_text(GTK_LABEL(cond_label), describe(code));
	g_autofree char *feels = degrees(member(now, "apparent_temperature"));
	g_autofree char *det = g_strdup_printf("Feels like %s · Wind %.0f km/h · Humidity %.0f%%", feels,
					       member(now, "wind_speed_10m"), member(now, "relative_humidity_2m"));
	gtk_label_set_text(GTK_LABEL(details_label), det);

	/* the next 24 hours, from the hour that holds "now" (local times, as text) */
	clear_box(hourly_box);
	JsonArray *ht = array(hourly, "time"), *htemp = array(hourly, "temperature_2m"), *hcode = array(hourly, "weather_code");
	const char *nowt = json_object_has_member(now, "time") ? json_object_get_string_member(now, "time") : "";
	guint first = 0, n = ht ? json_array_get_length(ht) : 0;
	while (first < n && strncmp(json_array_get_string_element(ht, first), nowt, 13) < 0)
		first++;
	for (guint i = first; i < n && i < first + 24; i++) {
		const char *ts = json_array_get_string_element(ht, i);
		GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
		gtk_widget_set_size_request(b, 52, -1);
		g_autofree char *hh = i == first ? g_strdup("Now") : g_strndup(strlen(ts) >= 13 ? ts + 11 : ts, 2);
		GtkWidget *l = gtk_label_new(hh);
		gtk_widget_add_css_class(l, "dim-label");
		gtk_widget_add_css_class(l, "caption");
		GtkWidget *a = sky_new(32);
		sky_set(a, code_at(hcode, i), TRUE);
		int hour = strlen(ts) >= 13 ? atoi(ts + 11) : 12;
		if (hour < 6 || hour >= 19)
			g_object_set_data(G_OBJECT(a), "night", GINT_TO_POINTER(1));
		g_autofree char *tt = degrees(num(htemp, i));
		gtk_box_append(GTK_BOX(b), l);
		gtk_box_append(GTK_BOX(b), a);
		gtk_box_append(GTK_BOX(b), gtk_label_new(tt));
		gtk_box_append(GTK_BOX(hourly_box), b);
	}

	/* the next days */
	gtk_list_box_remove_all(GTK_LIST_BOX(daily_list));
	JsonArray *dt = array(daily, "time"), *dcode = array(daily, "weather_code");
	JsonArray *dmax = array(daily, "temperature_2m_max"), *dmin = array(daily, "temperature_2m_min");
	for (guint i = 0; dt && i < json_array_get_length(dt); i++) {
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
		gtk_widget_set_margin_start(row, 12);
		gtk_widget_set_margin_end(row, 12);
		gtk_widget_set_margin_top(row, 8);
		gtk_widget_set_margin_bottom(row, 8);
		g_autofree char *dn = day_name(json_array_get_string_element(dt, i), i);
		GtkWidget *l = gtk_label_new(dn);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_widget_set_hexpand(l, TRUE);
		GtkWidget *a = sky_new(32);
		sky_set(a, code_at(dcode, i), TRUE);
		g_autofree char *lo = degrees(num(dmin, i)), *hi = degrees(num(dmax, i));
		GtkWidget *ll = gtk_label_new(lo), *hl = gtk_label_new(hi);
		gtk_widget_add_css_class(ll, "dim-label");
		gtk_widget_add_css_class(hl, "heading");
		gtk_widget_set_size_request(ll, 44, -1);
		gtk_widget_set_size_request(hl, 44, -1);
		gtk_label_set_xalign(GTK_LABEL(ll), 1);
		gtk_label_set_xalign(GTK_LABEL(hl), 1);
		gtk_box_append(GTK_BOX(row), l);
		gtk_box_append(GTK_BOX(row), a);
		gtk_box_append(GTK_BOX(row), ll);
		gtk_box_append(GTK_BOX(row), hl);
		gtk_list_box_append(GTK_LIST_BOX(daily_list), row);
	}
	return TRUE;
}

static void show_updated(void)
{
	gint64 u = g_key_file_get_int64(conf, "Weather", "updated", NULL);
	if (u <= 0) {
		gtk_label_set_text(GTK_LABEL(updated_label), "");
		return;
	}
	g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(u);
	g_autoptr(GDateTime) today = g_date_time_new_now_local();
	int h24 = tantraos_clock_24h();
	g_autofree char *s = g_date_time_get_day_of_year(t) == g_date_time_get_day_of_year(today)
				     ? g_date_time_format(t, h24 ? "Updated %H:%M" : "Updated %-I:%M %p")
				     : g_date_time_format(t, h24 ? "Updated %e %b, %H:%M" : "Updated %e %b, %-I:%M %p");
	gtk_label_set_text(GTK_LABEL(updated_label), s);
}

static void fetch(void);

/* Shows the current place: its cached forecast now, a fresh one if that is old. */
static void show_place(gboolean force_fetch)
{
	g_autofree char *g = current_place();
	if (!g) {
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
		gtk_widget_set_sensitive(refresh_button, FALSE);
		return;
	}
	gtk_widget_set_sensitive(refresh_button, TRUE);
	g_autofree char *name = g_key_file_get_string(conf, g, "name", NULL);
	gtk_label_set_text(GTK_LABEL(place_label), name ? name : "");
	g_autofree char *cached_for = g_key_file_get_string(conf, "Weather", "cached", NULL);
	g_autofree char *json = NULL;
	gsize len = 0;
	gboolean have = g_strcmp0(cached_for, g) == 0 && g_file_get_contents(cache_path, &json, &len, NULL) &&
			show_forecast(json, len);
	if (have) {
		show_updated();
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "weather");
	} else {
		gtk_label_set_text(GTK_LABEL(updated_label), "Loading…");
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "loading");
	}
	gint64 u = g_key_file_get_int64(conf, "Weather", "updated", NULL);
	if (force_fetch || !have || g_get_real_time() / G_USEC_PER_SEC - u > STALE_SECONDS)
		fetch();
}

static void fetched(GObject *src, GAsyncResult *res, gpointer data)
{
	char *place = data;
	SoupMessage *msg = soup_session_get_async_result_message(SOUP_SESSION(src), res);
	g_autoptr(GError) err = NULL;
	g_autoptr(GBytes) body = soup_session_send_and_read_finish(SOUP_SESSION(src), res, &err);
	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_free(place);
		return;
	}
	g_autofree char *cur = current_place();
	gtk_widget_set_sensitive(refresh_button, TRUE);
	if (g_strcmp0(cur, place) != 0) {
		g_free(place);
		return;
	}
	gsize len = 0;
	const char *json = body ? g_bytes_get_data(body, &len) : NULL;
	if (!body || !msg || soup_message_get_status(msg) != SOUP_STATUS_OK || !show_forecast(json, len)) {
		if (err)
			g_message("forecast: %s", err->message);
		else if (msg)
			g_message("forecast: HTTP %u", soup_message_get_status(msg));
		toast("Couldn't get the weather. Check the connection.");
		if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "loading")) {
			gtk_label_set_text(GTK_LABEL(updated_label), "No weather yet");
			gtk_stack_set_visible_child_name(GTK_STACK(stack), "offline");
		}
		g_free(place);
		return;
	}
	g_file_set_contents(cache_path, json, len, NULL);
	g_key_file_set_string(conf, "Weather", "cached", place);
	g_key_file_set_int64(conf, "Weather", "updated", g_get_real_time() / G_USEC_PER_SEC);
	conf_save();
	show_updated();
	gtk_stack_set_visible_child_name(GTK_STACK(stack), "weather");
	g_free(place);
}

static void fetch(void)
{
	g_autofree char *g = current_place();
	if (!g)
		return;
	char la[G_ASCII_DTOSTR_BUF_SIZE], lo[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(la, sizeof la, "%.4f", g_key_file_get_double(conf, g, "lat", NULL));
	g_ascii_formatd(lo, sizeof lo, "%.4f", g_key_file_get_double(conf, g, "lon", NULL));
	g_autofree char *base = server("forecast", FORECAST);
	g_autofree char *uri = g_strdup_printf(
		"%s?latitude=%s&longitude=%s"
		"&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,wind_speed_10m,is_day"
		"&hourly=temperature_2m,weather_code&daily=weather_code,temperature_2m_max,temperature_2m_min"
		"&timezone=auto&forecast_days=7",
		base, la, lo);
	g_autoptr(SoupMessage) msg = soup_message_new("GET", uri);
	if (!msg) {
		toast("The weather server address is not valid.");
		return;
	}
	if (fetch_cancel) {
		g_cancellable_cancel(fetch_cancel);
		g_object_unref(fetch_cancel);
	}
	fetch_cancel = g_cancellable_new();
	gtk_widget_set_sensitive(refresh_button, FALSE);
	soup_session_send_and_read_async(session, msg, G_PRIORITY_DEFAULT, fetch_cancel, fetched, g_strdup(g));
}

/* ---- places and search ---- */

static void fill_saved(void);

static void use_place(const char *group)
{
	g_key_file_set_string(conf, "Weather", "current", group);
	conf_save();
	adw_navigation_view_pop_to_tag(nav, "weather");
	show_place(TRUE);
}

static void saved_delete(GtkButton *b, gpointer data)
{
	(void)data;
	const char *g = g_object_get_data(G_OBJECT(b), "group");
	g_autofree char *cur = current_place();
	gboolean was_current = g_strcmp0(cur, g) == 0;
	g_key_file_remove_group(conf, g, NULL);
	if (was_current) {
		gsize n = 0;
		g_auto(GStrv) groups = g_key_file_get_groups(conf, &n);
		char *next = NULL;
		for (gsize i = 0; i < n && !next; i++)
			if (g_str_has_prefix(groups[i], "place-"))
				next = groups[i];
		if (next)
			g_key_file_set_string(conf, "Weather", "current", next);
		else
			g_key_file_remove_key(conf, "Weather", "current", NULL);
	}
	conf_save();
	fill_saved();
	show_place(FALSE);
}

static void saved_activated(GtkListBox *lb, GtkListBoxRow *row, gpointer data)
{
	(void)lb;
	(void)data;
	use_place(g_object_get_data(G_OBJECT(row), "group"));
}

static void fill_saved(void)
{
	gtk_list_box_remove_all(GTK_LIST_BOX(saved_list));
	gsize n = 0, shown = 0;
	g_auto(GStrv) groups = g_key_file_get_groups(conf, &n);
	for (gsize i = 0; i < n; i++) {
		if (!g_str_has_prefix(groups[i], "place-"))
			continue;
		g_autofree char *name = g_key_file_get_string(conf, groups[i], "name", NULL);
		g_autofree char *region = g_key_file_get_string(conf, groups[i], "region", NULL);
		GtkWidget *row = adw_action_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), name ? name : "?");
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		if (region && *region)
			adw_action_row_set_subtitle(ADW_ACTION_ROW(row), region);
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
		g_object_set_data_full(G_OBJECT(row), "group", g_strdup(groups[i]), g_free);
		GtkWidget *del = gtk_button_new_from_icon_name("user-trash-symbolic");
		gtk_widget_set_valign(del, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(del, "flat");
		gtk_widget_set_tooltip_text(del, "Remove");
		g_object_set_data_full(G_OBJECT(del), "group", g_strdup(groups[i]), g_free);
		g_signal_connect(del, "clicked", G_CALLBACK(saved_delete), NULL);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), del);
		gtk_list_box_append(GTK_LIST_BOX(saved_list), row);
		shown++;
	}
	gtk_widget_set_visible(saved_group, shown > 0);
}

static void result_activated(GtkListBox *lb, GtkListBoxRow *row, gpointer data)
{
	(void)lb;
	(void)data;
	gint64 id = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(row), "id"));
	g_autofree char *group = g_strdup_printf("place-%" G_GINT64_FORMAT, id);
	g_key_file_set_string(conf, group, "name", g_object_get_data(G_OBJECT(row), "name"));
	g_key_file_set_string(conf, group, "region", g_object_get_data(G_OBJECT(row), "region"));
	g_key_file_set_double(conf, group, "lat", *(double *)g_object_get_data(G_OBJECT(row), "lat"));
	g_key_file_set_double(conf, group, "lon", *(double *)g_object_get_data(G_OBJECT(row), "lon"));
	fill_saved();
	use_place(group);
}

static const char *str(JsonObject *o, const char *m)
{
	return o && json_object_has_member(o, m) && JSON_NODE_HOLDS_VALUE(json_object_get_member(o, m))
		       ? json_object_get_string_member(o, m)
		       : NULL;
}

static void searched(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	SoupMessage *msg = soup_session_get_async_result_message(SOUP_SESSION(src), res);
	g_autoptr(GError) err = NULL;
	g_autoptr(GBytes) body = soup_session_send_and_read_finish(SOUP_SESSION(src), res, &err);
	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	gtk_list_box_remove_all(GTK_LIST_BOX(results_list));
	g_autoptr(JsonParser) p = json_parser_new();
	gsize len = 0;
	const char *json = body ? g_bytes_get_data(body, &len) : NULL;
	if (!body || !msg || soup_message_get_status(msg) != SOUP_STATUS_OK || !json_parser_load_from_data(p, json, len, NULL) ||
	    !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(p))) {
		if (err)
			g_message("search: %s", err->message);
		gtk_label_set_text(GTK_LABEL(search_status), "Couldn't search. Check the connection.");
		gtk_widget_set_visible(search_status, TRUE);
		return;
	}
	JsonObject *o = json_node_get_object(json_parser_get_root(p));
	JsonArray *r = array(o, "results");
	guint n = r ? json_array_get_length(r) : 0;
	for (guint i = 0; i < n; i++) {
		JsonObject *c = json_array_get_object_element(r, i);
		if (!c || !str(c, "name") || !json_object_has_member(c, "latitude"))
			continue;
		const char *admin = str(c, "admin1"), *country = str(c, "country");
		g_autofree char *region = admin && country && strcmp(admin, country) ? g_strdup_printf("%s, %s", admin, country)
								      : g_strdup(country ? country : admin ? admin : "");
		GtkWidget *row = adw_action_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), str(c, "name"));
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), region);
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
		double *la = g_new(double, 1), *lo = g_new(double, 1);
		*la = json_object_get_double_member(c, "latitude");
		*lo = json_object_get_double_member(c, "longitude");
		gint64 id = json_object_has_member(c, "id") ? json_object_get_int_member(c, "id") : (gint64)(fabs(*la * 1e4) * 1e5 + fabs(*lo * 1e4));
		g_object_set_data(G_OBJECT(row), "id", GSIZE_TO_POINTER((gsize)id));
		g_object_set_data_full(G_OBJECT(row), "name", g_strdup(str(c, "name")), g_free);
		g_object_set_data_full(G_OBJECT(row), "region", g_strdup(region), g_free);
		g_object_set_data_full(G_OBJECT(row), "lat", la, g_free);
		g_object_set_data_full(G_OBJECT(row), "lon", lo, g_free);
		gtk_list_box_append(GTK_LIST_BOX(results_list), row);
	}
	gtk_widget_set_visible(results_list, gtk_widget_get_first_child(results_list) != NULL);
	gtk_label_set_text(GTK_LABEL(search_status), "No places found");
	gtk_widget_set_visible(search_status, gtk_widget_get_first_child(results_list) == NULL);
}

static void search_changed(GtkSearchEntry *e, gpointer data)
{
	(void)data;
	const char *q = gtk_editable_get_text(GTK_EDITABLE(e));
	if (search_cancel) {
		g_cancellable_cancel(search_cancel);
		g_clear_object(&search_cancel);
	}
	g_autofree char *trimmed = g_strstrip(g_strdup(q));
	gboolean searching = g_utf8_strlen(trimmed, -1) >= 2;
	gtk_widget_set_visible(saved_group, !searching && gtk_widget_get_first_child(saved_list));
	gtk_list_box_remove_all(GTK_LIST_BOX(results_list));
	gtk_widget_set_visible(results_list, FALSE);
	gtk_widget_set_visible(search_status, FALSE);
	if (!searching)
		return;
	g_autofree char *base = server("geocoding", GEOCODING);
	g_autofree char *esc = g_uri_escape_string(trimmed, NULL, FALSE);
	g_autofree char *uri = g_strdup_printf("%s?name=%s&count=8&language=en&format=json", base, esc);
	g_autoptr(SoupMessage) msg = soup_message_new("GET", uri);
	if (!msg)
		return;
	search_cancel = g_cancellable_new();
	soup_session_send_and_read_async(session, msg, G_PRIORITY_DEFAULT, search_cancel, searched, NULL);
}

static void search_activate(GtkSearchEntry *e, gpointer data)
{
	(void)e;
	(void)data;
	GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(results_list), 0);
	if (first && gtk_widget_get_visible(results_list))
		result_activated(NULL, first, NULL);
}

static void open_search(void)
{
	gtk_editable_set_text(GTK_EDITABLE(search_entry), "");
	fill_saved();
	adw_navigation_view_push(nav, search_page);
	gtk_widget_grab_focus(search_entry);
}

static void search_clicked(GtkButton *b, gpointer data)
{
	(void)b;
	(void)data;
	open_search();
}

static void refresh_clicked(GtkButton *b, gpointer data)
{
	(void)b;
	(void)data;
	fetch();
}

static GtkWidget *boxed_list(void)
{
	GtkWidget *l = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(l), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(l, "boxed-list");
	return l;
}

static GtkWidget *scrolled(GtkWidget *child)
{
	GtkWidget *clamp = adw_clamp_new();
	adw_clamp_set_child(ADW_CLAMP(clamp), child);
	GtkWidget *sw = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), clamp);
	return sw;
}

static GtkWidget *build_search_page(void)
{
	search_entry = gtk_search_entry_new();
	gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search_entry), "Search for a city");
	gtk_widget_set_hexpand(search_entry, TRUE);
	g_signal_connect(search_entry, "search-changed", G_CALLBACK(search_changed), NULL);
	g_signal_connect(search_entry, "activate", G_CALLBACK(search_activate), NULL);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_top(box, 12);
	gtk_widget_set_margin_bottom(box, 12);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	results_list = boxed_list();
	gtk_widget_set_visible(results_list, FALSE);
	g_signal_connect(results_list, "row-activated", G_CALLBACK(result_activated), NULL);
	search_status = gtk_label_new("");
	gtk_widget_add_css_class(search_status, "dim-label");
	gtk_widget_set_margin_top(search_status, 24);
	gtk_widget_set_visible(search_status, FALSE);
	saved_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	GtkWidget *sh = gtk_label_new("Saved places");
	gtk_label_set_xalign(GTK_LABEL(sh), 0);
	gtk_widget_add_css_class(sh, "heading");
	saved_list = boxed_list();
	g_signal_connect(saved_list, "row-activated", G_CALLBACK(saved_activated), NULL);
	gtk_box_append(GTK_BOX(saved_group), sh);
	gtk_box_append(GTK_BOX(saved_group), saved_list);
	gtk_box_append(GTK_BOX(box), results_list);
	gtk_box_append(GTK_BOX(box), search_status);
	gtk_box_append(GTK_BOX(box), saved_group);

	GtkWidget *header = adw_header_bar_new();
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), search_entry);
	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), scrolled(box));
	search_page = adw_navigation_page_new(view, "Places");
	g_object_ref_sink(search_page);
	return view;
}

static GtkWidget *build_weather(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_top(box, 18);
	gtk_widget_set_margin_bottom(box, 18);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);

	place_label = gtk_label_new("");
	gtk_widget_add_css_class(place_label, "title-2");
	gtk_label_set_wrap(GTK_LABEL(place_label), TRUE);
	gtk_label_set_justify(GTK_LABEL(place_label), GTK_JUSTIFY_CENTER);
	updated_label = gtk_label_new("");
	gtk_widget_add_css_class(updated_label, "dim-label");
	gtk_widget_add_css_class(updated_label, "caption");

	GtkWidget *now = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_widget_set_halign(now, GTK_ALIGN_CENTER);
	now_icon = sky_new(112);
	GtkWidget *nv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_valign(nv, GTK_ALIGN_CENTER);
	temp_label = gtk_label_new("");
	gtk_widget_add_css_class(temp_label, "big-temp");
	gtk_label_set_xalign(GTK_LABEL(temp_label), 0);
	cond_label = gtk_label_new("");
	gtk_widget_add_css_class(cond_label, "title-4");
	gtk_label_set_xalign(GTK_LABEL(cond_label), 0);
	gtk_box_append(GTK_BOX(nv), temp_label);
	gtk_box_append(GTK_BOX(nv), cond_label);
	gtk_box_append(GTK_BOX(now), now_icon);
	gtk_box_append(GTK_BOX(now), nv);

	details_label = gtk_label_new("");
	gtk_widget_add_css_class(details_label, "dim-label");
	gtk_label_set_wrap(GTK_LABEL(details_label), TRUE);
	gtk_label_set_justify(GTK_LABEL(details_label), GTK_JUSTIFY_CENTER);

	hourly_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_widget_set_margin_top(hourly_box, 10);
	gtk_widget_set_margin_bottom(hourly_box, 10);
	gtk_widget_set_margin_start(hourly_box, 6);
	gtk_widget_set_margin_end(hourly_box, 6);
	GtkWidget *hs = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(hs), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(hs), hourly_box);
	gtk_widget_add_css_class(hs, "card");

	daily_list = boxed_list();

	gtk_box_append(GTK_BOX(box), place_label);
	gtk_box_append(GTK_BOX(box), updated_label);
	gtk_box_append(GTK_BOX(box), now);
	gtk_box_append(GTK_BOX(box), details_label);
	gtk_box_append(GTK_BOX(box), hs);
	gtk_box_append(GTK_BOX(box), daily_list);
	return scrolled(box);
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (win) {
		gtk_window_present(win);
		return;
	}
	conf_path = g_build_filename(g_get_home_dir(), "weather.ini", NULL);
	cache_path = g_build_filename(g_get_home_dir(), "forecast.json", NULL);
	conf = g_key_file_new();
	g_key_file_load_from_file(conf, conf_path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	session = soup_session_new_with_options("user-agent", "TantraOS-Weather/0.1", "timeout", 20, NULL);

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, ".big-temp { font-size: 56px; font-weight: 300; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, NULL);
	gtk_window_set_title(win, "Weather");
	gtk_window_set_default_size(win, 540, 1038);
	nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());

	GtkWidget *empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "find-location-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(empty), "No place yet");
	adw_status_page_set_description(ADW_STATUS_PAGE(empty), "Search for a city to see its weather.");
	GtkWidget *go = gtk_button_new_with_label("Search");
	gtk_widget_set_halign(go, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(go, "pill");
	gtk_widget_add_css_class(go, "suggested-action");
	g_signal_connect(go, "clicked", G_CALLBACK(search_clicked), NULL);
	adw_status_page_set_child(ADW_STATUS_PAGE(empty), go);

	GtkWidget *offline = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(offline), "network-workgroup-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(offline), "No weather yet");
	adw_status_page_set_description(ADW_STATUS_PAGE(offline), "Connect to the internet and tap refresh.");

	GtkWidget *spinner = adw_spinner_new();
	gtk_widget_set_size_request(spinner, 48, 48);
	gtk_widget_set_halign(spinner, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(spinner, GTK_ALIGN_CENTER);

	stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(stack), build_weather(), "weather");
	gtk_stack_add_named(GTK_STACK(stack), empty, "empty");
	gtk_stack_add_named(GTK_STACK(stack), offline, "offline");
	gtk_stack_add_named(GTK_STACK(stack), spinner, "loading");

	GtkWidget *header = adw_header_bar_new();
	GtkWidget *search = gtk_button_new_from_icon_name("system-search-symbolic");
	gtk_widget_set_tooltip_text(search, "Places");
	g_signal_connect(search, "clicked", G_CALLBACK(search_clicked), NULL);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), search);
	refresh_button = gtk_button_new_from_icon_name("view-refresh-symbolic");
	gtk_widget_set_tooltip_text(refresh_button, "Refresh");
	g_signal_connect(refresh_button, "clicked", G_CALLBACK(refresh_clicked), NULL);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), refresh_button);
	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), stack);
	toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
	adw_toast_overlay_set_child(toasts, view);
	AdwNavigationPage *main_page = adw_navigation_page_new(GTK_WIDGET(toasts), "Weather");
	adw_navigation_page_set_tag(main_page, "weather");
	adw_navigation_view_push(nav, main_page);
	build_search_page();

	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), GTK_WIDGET(nav));
	show_place(FALSE);
	gtk_window_present(win);
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Weather", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
