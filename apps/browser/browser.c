/*
 * TantraOS Browser: one web page at a time on WebKitGTK (the GTK 4 port,
 * webkitgtk-6.0). Back, forward, an address bar that also searches, reload or
 * stop, and a thin progress line. Sites get a mobile user agent, so they send
 * their phone pages; the phone's Back goes to the previous page.
 *
 * Memory comes first on a 2 GB phone: one tab, WebKit's memory-pressure limit
 * at 384 MB for the web process, and its page cache off. Pages open in the same
 * view, never a new window. Cookies and the cache live in $HOME (the app's own
 * data folder in the sandbox).
 */
#include <adwaita.h>
#include <webkit/webkit.h>

#include <tantraos/back.h>

#define SEARCH "https://duckduckgo.com/html/?q="
#define WEB_MEMORY_MB 384
#define MOBILE_UA "Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/605.1.15 (KHTML, like Gecko) " \
	"Version/18.0 Mobile Safari/605.1.15 TantraOS/0.1"

static GtkWindow *win;
static WebKitWebView *web;
static GtkWidget *entry, *back_button, *forward_button, *reload_button, *progress;

static const char start_page[] =
	"<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width'>"
	"<title>New page</title><style>"
	"body{font-family:sans-serif;margin:0;display:flex;align-items:center;justify-content:center;"
	"height:100vh;background:#f6f5f4;color:#3d3846}"
	"@media(prefers-color-scheme:dark){body{background:#242424;color:#deddda}}"
	"div{text-align:center;padding:24px}h1{font-weight:300;font-size:2em;margin:0 0 8px}p{opacity:.7}"
	"</style></head><body><div><h1>Browser</h1><p>Type an address or a search above.</p></div></body></html>";

/* An address if it looks like one, else a search. */
static char *to_uri(const char *text)
{
	g_autofree char *t = g_strstrip(g_strdup(text));
	if (!*t)
		return NULL;
	if (g_uri_peek_scheme(t) && (g_str_has_prefix(t, "http:") || g_str_has_prefix(t, "https:") ||
				     g_str_has_prefix(t, "file:") || g_str_has_prefix(t, "about:")))
		return g_strdup(t);
	gboolean spaces = strchr(t, ' ') != NULL;
	const char *colon = strchr(t, ':');
	gboolean hostlike = !spaces && (strchr(t, '.') || g_str_has_prefix(t, "localhost") ||
					(colon && g_ascii_isdigit(colon[1])));
	if (hostlike)
		return g_strconcat(g_str_has_prefix(t, "localhost") || g_str_has_prefix(t, "10.") ||
						   g_str_has_prefix(t, "192.168.") || g_str_has_prefix(t, "127.")
					   ? "http://"
					   : "https://",
				   t, NULL);
	g_autofree char *q = g_uri_escape_string(t, NULL, FALSE);
	return g_strconcat(SEARCH, q, NULL);
}

static void go(const char *text)
{
	g_autofree char *uri = to_uri(text);
	if (!uri)
		return;
	webkit_web_view_load_uri(web, uri);
	gtk_widget_grab_focus(GTK_WIDGET(web));
}

static void entry_activate(GtkEntry *e, gpointer d)
{
	(void)d;
	go(gtk_editable_get_text(GTK_EDITABLE(e)));
}

static void show_uri(void)
{
	const char *uri = webkit_web_view_get_uri(web);
	if (gtk_widget_has_focus(entry) || (gtk_widget_get_focus_child(entry) != NULL))
		return; /* the user is typing */
	gtk_editable_set_text(GTK_EDITABLE(entry), uri && strcmp(uri, "about:blank") ? uri : "");
}

static void update_buttons(void)
{
	gtk_widget_set_sensitive(back_button, webkit_web_view_can_go_back(web));
	gtk_widget_set_sensitive(forward_button, webkit_web_view_can_go_forward(web));
	gboolean loading = webkit_web_view_is_loading(web);
	gtk_button_set_icon_name(GTK_BUTTON(reload_button), loading ? "window-close-symbolic" : "view-refresh-symbolic");
	gtk_widget_set_tooltip_text(reload_button, loading ? "Stop" : "Reload");
}

static void uri_changed(GObject *o, GParamSpec *p, gpointer d)
{
	(void)o;
	(void)p;
	(void)d;
	show_uri();
	update_buttons();
}

static void loading_changed(GObject *o, GParamSpec *p, gpointer d)
{
	(void)o;
	(void)p;
	(void)d;
	update_buttons();
}

static gboolean hide_progress(gpointer d)
{
	(void)d;
	if (!webkit_web_view_is_loading(web))
		gtk_widget_set_visible(progress, FALSE);
	return G_SOURCE_REMOVE;
}

static void progress_changed(GObject *o, GParamSpec *p, gpointer d)
{
	(void)o;
	(void)p;
	(void)d;
	double f = webkit_web_view_get_estimated_load_progress(web);
	gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), f);
	if (f >= 1.0)
		g_timeout_add(300, hide_progress, NULL);
	else
		gtk_widget_set_visible(progress, TRUE);
}

static void title_changed(GObject *o, GParamSpec *p, gpointer d)
{
	(void)o;
	(void)p;
	(void)d;
	const char *t = webkit_web_view_get_title(web);
	gtk_window_set_title(win, t && *t ? t : "Browser");
}

static void back_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	(void)d;
	webkit_web_view_go_back(web);
}

static void forward_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	(void)d;
	webkit_web_view_go_forward(web);
}

static void reload_clicked(GtkButton *b, gpointer d)
{
	(void)b;
	(void)d;
	if (webkit_web_view_is_loading(web))
		webkit_web_view_stop_loading(web);
	else
		webkit_web_view_reload(web);
}

/* target=_blank and window.open(): load in this view instead of a new window */
static GtkWidget *create_view(WebKitWebView *v, WebKitNavigationAction *a, gpointer d)
{
	(void)v;
	(void)d;
	WebKitURIRequest *r = webkit_navigation_action_get_request(a);
	if (r)
		webkit_web_view_load_request(web, r);
	return NULL;
}

/* No download manager yet: say so instead of failing silently. */
static gboolean decide_policy(WebKitWebView *v, WebKitPolicyDecision *dec, WebKitPolicyDecisionType type, gpointer d)
{
	(void)v;
	(void)d;
	if (type != WEBKIT_POLICY_DECISION_TYPE_RESPONSE)
		return FALSE;
	WebKitResponsePolicyDecision *rd = WEBKIT_RESPONSE_POLICY_DECISION(dec);
	if (webkit_response_policy_decision_is_mime_type_supported(rd))
		return FALSE;
	webkit_policy_decision_ignore(dec);
	AdwDialog *dlg = adw_alert_dialog_new("Can't open this file", "Downloads are not supported yet.");
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dlg), "ok", "OK");
	adw_dialog_present(dlg, GTK_WIDGET(win));
	return TRUE;
}

static void entry_focus_leave(GtkEventControllerFocus *f, gpointer d)
{
	(void)f;
	(void)d;
	show_uri();
}

static gboolean key_pressed(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType mods, gpointer d)
{
	(void)k;
	(void)code;
	(void)d;
	if (keyval == GDK_KEY_Left && (mods & GDK_ALT_MASK)) {
		webkit_web_view_go_back(web);
		return TRUE;
	}
	if ((keyval == GDK_KEY_Right && (mods & GDK_ALT_MASK)) || keyval == GDK_KEY_Forward) {
		webkit_web_view_go_forward(web);
		return TRUE;
	}
	if ((keyval == GDK_KEY_l && (mods & GDK_CONTROL_MASK)) || keyval == GDK_KEY_F6) {
		gtk_widget_grab_focus(entry);
		gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
		return TRUE;
	}
	if (keyval == GDK_KEY_F5 || (keyval == GDK_KEY_r && (mods & GDK_CONTROL_MASK))) {
		webkit_web_view_reload(web);
		return TRUE;
	}
	return FALSE;
}

/* The phone's Back (tantraos-back.h): the previous page, if there is one;
 * otherwise the window minimizes and the phone goes home. */
static gboolean browser_back(void)
{
	if (!webkit_web_view_can_go_back(web))
		return FALSE;
	webkit_web_view_go_back(web);
	return TRUE;
}

static GtkWidget *button(const char *icon, const char *tip, GCallback cb)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon);
	gtk_widget_set_tooltip_text(b, tip);
	g_signal_connect(b, "clicked", cb, NULL);
	return b;
}

static void activate(GtkApplication *app, gpointer d)
{
	(void)d;
	if (win) {
		gtk_window_present(win);
		return;
	}
	g_autofree char *data = g_build_filename(g_get_home_dir(), "web", NULL);
	g_autofree char *cache = g_build_filename(g_get_home_dir(), "web-cache", NULL);
	WebKitNetworkSession *ns = webkit_network_session_new(data, cache);
	WebKitWebsiteDataManager *dm = webkit_network_session_get_website_data_manager(ns);
	webkit_website_data_manager_set_favicons_enabled(dm, FALSE);
	g_autofree char *cookies = g_build_filename(data, "cookies.sqlite", NULL);
	webkit_cookie_manager_set_persistent_storage(webkit_network_session_get_cookie_manager(ns), cookies,
						     WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
	webkit_cookie_manager_set_accept_policy(webkit_network_session_get_cookie_manager(ns),
						WEBKIT_COOKIE_POLICY_ACCEPT_NO_THIRD_PARTY);

	WebKitMemoryPressureSettings *mp = webkit_memory_pressure_settings_new();
	webkit_memory_pressure_settings_set_memory_limit(mp, WEB_MEMORY_MB);
	/* the web process's limit is a construct-only property of the context */
	WebKitWebContext *ctx = g_object_new(WEBKIT_TYPE_WEB_CONTEXT, "memory-pressure-settings", mp, NULL);
	webkit_memory_pressure_settings_free(mp);
	webkit_web_context_set_cache_model(ctx, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

	WebKitSettings *s = webkit_settings_new();
	webkit_settings_set_enable_page_cache(s, FALSE);
	/* No GPU driver on the phones yet: WebKit composites in software (cairo);
	 * its GL path would run on Mesa's software renderer, much slower. */
	webkit_settings_set_hardware_acceleration_policy(s, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
	webkit_settings_set_enable_developer_extras(s, FALSE);
	webkit_settings_set_enable_back_forward_navigation_gestures(s, TRUE);
	/* WebKit's own user agent says desktop Linux, so sites send their desktop
	 * pages. Say mobile, as an Android phone does (sites look for "Android"
	 * and "Mobile"), keeping WebKit's engine tokens. */
	webkit_settings_set_user_agent(s, MOBILE_UA);

	web = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "network-session", ns, "web-context", ctx,
					   "settings", s, NULL));
	g_object_unref(s);
	g_object_unref(ctx);
	g_object_unref(ns);
	gtk_widget_set_vexpand(GTK_WIDGET(web), TRUE);
	g_signal_connect(web, "notify::uri", G_CALLBACK(uri_changed), NULL);
	g_signal_connect(web, "notify::is-loading", G_CALLBACK(loading_changed), NULL);
	g_signal_connect(web, "notify::estimated-load-progress", G_CALLBACK(progress_changed), NULL);
	g_signal_connect(web, "notify::title", G_CALLBACK(title_changed), NULL);
	g_signal_connect(web, "create", G_CALLBACK(create_view), NULL);
	g_signal_connect(web, "decide-policy", G_CALLBACK(decide_policy), NULL);

	win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(win, browser_back);
	gtk_window_set_title(win, "Browser");
	gtk_window_set_default_size(win, 540, 1038);
	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(key_pressed), NULL);
	gtk_widget_add_controller(GTK_WIDGET(win), keys);

	entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Search or type an address");
	gtk_entry_set_input_purpose(GTK_ENTRY(entry), GTK_INPUT_PURPOSE_URL);
	gtk_entry_set_input_hints(GTK_ENTRY(entry), GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_LOWERCASE);
	gtk_widget_set_hexpand(entry, TRUE);
	g_signal_connect(entry, "activate", G_CALLBACK(entry_activate), NULL);
	GtkEventController *focus = gtk_event_controller_focus_new();
	g_signal_connect(focus, "leave", G_CALLBACK(entry_focus_leave), NULL);
	gtk_widget_add_controller(entry, focus);

	back_button = button("go-previous-symbolic", "Back", G_CALLBACK(back_clicked));
	forward_button = button("go-next-symbolic", "Forward", G_CALLBACK(forward_clicked));
	reload_button = button("view-refresh-symbolic", "Reload", G_CALLBACK(reload_clicked));
	GtkWidget *header = adw_header_bar_new();
	adw_header_bar_set_show_title(ADW_HEADER_BAR(header), TRUE);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), back_button);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), forward_button);
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), entry);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), reload_button);

	progress = gtk_progress_bar_new();
	gtk_widget_add_css_class(progress, "osd");
	gtk_widget_set_valign(progress, GTK_ALIGN_START);
	gtk_widget_set_visible(progress, FALSE);
	GtkWidget *overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(web));
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), progress);

	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), overlay);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), view);
	update_buttons();
	gtk_window_present(win);
	webkit_web_view_load_html(web, start_page, "about:blank");
	gtk_widget_grab_focus(entry);
}

static void open_files(GApplication *app, GFile **files, int n, const char *hint, gpointer d)
{
	(void)hint;
	(void)d;
	activate(GTK_APPLICATION(app), NULL);
	if (n > 0) {
		g_autofree char *uri = g_file_get_uri(files[0]);
		webkit_web_view_load_uri(web, uri);
	}
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Browser", G_APPLICATION_HANDLES_OPEN);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	g_signal_connect(app, "open", G_CALLBACK(open_files), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
