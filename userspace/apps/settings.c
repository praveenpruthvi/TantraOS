/*
 * TantraOS Settings (PLAN.md M1.10), GTK 4 + libadwaita.
 *
 * Connections, display and do-not-disturb are the quick settings of
 * tantraos-settingsd (system bus, org.tantraos.QuickSettings1): the app reads
 * them with GetAll, follows PropertiesChanged and writes with Set, so the app
 * and the quick-settings shade always agree. The Wi-Fi page lists and joins
 * networks through iwd and shows the addresses systemd-networkd got; the VPN page keeps WireGuard VPNs in settingsd
 * (org.tantraos.Vpn1). The Developer mode page drives tantraos-devd (Debian). The PIN page runs tantraos-pin
 * (PINs go through its stdin, never the command line). Storage, memory and
 * About read /data, /proc and /sys directly.
 */
#include <adwaita.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>

#include <tantraos/back.h>

#define QS_NAME "org.tantraos.Settings"
#define QS_PATH "/org/tantraos/Settings"
#define QS_IFACE "org.tantraos.QuickSettings1"
#define PIN_TOOL "/usr/bin/tantraos-pin"
#define DATA_DIR "/data"

typedef struct {
	const char *prop, *title, *subtitle;
	GtkWidget *row;
} QsBool;

enum { QS_WIFI, QS_BT, QS_MOBILE, QS_FLIGHT, QS_ROTATION, QS_DND, QS_GESTURES, QS_N };
static QsBool qs[QS_N] = {
	[QS_WIFI] = { "WiFi", "Wi-Fi", NULL, NULL },
	[QS_BT] = { "Bluetooth", "Bluetooth", NULL, NULL },
	[QS_MOBILE] = { "MobileData", "Mobile data", NULL, NULL },
	[QS_FLIGHT] = { "FlightMode", "Flight mode", "Turns off every radio", NULL },
	[QS_ROTATION] = { "RotationLock", "Rotation lock", "Keep the screen upright", NULL },
	[QS_DND] = { "DoNotDisturb", "Do not disturb", "Only urgent notifications show a banner", NULL },
	[QS_GESTURES] = { "GestureNavigation", "Gesture navigation",
			  "Swipe up for home, up and hold for recent apps, in from a side to go back", NULL },
};

static struct {
	GtkWindow *win;
	AdwNavigationView *nav;
	AdwToastOverlay *toasts;
	GDBusConnection *sysbus;
	guint qs_signal;
	gboolean updating; /* setting widgets from D-Bus: do not write back */
	GtkWidget *qs_groups[2];
	GtkWidget *bright;
	guint bright_timer;
	GtkWidget *storage_row, *memory_row, *pin_row;
	gboolean pin_set;
	long pin_wait;
	/* System update page (M6) */
	GtkWidget *upd_status, *upd_progress, *upd_button, *upd_version, *upd_note;
	guint upd_signal;
	char upd_state[16];
} S;

static void toast(const char *msg)
{
	adw_toast_overlay_add_toast(S.toasts, adw_toast_new(msg));
}

/* Languages of the on-screen keyboard (userspace/home/keyboards.h), all the
 * scripts of India's official languages; several languages share a script. */
static struct { const char *id, *name, *what; } kbds[] = {
	{ "hi", "हिन्दी", "Hindi, Marathi, Nepali, Sanskrit, Konkani, Maithili, Dogri, Bodo" },
	{ "bn", "বাংলা", "Bengali, Assamese" },
	{ "te", "తెలుగు", "Telugu" },
	{ "ta", "தமிழ்", "Tamil" },
	{ "ur", "اردو", "Urdu" },
	{ "gu", "ગુજરાતી", "Gujarati" },
	{ "kn", "ಕನ್ನಡ", "Kannada" },
	{ "or", "ଓଡ଼ିଆ", "Odia" },
	{ "ml", "മലയാളം", "Malayalam" },
	{ "pa", "ਪੰਜਾਬੀ", "Punjabi" },
	{ "sat", "ᱥᱟᱱᱛᱟᱲᱤ", "Santali" },
	{ "mni", "ꯃꯤꯇꯩꯂꯣꯟ", "Manipuri" },
};
static struct {
	char ids[64];				/* "hi,te" */
	GtkWidget *row[G_N_ELEMENTS(kbds)];	/* NULL while the page is closed */
	GtkWidget *main_row;
} KB;

static gboolean kbd_on(int i)
{
	g_auto(GStrv) ids = g_strsplit(KB.ids, ",", -1);
	return g_strv_contains((const char *const *)ids, kbds[i].id);
}

static void kbd_show(void)
{
	g_autoptr(GString) s = g_string_new("English");
	gboolean was = S.updating;
	S.updating = TRUE;
	for (unsigned i = 0; i < G_N_ELEMENTS(kbds); i++) {
		if (kbd_on(i))
			g_string_append_printf(s, ", %s", kbds[i].name);
		if (KB.row[i])
			adw_switch_row_set_active(ADW_SWITCH_ROW(KB.row[i]), kbd_on(i));
	}
	S.updating = was;
	if (KB.main_row)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(KB.main_row), s->str);
}

/* ---- quick settings over D-Bus ---- */

static void qs_apply(GVariant *props)
{
	GVariantIter it;
	const char *key;
	GVariant *v;

	S.updating = TRUE;
	g_variant_iter_init(&it, props);
	while (g_variant_iter_next(&it, "{&sv}", &key, &v)) {
		for (int i = 0; i < QS_N; i++)
			if (!strcmp(key, qs[i].prop) && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
				g_object_set(qs[i].row, "active", g_variant_get_boolean(v), NULL);
		if (!strcmp(key, "Brightness") && g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32) && !S.bright_timer)
			gtk_range_set_value(GTK_RANGE(S.bright), g_variant_get_uint32(v));
		if (!strcmp(key, "Keyboards") && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING)) {
			g_strlcpy(KB.ids, g_variant_get_string(v, NULL), sizeof(KB.ids));
			kbd_show();
		}
		g_variant_unref(v);
	}
	S.updating = FALSE;
}

static void qs_available(gboolean on)
{
	for (unsigned i = 0; i < G_N_ELEMENTS(S.qs_groups); i++) {
		gtk_widget_set_sensitive(S.qs_groups[i], on);
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(S.qs_groups[i]),
						      on ? NULL : "The settings service is not running");
	}
}

static void qs_getall_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r) {
		g_warning("settings: GetAll: %s", err->message);
		qs_available(FALSE);
		return;
	}
	g_autoptr(GVariant) props = g_variant_get_child_value(r, 0);
	qs_available(TRUE);
	qs_apply(props);
}

static void qs_refresh(void)
{
	g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "GetAll",
			       g_variant_new("(s)", QS_IFACE), G_VARIANT_TYPE("(a{sv})"),
			       G_DBUS_CALL_FLAGS_NONE, 3000, NULL, qs_getall_done, NULL);
}

static void qs_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
		       const char *signal, GVariant *params, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)params, (void)data;
	qs_refresh(); /* also covers properties sent as "invalidated" */
}

static void qs_set_done(GObject *src, GAsyncResult *res, gpointer data)
{
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r) {
		g_autofree char *msg = g_strdup_printf("Could not change %s", (const char *)data);
		g_warning("settings: Set %s: %s", (const char *)data, err->message);
		toast(msg);
		qs_refresh();
	}
}

static void qs_set(const char *prop, GVariant *value)
{
	g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "Set",
			       g_variant_new("(ssv)", QS_IFACE, prop, value), NULL,
			       G_DBUS_CALL_FLAGS_NONE, 3000, NULL, qs_set_done, (gpointer)prop);
}

static void on_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	(void)pspec;
	QsBool *q = data;
	gboolean on;
	g_object_get(row, "active", &on, NULL);	/* an AdwSwitchRow, or the Wi-Fi row's GtkSwitch */
	if (!S.updating)
		qs_set(q->prop, g_variant_new_boolean(on));
}

static gboolean bright_send(gpointer data)
{
	(void)data;
	S.bright_timer = 0;
	qs_set("Brightness", g_variant_new_uint32((guint32)gtk_range_get_value(GTK_RANGE(S.bright))));
	return G_SOURCE_REMOVE;
}

static void on_bright(GtkRange *r, gpointer data)
{
	(void)r, (void)data;
	if (S.updating)
		return;
	/* the slider moves many steps a second while dragged: send at most ~8/s */
	if (!S.bright_timer)
		S.bright_timer = g_timeout_add(120, bright_send, NULL);
}

static void qs_appeared(GDBusConnection *c, const char *name, const char *owner, gpointer data)
{
	(void)c, (void)name, (void)owner, (void)data;
	qs_refresh();
}

static void qs_vanished(GDBusConnection *c, const char *name, gpointer data)
{
	(void)c, (void)name, (void)data;
	qs_available(FALSE);
}

static void wifi_start(void);
static void vpn_start(void);
static void dev_start(void);
static void time_start(void);

static void qs_connect(void)
{
	g_autoptr(GError) err = NULL;
	S.sysbus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
	if (!S.sysbus) {
		g_warning("settings: system bus: %s", err->message);
		qs_available(FALSE);
		return;
	}
	S.qs_signal = g_dbus_connection_signal_subscribe(S.sysbus, QS_NAME, "org.freedesktop.DBus.Properties",
							 "PropertiesChanged", QS_PATH, QS_IFACE,
							 G_DBUS_SIGNAL_FLAGS_NONE, qs_changed, NULL, NULL);
	g_bus_watch_name_on_connection(S.sysbus, QS_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE, qs_appeared,
				       qs_vanished, NULL, NULL);
	wifi_start();
	vpn_start();
	dev_start();
	time_start();
}

/* ---- small builders ---- */

static GtkWidget *group(GtkWidget *page, const char *title)
{
	GtkWidget *g = adw_preferences_group_new();
	if (title)
		adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), title);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
	return g;
}

static GtkWidget *switch_row(GtkWidget *grp, QsBool *q)
{
	q->row = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(q->row), q->title);
	if (q->subtitle)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(q->row), q->subtitle);
	g_signal_connect(q->row, "notify::active", G_CALLBACK(on_switch), q);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(grp), q->row);
	return q->row;
}

/* A row that opens a subpage (activatable, with a chevron). */
static GtkWidget *nav_row(GtkWidget *grp, const char *icon, const char *title, GCallback cb)
{
	GtkWidget *r = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	if (icon)
		adw_action_row_add_prefix(ADW_ACTION_ROW(r), gtk_image_new_from_icon_name(icon));
	adw_action_row_add_suffix(ADW_ACTION_ROW(r), gtk_image_new_from_icon_name("go-next-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), TRUE);
	g_signal_connect(r, "activated", cb, NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(grp), r);
	return r;
}

/* A read-only "name: value" row; returns it so the value can be updated. */
static GtkWidget *info_row(GtkWidget *grp, const char *title, const char *value)
{
	GtkWidget *r = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(r), value ? value : "");
	adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(r), TRUE);
	gtk_widget_add_css_class(r, "property");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(grp), r);
	return r;
}

/* A page with a header bar, pushed onto the navigation view. */
static AdwNavigationPage *push_page(const char *title, const char *tag, GtkWidget *content)
{
	GtkWidget *tv = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), adw_header_bar_new());
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), content);
	AdwNavigationPage *p = adw_navigation_page_new_with_tag(tv, title, tag);
	adw_navigation_view_push(S.nav, p);
	return p;
}

/* ---- Wi-Fi networks (iwd: net.connman.iwd on the system bus) ----
 *
 * The page lists what the first iwd station sees (Station.GetOrderedNetworks),
 * connects with Network.Connect and shows the connected network. For a new
 * secured network iwd asks for the password through an agent: this app
 * registers one (AgentManager.RegisterAgent) and answers RequestPassphrase
 * with a dialog. iwd keeps the networks it has joined ("saved"); Forget
 * removes one. The user account is in the netdev group, which iwd's D-Bus
 * policy lets in; only system apps get the system bus.
 */

#define IWD_NAME "net.connman.iwd"
#define IWD_DEVICE "net.connman.iwd.Device"
#define IWD_STATION "net.connman.iwd.Station"
#define IWD_NETWORK "net.connman.iwd.Network"
#define IWD_KNOWN "net.connman.iwd.KnownNetwork"
#define IWD_AGENT_CANCELED "net.connman.iwd.Agent.Error.Canceled"
#define WIFI_AGENT_PATH "/org/tantraos/Settings/WifiAgent"

static struct {
	GDBusObjectManager *om;
	guint agent_obj;
	GtkWidget *list, *page;		/* the open page, else NULL */
	GPtrArray *rows;
	GtkWidget *conn_row;		/* the connected network's row, else NULL */
	const char *conn_signal;
	char *ip;			/* the phone's IPv4 address, else NULL */
	guint refresh_id, net_signal;
	GDBusMethodInvocation *ask;	/* a passphrase request the dialog answers */
	AdwAlertDialog *ask_dialog;
	GtkWidget *ask_entry;
} W;

static GVariant *iwd_prop(GDBusProxy *p, const char *name)
{
	return p ? g_dbus_proxy_get_cached_property(p, name) : NULL;
}

static char *iwd_str(GDBusProxy *p, const char *name)
{
	g_autoptr(GVariant) v = iwd_prop(p, name);
	return v && (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) ||
		     g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH)) ? g_variant_dup_string(v, NULL) : NULL;
}

static gboolean iwd_bool(GDBusProxy *p, const char *name)
{
	g_autoptr(GVariant) v = iwd_prop(p, name);
	return v && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v);
}

static GDBusProxy *iwd_iface(const char *path, const char *iface)
{
	return W.om && path ? G_DBUS_PROXY(g_dbus_object_manager_get_interface(W.om, path, iface)) : NULL;
}

/* The station: the first device in station mode, by object path. */
static GDBusProxy *wifi_station(void)
{
	GDBusProxy *best = NULL;
	if (!W.om)
		return NULL;
	GList *objs = g_dbus_object_manager_get_objects(W.om);
	for (GList *l = objs; l; l = l->next) {
		GDBusInterface *i = g_dbus_object_get_interface(l->data, IWD_STATION);
		if (!i)
			continue;
		if (!best || strcmp(g_dbus_proxy_get_object_path(G_DBUS_PROXY(i)),
				    g_dbus_proxy_get_object_path(best)) < 0) {
			if (best)
				g_object_unref(best);
			best = G_DBUS_PROXY(i);
		} else {
			g_object_unref(i);
		}
	}
	g_list_free_full(objs, g_object_unref);
	return best;
}

static const char *wifi_signal(gint16 strength)	/* 100 * dBm */
{
	return strength >= -6000 ? "Strong signal" : strength >= -7000 ? "Good signal"
	     : strength >= -8000 ? "Fair signal" : "Weak signal";
}

static void wifi_connect_done(GObject *src, GAsyncResult *res, gpointer data)
{
	g_autofree char *name = data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
	g_autofree char *msg = NULL;
	if (r) {
		msg = g_strdup_printf("Connected to %s", name);
	} else {
		g_autofree char *remote = g_dbus_error_get_remote_error(err);
		g_warning("settings: connect %s: %s", name, err->message);
		if (remote && (!strcmp(remote, "net.connman.iwd.Aborted") || !strcmp(remote, IWD_AGENT_CANCELED)))
			return;	/* cancelled: nothing to say */
		if (remote && !strcmp(remote, "net.connman.iwd.NotSupported"))
			msg = g_strdup_printf("%s uses security this phone does not support", name);
		else if (remote && !strcmp(remote, "net.connman.iwd.InProgress"))
			msg = g_strdup("Already connecting");
		else
			msg = g_strdup_printf("Could not connect to %s. Check the password and try again.", name);
	}
	toast(msg);
}

static void wifi_connect(const char *path)
{
	g_autoptr(GDBusProxy) net = iwd_iface(path, IWD_NETWORK);
	if (!net)
		return;
	char *name = iwd_str(net, "Name");
	g_autofree char *msg = g_strdup_printf("Connecting to %s…", name ? name : "");
	toast(msg);
	/* no timeout: iwd may first wait for the password dialog */
	g_dbus_proxy_call(net, "Connect", NULL, G_DBUS_CALL_FLAGS_NONE, G_MAXINT, NULL, wifi_connect_done, name);
}

static void wifi_call_done(GObject *src, GAsyncResult *res, gpointer data)
{
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
	if (!r) {
		g_warning("settings: %s: %s", (const char *)data, err->message);
		toast("Wi-Fi did not respond");
	}
}

/* ---- the connected network's details ----
 *
 * Addresses come from systemd-networkd (org.freedesktop.network1: the link's
 * Describe, JSON), signal, speed and security from iwd's StationDiagnostic.
 * The networks page shows the IP address on the connected network's row; its
 * details page has the rest and is read again every few seconds while open. */

#define NETD_NAME "org.freedesktop.network1"
#define NETD_PATH "/org/freedesktop/network1"

static struct {
	GtkWidget *page;		/* the open page, else NULL */
	char *path;			/* the network's iwd object */
	GtkWidget *status, *ip, *mask, *router, *dns, *ip6, *mac;
	GtkWidget *signal, *speed, *band, *security;
	guint timer;
} WD;

/* An address as networkd writes it: an array of 4 or 16 bytes. */
static char *json_address(JsonObject *o, const char *key)
{
	guint8 b[16];
	JsonNode *n = json_object_get_member(o, key);
	if (!n || !JSON_NODE_HOLDS_ARRAY(n))
		return NULL;
	JsonArray *a = json_node_get_array(n);
	guint len = json_array_get_length(a);
	if (len != 4 && len != 16)
		return NULL;
	for (guint i = 0; i < len; i++)
		b[i] = (guint8)json_array_get_int_element(a, i);
	g_autoptr(GInetAddress) ia = g_inet_address_new_from_bytes(b, len == 4 ? G_SOCKET_FAMILY_IPV4
									       : G_SOCKET_FAMILY_IPV6);
	return g_inet_address_to_string(ia);
}

static JsonArray *json_list(JsonObject *o, const char *key)
{
	JsonNode *n = json_object_get_member(o, key);
	return n && JSON_NODE_HOLDS_ARRAY(n) ? json_node_get_array(n) : NULL;
}

/* A details row: hidden while there is nothing to show. */
static void detail_set(GtkWidget *row, const char *value)
{
	if (g_strcmp0(adw_action_row_get_subtitle(ADW_ACTION_ROW(row)), value ? value : ""))
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), value ? value : "");
	gtk_widget_set_visible(row, value && *value);
}

static void wifi_conn_row_show(void)
{
	if (!W.conn_row)
		return;
	g_autofree char *sub = W.ip ? g_strdup_printf("Connected · %s · %s", W.ip, W.conn_signal)
				    : g_strdup_printf("Connected · %s", W.conn_signal);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(W.conn_row), sub);
}

static void net_show(JsonObject *link)
{
	g_autofree char *ip = NULL, *mask = NULL, *router = NULL;
	g_autoptr(GString) ip6 = g_string_new(NULL);
	g_autoptr(GString) dns = g_string_new(NULL);
	g_autofree char *ip6_local = NULL;
	JsonArray *a = link ? json_list(link, "Addresses") : NULL;

	for (guint i = 0; a && i < json_array_get_length(a); i++) {
		JsonObject *o = json_array_get_object_element(a, i);
		char *addr = json_address(o, "Address");
		if (addr && !strchr(addr, ':') && !ip) {
			gint64 bits = json_object_get_int_member_with_default(o, "PrefixLength", 0);
			guint32 m = bits > 0 && bits <= 32 ? G_MAXUINT32 << (32 - bits) : 0;
			mask = g_strdup_printf("%u.%u.%u.%u", m >> 24, m >> 16 & 255, m >> 8 & 255, m & 255);
			ip = g_steal_pointer(&addr);
		} else if (addr && strchr(addr, ':')) {
			if (!g_strcmp0(json_object_get_string_member_with_default(o, "ScopeString", ""), "link")) {
				g_free(ip6_local);
				ip6_local = g_steal_pointer(&addr);
			} else {
				g_string_append_printf(ip6, "%s%s", ip6->len ? "\n" : "", addr);
			}
		}
		g_free(addr);
	}
	a = link ? json_list(link, "Routes") : NULL;
	for (guint i = 0; a && i < json_array_get_length(a) && !router; i++) {
		JsonObject *o = json_array_get_object_element(a, i);
		if (json_object_get_int_member_with_default(o, "DestinationPrefixLength", -1) == 0)
			router = json_address(o, "Gateway");
	}
	a = link ? json_list(link, "DNS") : NULL;
	for (guint i = 0; a && i < json_array_get_length(a); i++) {
		g_autofree char *d = json_address(json_array_get_object_element(a, i), "Address");
		if (d)
			g_string_append_printf(dns, "%s%s", dns->len ? "\n" : "", d);
	}

	if (g_strcmp0(W.ip, ip)) {
		g_free(W.ip);
		W.ip = g_strdup(ip);
		wifi_conn_row_show();
	}
	if (!WD.page)
		return;
	g_autoptr(GDBusProxy) net = iwd_iface(WD.path, IWD_NETWORK);
	gboolean on = iwd_bool(net, "Connected");
	detail_set(WD.status, !on ? "Not connected" : ip ? "Connected" : "Connected, waiting for an IP address");
	detail_set(WD.ip, on ? ip : NULL);
	detail_set(WD.mask, on ? mask : NULL);
	detail_set(WD.router, on ? router : NULL);
	detail_set(WD.dns, on ? dns->str : NULL);
	detail_set(WD.ip6, on ? (ip6->len ? ip6->str : ip6_local) : NULL);
}

static void net_described(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonObject *link = NULL;
	if (r) {
		const char *text;
		g_variant_get(r, "(&s)", &text);
		if (json_parser_load_from_data(parser, text, -1, &err)) {
			JsonNode *root = json_parser_get_root(parser);
			link = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
		}
	}
	if (err)
		g_warning("settings: network details: %s", err->message);
	net_show(link);
}

static void net_link_found(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r) {	/* Wi-Fi was turned off, or networkd is not running */
		net_show(NULL);
		return;
	}
	const char *path;
	g_variant_get(r, "(i&o)", NULL, &path);
	g_dbus_connection_call(S.sysbus, NETD_NAME, path, NETD_NAME ".Link", "Describe", NULL,
			       G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL,
			       net_described, NULL);
}

static void net_diagnosed(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	g_autoptr(GVariant) d = r ? g_variant_get_child_value(r, 0) : NULL;
	g_autofree char *signal = NULL, *speed = NULL, *band = NULL;
	const char *security = NULL;
	guint32 freq, rate;
	guint16 chan;
	gint16 rssi;
	if (!WD.page)
		return;
	if (d && g_variant_lookup(d, "RSSI", "n", &rssi))
		signal = g_strdup_printf("%s (%d dBm)", wifi_signal(rssi * 100), rssi);
	if (d && g_variant_lookup(d, "TxBitrate", "u", &rate))	/* 100 kbit/s */
		speed = g_strdup_printf("%u Mbit/s", rate / 10);
	if (d && g_variant_lookup(d, "Frequency", "u", &freq)) {
		const char *b = freq < 3000 ? "2.4 GHz" : freq < 5925 ? "5 GHz" : "6 GHz";
		band = g_variant_lookup(d, "Channel", "q", &chan) ? g_strdup_printf("%s, channel %u", b, chan)
								  : g_strdup(b);
	}
	if (d)
		g_variant_lookup(d, "Security", "&s", &security);
	detail_set(WD.signal, signal);
	detail_set(WD.speed, speed);
	detail_set(WD.band, band);
	detail_set(WD.security, security);
}

/* Reads the addresses (and the details, while their page is open). */
static void net_read(void)
{
	g_autoptr(GDBusProxy) st = wifi_station();
	const char *path = st ? g_dbus_proxy_get_object_path(st) : NULL;
	g_autoptr(GDBusProxy) dev = iwd_iface(path, IWD_DEVICE);
	g_autofree char *ifname = iwd_str(dev, "Name");
	if (!ifname) {
		net_show(NULL);
		return;
	}
	g_dbus_connection_call(S.sysbus, NETD_NAME, NETD_PATH, NETD_NAME ".Manager", "GetLinkByName",
			       g_variant_new("(s)", ifname), G_VARIANT_TYPE("(io)"),
			       G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL, net_link_found, NULL);
	if (!WD.page)
		return;
	g_autofree char *mac = iwd_str(dev, "Address");
	detail_set(WD.mac, mac);
	g_dbus_connection_call(S.sysbus, IWD_NAME, path, "net.connman.iwd.StationDiagnostic", "GetDiagnostics",
			       NULL, G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL,
			       net_diagnosed, NULL);
}

static void net_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
			const char *signal, GVariant *params, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)params, (void)data;
	net_read();
}

static gboolean wifi_details_tick(gpointer data)
{
	(void)data;
	if (gtk_window_is_active(S.win))	/* not behind the lock screen */
		net_read();
	return G_SOURCE_CONTINUE;
}

static void wifi_disconnect(void)
{
	g_autoptr(GDBusProxy) st = wifi_station();
	if (st)
		g_dbus_proxy_call(st, "Disconnect", NULL, G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
				  wifi_call_done, "Disconnect");
	adw_navigation_view_pop(S.nav);
}

static void wifi_forget(void)
{
	g_autoptr(GDBusProxy) net = iwd_iface(WD.path, IWD_NETWORK);
	g_autofree char *known = iwd_str(net, "KnownNetwork");
	g_autoptr(GDBusProxy) kn = iwd_iface(known, IWD_KNOWN);
	if (kn)
		g_dbus_proxy_call(kn, "Forget", NULL, G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
				  wifi_call_done, "Forget");
	adw_navigation_view_pop(S.nav);
}

static void wifi_details_closed(GtkWidget *p, gpointer page)
{
	(void)p;
	if (WD.page != page)
		return;
	g_source_remove(WD.timer);
	g_free(WD.path);
	memset(&WD, 0, sizeof(WD));
}

static GtkWidget *wifi_details_button(GtkWidget *box, const char *label, GCallback cb)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	gtk_widget_add_css_class(b, "pill");
	gtk_widget_set_hexpand(b, TRUE);
	g_signal_connect(b, "clicked", cb, NULL);
	gtk_box_append(GTK_BOX(box), b);
	return b;
}

static void open_wifi_details(const char *path)
{
	g_autoptr(GDBusProxy) net = iwd_iface(path, IWD_NETWORK);
	g_autofree char *name = iwd_str(net, "Name");
	g_autofree char *known = iwd_str(net, "KnownNetwork");
	if (WD.page)
		return;	/* a second tap while the page slides in */
	WD.page = adw_preferences_page_new();
	WD.path = g_strdup(path);

	GtkWidget *g = group(WD.page, NULL);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	wifi_details_button(box, "Disconnect", G_CALLBACK(wifi_disconnect));
	if (known && strcmp(known, "/"))
		gtk_widget_add_css_class(wifi_details_button(box, "Forget", G_CALLBACK(wifi_forget)),
					 "destructive-action");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), box);

	g = group(WD.page, "Address");
	WD.status = info_row(g, "Status", "Connected");
	WD.ip = info_row(g, "IP address", W.ip);
	WD.router = info_row(g, "Router", NULL);
	WD.dns = info_row(g, "DNS", NULL);
	WD.mask = info_row(g, "Subnet mask", NULL);
	WD.ip6 = info_row(g, "IPv6 address", NULL);
	WD.mac = info_row(g, "This phone's Wi-Fi (MAC) address", NULL);
	g = group(WD.page, "Connection");
	WD.signal = info_row(g, "Signal", NULL);
	WD.speed = info_row(g, "Speed", NULL);
	WD.band = info_row(g, "Band", NULL);
	WD.security = info_row(g, "Security", NULL);
	GtkWidget *empty[] = { WD.router, WD.dns, WD.mask, WD.ip6, WD.mac, WD.signal, WD.speed, WD.band, WD.security };
	for (guint i = 0; i < G_N_ELEMENTS(empty); i++)
		gtk_widget_set_visible(empty[i], FALSE);
	gtk_widget_set_visible(WD.ip, W.ip != NULL);

	AdwNavigationPage *p = push_page(name ? name : "Wi-Fi", "wifi-details", WD.page);
	g_signal_connect(p, "destroy", G_CALLBACK(wifi_details_closed), WD.page);
	WD.timer = g_timeout_add_seconds(5, wifi_details_tick, NULL);
	net_read();
}

/* The connected network: its details, disconnect, forget. Others: connect. */
static void wifi_row_activated(AdwActionRow *row, gpointer data)
{
	(void)data;
	const char *path = g_object_get_data(G_OBJECT(row), "path");
	g_autoptr(GDBusProxy) net = iwd_iface(path, IWD_NETWORK);
	if (!net)
		return;
	if (!iwd_bool(net, "Connected")) {
		wifi_connect(path);
		return;
	}
	open_wifi_details(path);
}

static void wifi_list_clear(void)
{
	if (!W.rows)
		return;
	for (guint i = 0; i < W.rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(W.list), g_ptr_array_index(W.rows, i));
	g_ptr_array_set_size(W.rows, 0);
	W.conn_row = NULL;
}

static void wifi_add_row(const char *path, gint16 strength)
{
	g_autoptr(GDBusProxy) net = iwd_iface(path, IWD_NETWORK);
	if (!net)
		return;
	g_autofree char *name = iwd_str(net, "Name");
	g_autofree char *type = iwd_str(net, "Type");
	g_autofree char *known = iwd_str(net, "KnownNetwork");
	gboolean connected = iwd_bool(net, "Connected");
	gboolean saved = known && strcmp(known, "/");
	gboolean open = type && !strcmp(type, "open");

	GtkWidget *r = adw_action_row_new();
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(r), FALSE);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), name ? name : "");
	if (connected) {
		W.conn_row = r;
		W.conn_signal = wifi_signal(strength);
		wifi_conn_row_show();
		gtk_widget_add_css_class(r, "accent");
		adw_action_row_add_suffix(ADW_ACTION_ROW(r), gtk_image_new_from_icon_name("go-next-symbolic"));
	} else {
		g_autofree char *sub = g_strdup_printf("%s%s%s", saved ? "Saved · " : "", open ? "" : "Secured · ",
						       wifi_signal(strength));
		adw_action_row_set_subtitle(ADW_ACTION_ROW(r), sub);
	}
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), TRUE);
	g_object_set_data_full(G_OBJECT(r), "path", g_strdup(path), g_free);
	g_signal_connect(r, "activated", G_CALLBACK(wifi_row_activated), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(W.list), r);
	g_ptr_array_add(W.rows, r);
}

static void wifi_networks_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
	if (!W.list)
		return;	/* the page closed meanwhile */
	wifi_list_clear();
	if (!r) {
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(W.list), "Could not list networks");
		return;
	}
	g_autoptr(GVariant) arr = g_variant_get_child_value(r, 0);
	GVariantIter it;
	const char *path;
	gint16 strength;
	/* the connected network first, then iwd's order (by rank and signal) */
	for (int pass = 0; pass < 2; pass++) {
		g_variant_iter_init(&it, arr);
		while (g_variant_iter_next(&it, "(&on)", &path, &strength)) {
			g_autoptr(GDBusProxy) net = iwd_iface(path, IWD_NETWORK);
			if (iwd_bool(net, "Connected") == (pass == 0))
				wifi_add_row(path, strength);
		}
	}
	/* always one status line, so the rows below keep their place */
	g_autoptr(GDBusProxy) st = wifi_station();
	g_autofree char *cpath = iwd_str(st, "ConnectedNetwork");
	g_autoptr(GDBusProxy) cnet = iwd_iface(cpath, IWD_NETWORK);
	g_autofree char *cname = iwd_str(cnet, "Name");
	g_autofree char *state = iwd_str(st, "State");
	g_autofree char *status = cname && state && !strcmp(state, "connecting")
				? g_strdup_printf("Connecting to %s…", cname)
				: cname ? g_strdup_printf("Connected to %s", cname)
				: g_strdup(iwd_bool(st, "Scanning") ? "Searching…"
					   : W.rows->len ? "Not connected" : "No networks found");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(W.list), status);
	net_read();
}

static gboolean wifi_refresh_now(gpointer data)
{
	(void)data;
	W.refresh_id = 0;
	if (!W.list)
		return G_SOURCE_REMOVE;
	g_autoptr(GDBusProxy) st = wifi_station();
	if (!st) {
		wifi_list_clear();
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(W.list),
			!W.om ? "Searching…"	/* still connecting to iwd */
			: g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(W.om))
				? "Wi-Fi is off" : "The Wi-Fi service is not running");
		return G_SOURCE_REMOVE;
	}
	g_dbus_proxy_call(st, "GetOrderedNetworks", NULL, G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
			  wifi_networks_done, NULL);
	return G_SOURCE_REMOVE;
}

static void wifi_refresh(void)
{
	if (W.list && !W.refresh_id)
		W.refresh_id = g_timeout_add(200, wifi_refresh_now, NULL);
}

static void wifi_scan(void)
{
	g_autoptr(GDBusProxy) st = wifi_station();
	if (st)	/* "InProgress" while iwd scans on its own: fine */
		g_dbus_proxy_call(st, "Scan", NULL, G_DBUS_CALL_FLAGS_NONE, 10000, NULL, NULL, NULL);
}

/* ---- the agent: iwd asks it for passwords ---- */

static void wifi_ask_finish(const char *passphrase)
{
	GDBusMethodInvocation *inv = W.ask;
	W.ask = NULL;
	W.ask_dialog = NULL;
	W.ask_entry = NULL;
	if (!inv)
		return;
	if (passphrase)
		g_dbus_method_invocation_return_value(inv, g_variant_new("(s)", passphrase));
	else
		g_dbus_method_invocation_return_dbus_error(inv, IWD_AGENT_CANCELED, "Cancelled");
}

static void wifi_ask_check(GtkEditable *e, gpointer data)
{
	size_t n = strlen(gtk_editable_get_text(e));
	adw_alert_dialog_set_response_enabled(ADW_ALERT_DIALOG(data), "connect", n >= 8 && n <= 63);
}

static void wifi_ask_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)data;
	if (d != W.ask_dialog)
		return;	/* iwd cancelled it already */
	if (!strcmp(response, "connect"))
		wifi_ask_finish(gtk_editable_get_text(GTK_EDITABLE(W.ask_entry)));
	else
		wifi_ask_finish(NULL);
}

static void wifi_ask(GDBusMethodInvocation *inv, const char *network)
{
	g_autoptr(GDBusProxy) net = iwd_iface(network, IWD_NETWORK);
	g_autofree char *name = iwd_str(net, "Name");
	W.ask = inv;
	AdwAlertDialog *d = ADW_ALERT_DIALOG(adw_alert_dialog_new(name ? name : "Wi-Fi",
								  "Enter the network's password"));
	W.ask_dialog = d;
	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	W.ask_entry = adw_password_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(W.ask_entry), "Password");
	adw_entry_row_set_activates_default(ADW_ENTRY_ROW(W.ask_entry), TRUE);
	g_signal_connect(W.ask_entry, "changed", G_CALLBACK(wifi_ask_check), d);
	gtk_list_box_append(GTK_LIST_BOX(list), W.ask_entry);
	adw_alert_dialog_set_extra_child(d, list);
	adw_alert_dialog_add_responses(d, "cancel", "Cancel", "connect", "Connect", NULL);
	adw_alert_dialog_set_response_appearance(d, "connect", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_response_enabled(d, "connect", FALSE);
	adw_alert_dialog_set_default_response(d, "connect");
	adw_alert_dialog_set_close_response(d, "cancel");
	g_signal_connect(d, "response", G_CALLBACK(wifi_ask_response), NULL);
	adw_dialog_present(ADW_DIALOG(d), GTK_WIDGET(S.win));
	gtk_widget_grab_focus(W.ask_entry);
}

static void wifi_agent_call(GDBusConnection *c, const char *sender, const char *path, const char *iface,
			    const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
	(void)c, (void)path, (void)iface, (void)data;
	const char *owner = W.om ? g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(W.om))
				 : NULL;
	if (!owner || g_strcmp0(sender, owner)) {	/* only iwd may ask */
		g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.AccessDenied", "Not iwd");
		return;
	}
	if (!strcmp(method, "Release")) {
		g_dbus_method_invocation_return_value(inv, NULL);
	} else if (!strcmp(method, "Cancel")) {
		AdwAlertDialog *d = W.ask_dialog;
		wifi_ask_finish(NULL);
		if (d)
			adw_dialog_force_close(ADW_DIALOG(d));
		g_dbus_method_invocation_return_value(inv, NULL);
	} else if (!strcmp(method, "RequestPassphrase") && !W.ask) {
		const char *network;
		g_variant_get(params, "(&o)", &network);
		wifi_ask(inv, network);
	} else {
		/* enterprise (802.1X) logins are not offered yet; one dialog at a time */
		g_dbus_method_invocation_return_dbus_error(inv, IWD_AGENT_CANCELED, "Not supported");
	}
}

static const char wifi_agent_xml[] =
	"<node><interface name='net.connman.iwd.Agent'>"
	"<method name='Release'/>"
	"<method name='RequestPassphrase'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='RequestPrivateKeyPassphrase'><arg type='o' direction='in'/>"
	"<arg type='s' direction='out'/></method>"
	"<method name='RequestUserNameAndPassword'><arg type='o' direction='in'/>"
	"<arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
	"<method name='RequestUserPassword'><arg type='o' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='s' direction='out'/></method>"
	"<method name='Cancel'><arg type='s' direction='in'/></method>"
	"</interface></node>";

static void wifi_register_agent(void)
{
	if (!W.agent_obj) {
		static const GDBusInterfaceVTable vt = { .method_call = wifi_agent_call };
		g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(wifi_agent_xml, NULL);
		W.agent_obj = g_dbus_connection_register_object(S.sysbus, WIFI_AGENT_PATH, node->interfaces[0],
								&vt, NULL, NULL, NULL);
	}
	g_dbus_connection_call(S.sysbus, IWD_NAME, "/net/connman/iwd", "net.connman.iwd.AgentManager",
			       "RegisterAgent", g_variant_new("(o)", WIFI_AGENT_PATH), NULL,
			       G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL, NULL, NULL);
}

static void wifi_owner_changed(GObject *om, GParamSpec *pspec, gpointer data)
{
	(void)pspec, (void)data;
	if (g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(om)))
		wifi_register_agent();	/* iwd (re)started */
	else if (W.ask)
		wifi_ask_finish(NULL);
	wifi_refresh();
}

static void wifi_changed(void)
{
	wifi_refresh();
}

static void wifi_om_ready(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src, (void)data;
	g_autoptr(GError) err = NULL;
	W.om = g_dbus_object_manager_client_new_finish(res, &err);
	if (!W.om) {
		g_warning("settings: iwd: %s", err->message);
		return;
	}
	g_signal_connect(W.om, "notify::name-owner", G_CALLBACK(wifi_owner_changed), NULL);
	g_signal_connect_swapped(W.om, "object-added", G_CALLBACK(wifi_changed), NULL);
	g_signal_connect_swapped(W.om, "object-removed", G_CALLBACK(wifi_changed), NULL);
	g_signal_connect_swapped(W.om, "interface-added", G_CALLBACK(wifi_changed), NULL);
	g_signal_connect_swapped(W.om, "interface-removed", G_CALLBACK(wifi_changed), NULL);
	g_signal_connect_swapped(W.om, "interface-proxy-properties-changed", G_CALLBACK(wifi_changed), NULL);
	if (g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(W.om)))
		wifi_register_agent();
	wifi_refresh();
	wifi_scan();
}

static void wifi_start(void)
{
	g_dbus_object_manager_client_new(S.sysbus, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START, IWD_NAME,
					 "/", NULL, NULL, NULL, NULL, wifi_om_ready, NULL);
}

static void wifi_page_closed(GtkWidget *p, gpointer page)
{
	(void)p;
	if (W.page != page)
		return;
	if (W.refresh_id)
		g_source_remove(W.refresh_id);
	if (W.net_signal)
		g_dbus_connection_signal_unsubscribe(S.sysbus, W.net_signal);
	W.refresh_id = W.net_signal = 0;
	W.list = W.page = W.conn_row = NULL;
	if (W.rows)
		g_ptr_array_set_size(W.rows, 0);
}

static void open_wifi(void)
{
	if (W.page)
		wifi_page_closed(NULL, W.page);	/* one still sliding out */
	GtkWidget *page = adw_preferences_page_new();
	W.list = group(page, "Networks");
	if (!W.rows)
		W.rows = g_ptr_array_new();
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(W.list), "Searching…");
	GtkWidget *g = group(page, NULL);
	GtkWidget *scan = adw_button_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(scan), "Scan for networks");
	g_signal_connect(scan, "activated", G_CALLBACK(wifi_scan), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), scan);
	W.page = page;
	AdwNavigationPage *p = push_page("Wi-Fi", "wifi", page);
	/* not "hidden": the page lives on under the details page */
	g_signal_connect(p, "destroy", G_CALLBACK(wifi_page_closed), page);
	W.net_signal = g_dbus_connection_signal_subscribe(S.sysbus, NETD_NAME, "org.freedesktop.DBus.Properties",
							  "PropertiesChanged", NULL, NULL,
							  G_DBUS_SIGNAL_FLAGS_NONE, net_changed, NULL, NULL);
	wifi_refresh();
	wifi_scan();
}

/* The Wi-Fi row on the main page: its switch turns the radio on and off (a
 * quick setting), the rest of the row opens the networks page. */
static void wifi_row(GtkWidget *grp)
{
	GtkWidget *r = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), qs[QS_WIFI].title);
	GtkWidget *sw = gtk_switch_new();
	gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
	gtk_accessible_update_property(GTK_ACCESSIBLE(sw), GTK_ACCESSIBLE_PROPERTY_LABEL, "Wi-Fi", -1);
	adw_action_row_add_suffix(ADW_ACTION_ROW(r), sw);
	adw_action_row_add_suffix(ADW_ACTION_ROW(r), gtk_image_new_from_icon_name("go-next-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), TRUE);
	g_signal_connect(r, "activated", G_CALLBACK(open_wifi), NULL);
	qs[QS_WIFI].row = sw;
	g_signal_connect(sw, "notify::active", G_CALLBACK(on_switch), &qs[QS_WIFI]);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(grp), r);
}

/* ---- VPN (tantraos-settingsd: org.tantraos.Vpn1, WireGuard) ----
 *
 * The main page's VPN row shows the state and opens the VPN page: the saved
 * VPNs, each with a switch (one is on at a time), and "Add VPN", which takes a
 * WireGuard configuration pasted or opened from a file. Tapping a VPN shows its
 * details and offers Remove. settingsd keeps the files; private keys never
 * come back from it. */

#define VPN_IFACE "org.tantraos.Vpn1"

static struct {
	GtkWidget *main_row, *list, *page;
	GPtrArray *rows;	/* the list's profile rows */
	GVariant *props;	/* last GetAll, a{sv} */
	guint signal;
	gboolean updating;
	GtkWidget *add_name, *add_text;
} VP;

static void vpn_free_id(gpointer p, GClosure *c)
{
	(void)c;
	g_free(p);
}

static const char *vpn_s(const char *key)
{
	const char *v = NULL;
	if (VP.props)
		g_variant_lookup(VP.props, key, "&s", &v);
	return v ? v : "";
}

static char *vpn_name(const char *id)
{
	g_autoptr(GVariant) list = VP.props ? g_variant_lookup_value(VP.props, "Profiles", G_VARIANT_TYPE("a(ss)")) : NULL;
	GVariantIter it;
	const char *pid, *name;
	if (list) {
		g_variant_iter_init(&it, list);
		while (g_variant_iter_next(&it, "(&s&s)", &pid, &name))
			if (!strcmp(pid, id))
				return g_strdup(name);
	}
	return g_strdup("VPN");
}

/* "Connected to Work", "Off"... for the main row and the page */
static char *vpn_status(void)
{
	const char *state = vpn_s("State"), *active = vpn_s("Active");
	g_autofree char *name = vpn_name(active);
	if (!*active || !strcmp(state, "off"))
		return g_strdup("Off");
	if (!strcmp(state, "connected"))
		return g_strdup_printf("Connected to %s", name);
	if (!strcmp(state, "failed"))
		return *vpn_s("Error") ? g_strdup_printf("%s: %s", name, vpn_s("Error"))
				       : g_strdup_printf("%s: the server does not answer", name);
	return g_strdup_printf("Connecting to %s…", name);
}

static void vpn_call_done(GObject *src, GAsyncResult *res, gpointer data)
{
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r) {
		g_dbus_error_strip_remote_error(err);
		g_autofree char *msg = g_strdup_printf("%s: %s", (const char *)data, err->message);
		toast(msg);
	} else if (!strcmp(data, "Could not add the VPN")) {
		toast("VPN added");
	}
}

static void vpn_call(const char *method, GVariant *args, const char *fail)
{
	g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, VPN_IFACE, method, args, NULL,
			       G_DBUS_CALL_FLAGS_NONE, 10000, NULL, vpn_call_done, (gpointer)fail);
}

static void vpn_switch(GObject *sw, GParamSpec *pspec, gpointer data)
{
	(void)pspec;
	if (VP.updating)
		return;
	const char *id = data;
	if (gtk_switch_get_active(GTK_SWITCH(sw)))
		vpn_call("Connect", g_variant_new("(s)", id), "Could not turn on the VPN");
	else if (!strcmp(vpn_s("Active"), id))
		vpn_call("Disconnect", NULL, "Could not turn off the VPN");
}

static void vpn_details_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)d;
	if (!strcmp(response, "remove"))
		vpn_call("Remove", g_variant_new("(s)", (const char *)data), "Could not remove the VPN");
}

static void vpn_details_done(GObject *src, GAsyncResult *res, gpointer data)
{
	g_autofree char *id = data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	const char *name, *addr, *dns, *endpoint;
	gboolean all;
	if (!r) {
		toast("Could not read the VPN");
		return;
	}
	g_variant_get(r, "(&s&s&s&sb)", &name, &addr, &dns, &endpoint, &all);
	g_autofree char *body = g_strdup_printf("Server: %s\nAddress: %s\nDNS: %s\n%s", *endpoint ? endpoint : "none",
						addr, *dns ? dns : "the network's own",
						all ? "All traffic goes through the VPN" : "Only some networks go through the VPN");
	AdwDialog *d = adw_alert_dialog_new(name, body);
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "remove", "Remove", "close", "Close", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "remove", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "close");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "close");
	g_signal_connect_data(d, "response", G_CALLBACK(vpn_details_response), g_strdup(id), vpn_free_id, 0);
	adw_dialog_present(d, GTK_WIDGET(S.win));
}

static void vpn_row_activated(AdwActionRow *row, gpointer data)
{
	(void)data;
	const char *id = g_object_get_data(G_OBJECT(row), "id");
	g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, VPN_IFACE, "Details", g_variant_new("(s)", id),
			       G_VARIANT_TYPE("(ssssb)"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, vpn_details_done,
			       g_strdup(id));
}

static void vpn_show(void)
{
	g_autofree char *status = vpn_status();
	if (VP.main_row)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(VP.main_row), status);
	if (!VP.list)
		return;
	for (guint i = 0; i < VP.rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(VP.list), g_ptr_array_index(VP.rows, i));
	g_ptr_array_set_size(VP.rows, 0);
	g_autoptr(GVariant) list = VP.props ? g_variant_lookup_value(VP.props, "Profiles", G_VARIANT_TYPE("a(ss)")) : NULL;
	GVariantIter it;
	const char *id, *name;
	gsize n = list ? g_variant_n_children(list) : 0;
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(VP.list),
					      n ? status : "No VPNs yet. Add one from a WireGuard configuration.");
	if (!list)
		return;
	VP.updating = TRUE;
	g_variant_iter_init(&it, list);
	while (g_variant_iter_next(&it, "(&s&s)", &id, &name)) {
		GtkWidget *r = adw_action_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), name);
		gboolean on = !strcmp(id, vpn_s("Active"));
		adw_action_row_set_subtitle(ADW_ACTION_ROW(r), on ? status : "WireGuard");
		GtkWidget *sw = gtk_switch_new();
		gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
		gtk_switch_set_active(GTK_SWITCH(sw), on && strcmp(vpn_s("State"), "off"));
		gtk_accessible_update_property(GTK_ACCESSIBLE(sw), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
		g_object_set_data_full(G_OBJECT(r), "id", g_strdup(id), g_free);
		g_signal_connect_data(sw, "notify::active", G_CALLBACK(vpn_switch), g_strdup(id), vpn_free_id, 0);
		adw_action_row_add_suffix(ADW_ACTION_ROW(r), sw);
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), TRUE);
		g_signal_connect(r, "activated", G_CALLBACK(vpn_row_activated), NULL);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(VP.list), r);
		g_ptr_array_add(VP.rows, r);
	}
	VP.updating = FALSE;
}

static void vpn_getall_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r)
		return;
	g_clear_pointer(&VP.props, g_variant_unref);
	VP.props = g_variant_get_child_value(r, 0);
	vpn_show();
}

static void vpn_refresh(void)
{
	if (!S.sysbus)
		return;
	g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "GetAll",
			       g_variant_new("(s)", VPN_IFACE), G_VARIANT_TYPE("(a{sv})"),
			       G_DBUS_CALL_FLAGS_NONE, 3000, NULL, vpn_getall_done, NULL);
}

static void vpn_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
			const char *signal, GVariant *params, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)params, (void)data;
	vpn_refresh();
}

static void vpn_start(void)
{
	VP.signal = g_dbus_connection_signal_subscribe(S.sysbus, QS_NAME, "org.freedesktop.DBus.Properties",
						       "PropertiesChanged", QS_PATH, VPN_IFACE,
						       G_DBUS_SIGNAL_FLAGS_NONE, vpn_changed, NULL, NULL);
	vpn_refresh();
}

/* ---- Add VPN ---- */

static void vpn_add_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)d, (void)data;
	if (strcmp(response, "add"))
		return;
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(VP.add_text));
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(b, &s, &e);
	g_autofree char *text = gtk_text_buffer_get_text(b, &s, &e, FALSE);
	vpn_call("Import", g_variant_new("(ss)", gtk_editable_get_text(GTK_EDITABLE(VP.add_name)), text),
		 "Could not add the VPN");
	/* the text holds a private key: do not leave it in the buffer */
	gtk_text_buffer_set_text(b, "", 0);
}

static void vpn_file_loaded(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	char *contents = NULL;
	gsize len = 0;
	if (!g_file_load_contents_finish(G_FILE(src), res, &contents, &len, NULL, &err)) {
		toast("Could not read the file");
		return;
	}
	if (VP.add_text && g_utf8_validate(contents, len, NULL) && len < 16384) {
		gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(VP.add_text)), contents, len);
		if (!*gtk_editable_get_text(GTK_EDITABLE(VP.add_name))) {
			g_autofree char *base = g_file_get_basename(G_FILE(src));
			char *dot = strrchr(base, '.');
			if (dot)
				*dot = 0;
			gtk_editable_set_text(GTK_EDITABLE(VP.add_name), base);
		}
	} else {
		toast("That is not a WireGuard configuration");
	}
	memset(contents, 0, len);
	g_free(contents);
}

static void vpn_file_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GFile) f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, NULL);
	if (f)
		g_file_load_contents_async(f, NULL, vpn_file_loaded, NULL);
}

static void vpn_open_file(GtkButton *b, gpointer data)
{
	(void)b, (void)data;
	g_autoptr(GtkFileDialog) fd = gtk_file_dialog_new();
	gtk_file_dialog_set_title(fd, "WireGuard configuration");
	g_autoptr(GFile) dir = g_file_new_for_path("/data/user/Downloads");
	if (g_file_query_exists(dir, NULL))
		gtk_file_dialog_set_initial_folder(fd, dir);
	gtk_file_dialog_open(fd, S.win, NULL, vpn_file_chosen, NULL);
}

static void vpn_add_destroyed(GtkWidget *w, gpointer data)
{
	(void)w, (void)data;
	VP.add_name = VP.add_text = NULL;
}

static void vpn_add(void)
{
	AdwDialog *d = adw_alert_dialog_new("Add VPN", "Paste the WireGuard configuration from your VPN provider, "
					    "or open its .conf file.");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	GtkWidget *list = gtk_list_box_new();
	gtk_widget_add_css_class(list, "boxed-list");
	VP.add_name = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(VP.add_name), "Name");
	gtk_list_box_append(GTK_LIST_BOX(list), VP.add_name);
	gtk_box_append(GTK_BOX(box), list);
	VP.add_text = gtk_text_view_new();
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(VP.add_text), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(VP.add_text), GTK_WRAP_CHAR);
	gtk_text_view_set_input_hints(GTK_TEXT_VIEW(VP.add_text),
				      GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_PRIVATE | GTK_INPUT_HINT_NO_EMOJI);
	gtk_widget_add_css_class(VP.add_text, "card");
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(VP.add_text), 8);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(VP.add_text), 8);
	GtkWidget *sc = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), VP.add_text);
	gtk_widget_set_size_request(sc, -1, 180);
	gtk_box_append(GTK_BOX(box), sc);
	GtkWidget *open = gtk_button_new_with_label("Open file…");
	g_signal_connect(open, "clicked", G_CALLBACK(vpn_open_file), NULL);
	gtk_box_append(GTK_BOX(box), open);
	adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(d), box);
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "Cancel", "add", "Add", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "add", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
	g_signal_connect(d, "response", G_CALLBACK(vpn_add_response), NULL);
	g_signal_connect(d, "destroy", G_CALLBACK(vpn_add_destroyed), NULL);
	adw_dialog_present(d, GTK_WIDGET(S.win));
}

static void vpn_page_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	VP.list = VP.page = NULL;
	if (VP.rows)
		g_ptr_array_set_size(VP.rows, 0);
}

static void open_vpn(void)
{
	GtkWidget *page = adw_preferences_page_new();
	VP.list = group(page, "VPNs");
	if (!VP.rows)
		VP.rows = g_ptr_array_new();
	GtkWidget *g = group(page, NULL);
	GtkWidget *add = adw_button_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(add), "Add VPN");
	adw_button_row_set_start_icon_name(ADW_BUTTON_ROW(add), "list-add-symbolic");
	g_signal_connect(add, "activated", G_CALLBACK(vpn_add), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), add);
	VP.page = page;
	AdwNavigationPage *p = push_page("VPN", "vpn", page);
	g_signal_connect(p, "hidden", G_CALLBACK(vpn_page_hidden), NULL);
	vpn_show();
	vpn_refresh();
}

/* ---- Date and time (org.tantraos.Time1 of tantraos-settingsd) ----
 *
 * The clock is set from the internet by systemd-timesyncd; here is only the
 * time zone (looked up when the phone gets online, or picked from the list) and
 * the 12-hour or 24-hour clock.
 */

#define TIME_IFACE "org.tantraos.Time1"
#define ZONE_DIR "/usr/share/zoneinfo"

static struct {
	GtkWidget *main_row;                    /* "Date and time" on the main page */
	GtkWidget *now, *automatic, *zone_row, *h24; /* the page, while it is open */
	char zone[64];
	gboolean is_auto, clock24, updating;
} TM = { .zone = "Etc/UTC", .is_auto = TRUE, .clock24 = TRUE };

/* "Asia/Kolkata" -> "Kolkata (UTC+05:30)" */
static char *zone_label(const char *zone)
{
	g_autoptr(GTimeZone) tz = g_time_zone_new_identifier(zone);
	const char *slash = strrchr(zone, '/');
	g_autofree char *city = g_strdelimit(g_strdup(slash ? slash + 1 : zone), "_", ' ');
	if (!tz)
		return g_steal_pointer(&city);
	g_autoptr(GDateTime) now = g_date_time_new_now(tz);
	g_autofree char *off = g_date_time_format(now, "%:z");
	return !strcmp(city, "UTC") ? g_strdup("UTC") : g_strdup_printf("%s (UTC%s)", city, off);
}

static void time_show(void)
{
	g_autoptr(GTimeZone) tz = g_time_zone_new_identifier(TM.zone);
	g_autoptr(GDateTime) now = tz ? g_date_time_new_now(tz) : g_date_time_new_now_utc();
	g_autofree char *hm = g_date_time_format(now, TM.clock24 ? "%H:%M" : "%-I:%M %p");
	g_autofree char *day = g_date_time_format(now, "%A, %-d %B %Y");
	g_autofree char *clock = g_strdup_printf("%s, %s", hm, day);
	g_autofree char *label = zone_label(TM.zone);
	g_autofree char *sub = g_strdup_printf("%s, %s", hm, label);
	if (TM.main_row)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(TM.main_row), sub);
	if (!TM.now)
		return;
	adw_action_row_set_subtitle(ADW_ACTION_ROW(TM.now), clock);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(TM.zone_row), label);
	TM.updating = TRUE;
	adw_switch_row_set_active(ADW_SWITCH_ROW(TM.automatic), TM.is_auto);
	adw_switch_row_set_active(ADW_SWITCH_ROW(TM.h24), TM.clock24);
	TM.updating = FALSE;
}

static void time_getall_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	const char *z;
	if (!r)
		return;
	g_autoptr(GVariant) props = g_variant_get_child_value(r, 0);
	if (g_variant_lookup(props, "TimeZone", "&s", &z))
		g_strlcpy(TM.zone, z, sizeof(TM.zone));
	g_variant_lookup(props, "Automatic", "b", &TM.is_auto);
	g_variant_lookup(props, "Clock24", "b", &TM.clock24);
	time_show();
}

static void time_refresh(void)
{
	if (S.sysbus)
		g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "GetAll",
				       g_variant_new("(s)", TIME_IFACE), G_VARIANT_TYPE("(a{sv})"),
				       G_DBUS_CALL_FLAGS_NONE, 3000, NULL, time_getall_done, NULL);
}

static void time_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
			 const char *signal, GVariant *params, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)params, (void)data;
	time_refresh();
}

static void time_start(void)
{
	g_dbus_connection_signal_subscribe(S.sysbus, QS_NAME, "org.freedesktop.DBus.Properties", "PropertiesChanged",
					   QS_PATH, TIME_IFACE, G_DBUS_SIGNAL_FLAGS_NONE, time_changed, NULL, NULL);
	time_refresh();
}

static void time_call_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	if (!r)
		toast("Could not change the setting");
	time_refresh();
}

/* data: the property of TIME_IFACE */
static void time_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	(void)pspec;
	if (TM.updating || !S.sysbus)
		return;
	g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "Set",
			       g_variant_new("(ssv)", TIME_IFACE, (const char *)data,
					     g_variant_new_boolean(adw_switch_row_get_active(ADW_SWITCH_ROW(row)))),
			       NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, time_call_done, NULL);
}

static void zone_chosen(GtkListView *view, guint pos, gpointer data)
{
	(void)data;
	g_autoptr(GtkStringObject) o = g_list_model_get_item(G_LIST_MODEL(gtk_list_view_get_model(view)), pos);
	if (o && S.sysbus)
		g_dbus_connection_call(S.sysbus, QS_NAME, QS_PATH, TIME_IFACE, "SetTimeZone",
				       g_variant_new("(s)", gtk_string_object_get_string(o)), NULL,
				       G_DBUS_CALL_FLAGS_NONE, 3000, NULL, time_call_done, NULL);
	adw_navigation_view_pop(S.nav);
}

static void zone_row_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
	(void)f, (void)data;
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *title = gtk_label_new(NULL), *sub = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_label_set_xalign(GTK_LABEL(sub), 0);
	gtk_widget_add_css_class(sub, "dim-label");
	gtk_widget_add_css_class(sub, "caption");
	gtk_widget_set_margin_top(box, 8);
	gtk_widget_set_margin_bottom(box, 8);
	gtk_widget_set_margin_start(box, 12);
	gtk_box_append(GTK_BOX(box), title);
	gtk_box_append(GTK_BOX(box), sub);
	gtk_list_item_set_child(item, box);
}

static void zone_row_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
	(void)f, (void)data;
	const char *zone = gtk_string_object_get_string(GTK_STRING_OBJECT(gtk_list_item_get_item(item)));
	GtkWidget *title = gtk_widget_get_first_child(gtk_list_item_get_child(item));
	g_autofree char *label = zone_label(zone);
	gtk_label_set_text(GTK_LABEL(title), label);
	gtk_label_set_text(GTK_LABEL(gtk_widget_get_next_sibling(title)), zone);
}

/* zone.tab: country, coordinates, zone, comment */
static GtkStringList *zone_names(void)
{
	g_autofree char *text = NULL;
	g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
	if (g_file_get_contents(ZONE_DIR "/zone.tab", &text, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		for (char **l = lines; *l; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "\t", 4);
			if (**l != '#' && g_strv_length(f) >= 3)
				g_ptr_array_add(names, g_strdup(f[2]));
		}
	}
	g_ptr_array_add(names, g_strdup("Etc/UTC"));
	g_ptr_array_sort_values(names, (GCompareFunc)strcmp);
	g_ptr_array_add(names, NULL);
	return gtk_string_list_new((const char *const *)names->pdata);
}

static char *zone_search_text(GtkStringObject *o, gpointer data)
{
	(void)data;
	return g_strdelimit(g_strdup(gtk_string_object_get_string(o)), "_", ' ');
}

static void open_zones(void)
{
	GtkExpression *ex = gtk_cclosure_expression_new(G_TYPE_STRING, NULL, 0, NULL, G_CALLBACK(zone_search_text),
							NULL, NULL);
	GtkStringFilter *filter = gtk_string_filter_new(ex);
	GtkFilterListModel *model = gtk_filter_list_model_new(G_LIST_MODEL(zone_names()), GTK_FILTER(filter));
	GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
	g_signal_connect(factory, "setup", G_CALLBACK(zone_row_setup), NULL);
	g_signal_connect(factory, "bind", G_CALLBACK(zone_row_bind), NULL);
	GtkWidget *view = gtk_list_view_new(GTK_SELECTION_MODEL(gtk_no_selection_new(G_LIST_MODEL(model))), factory);
	gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(view), TRUE);
	g_signal_connect(view, "activate", G_CALLBACK(zone_chosen), NULL);
	GtkWidget *search = gtk_search_entry_new();
	gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "City or region");
	gtk_widget_set_margin_start(search, 12);
	gtk_widget_set_margin_end(search, 12);
	gtk_widget_set_margin_bottom(search, 6);
	g_object_bind_property(search, "text", filter, "search", G_BINDING_DEFAULT);
	GtkWidget *sc = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), view);
	gtk_widget_set_vexpand(sc, TRUE);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(box), search);
	gtk_box_append(GTK_BOX(box), sc);
	push_page("Time zone", "zones", box);
}

static void time_page_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)d;
	/* also hidden while the list of zones is on top of it */
	if (adw_navigation_view_get_previous_page(S.nav, adw_navigation_view_get_visible_page(S.nav)) != p)
		TM.now = TM.automatic = TM.zone_row = TM.h24 = NULL;
}

static void open_time(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, NULL);
	TM.now = info_row(g, "Now", NULL);
	TM.h24 = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(TM.h24), "24-hour clock");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(TM.h24), "18:30 instead of 6:30 PM");
	adw_switch_row_set_active(ADW_SWITCH_ROW(TM.h24), TM.clock24);
	g_signal_connect(TM.h24, "notify::active", G_CALLBACK(time_switch), "Clock24");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), TM.h24);
	g = group(page, "Time zone");
	TM.automatic = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(TM.automatic), "Set automatically");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(TM.automatic),
				    "From the internet connection, when the phone gets online without a VPN");
	adw_switch_row_set_active(ADW_SWITCH_ROW(TM.automatic), TM.is_auto);
	g_signal_connect(TM.automatic, "notify::active", G_CALLBACK(time_switch), "Automatic");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), TM.automatic);
	TM.zone_row = nav_row(g, NULL, "Time zone", G_CALLBACK(open_zones));
	AdwNavigationPage *p = push_page("Date and time", "time", page);
	g_signal_connect(p, "hidden", G_CALLBACK(time_page_hidden), NULL);
	time_show();
	time_refresh();
}

/* ---- keyboard ---- */

static void kbd_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	(void)row, (void)pspec, (void)data;
	g_autoptr(GString) s = g_string_new(NULL);
	if (S.updating || !S.sysbus)
		return;
	for (unsigned i = 0; i < G_N_ELEMENTS(kbds); i++)
		if (KB.row[i] && adw_switch_row_get_active(ADW_SWITCH_ROW(KB.row[i])))
			g_string_append_printf(s, "%s%s", s->len ? "," : "", kbds[i].id);
	g_strlcpy(KB.ids, s->str, sizeof(KB.ids));
	kbd_show();
	qs_set("Keyboards", g_variant_new_string(KB.ids));
}

static void kbd_page_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	memset(KB.row, 0, sizeof(KB.row));
}

static void open_keyboard(void)
{
	if (KB.row[0]) /* open already */
		return;
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, "Languages");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g),
		"English is always there. The globe key on the keyboard changes to the languages turned on here.");
	for (unsigned i = 0; i < G_N_ELEMENTS(kbds); i++) {
		GtkWidget *r = KB.row[i] = adw_switch_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), kbds[i].name);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(r), kbds[i].what);
		adw_switch_row_set_active(ADW_SWITCH_ROW(r), kbd_on(i));
		g_signal_connect(r, "notify::active", G_CALLBACK(kbd_switch), NULL);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), r);
	}
	AdwNavigationPage *p = push_page("Keyboard", "keyboard", page);
	g_signal_connect(p, "hidden", G_CALLBACK(kbd_page_hidden), NULL);
}

/* ---- device facts ---- */

static gboolean data_usage(guint64 *total, guint64 *used, guint64 *avail)
{
	struct statvfs v;
	/* In its sandbox (M3.4) the app sees only its own directory of /data: on
	 * the same file system, so it measures the same. */
	const char *home = g_get_home_dir();
	if (!home || strncmp(home, DATA_DIR "/", strlen(DATA_DIR) + 1) || statvfs(home, &v) < 0)
		if (statvfs(DATA_DIR, &v) < 0)
			return FALSE;
	*total = (guint64)v.f_blocks * v.f_frsize;
	*used = (guint64)(v.f_blocks - v.f_bfree) * v.f_frsize;
	*avail = (guint64)v.f_bavail * v.f_frsize;
	return TRUE;
}

/* /proc/meminfo value in bytes, or 0 */
static guint64 meminfo(const char *key)
{
	g_autofree char *text = NULL;
	if (!g_file_get_contents("/proc/meminfo", &text, NULL, NULL))
		return 0;
	size_t n = strlen(key);
	for (char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
		if (!strncmp(l, key, n) && l[n] == ':')
			return g_ascii_strtoull(l + n + 1, NULL, 10) * 1024;
	return 0;
}

static char *read_line(const char *path)
{
	char *s = NULL;
	if (!g_file_get_contents(path, &s, NULL, NULL))
		return NULL;
	return g_strstrip(s);
}

static char *os_release(const char *key)
{
	g_autofree char *text = NULL;
	if (!g_file_get_contents("/etc/os-release", &text, NULL, NULL))
		return NULL;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	size_t n = strlen(key);
	for (char **l = lines; *l; l++)
		if (!strncmp(*l, key, n) && (*l)[n] == '=') {
			char *v = *l + n + 1;
			char *u = g_shell_unquote(v, NULL);
			return u ? u : g_strdup(v);
		}
	return NULL;
}

/* Boot slot (A/B): recorded by an initramfs that picked it, else from the
 * kernel command line ("slot=a", from U-Boot). */
static char *boot_slot(void)
{
	g_autofree char *picked = read_line("/run/tantraos-boot/slot");
	if (picked && (g_str_equal(picked, "a") || g_str_equal(picked, "b")))
		return g_ascii_strup(picked, -1);
	g_autofree char *cmd = read_line("/proc/cmdline");
	if (!cmd)
		return NULL;
	g_auto(GStrv) args = g_strsplit(cmd, " ", -1);
	for (char **a = args; *a; a++)
		if (g_str_has_prefix(*a, "slot="))
			return g_ascii_strup(*a + 5, -1);
	return NULL;
}

static void update_device_rows(void)
{
	guint64 total, used, avail;
	if (data_usage(&total, &used, &avail)) {
		g_autofree char *u = g_format_size(used), *t = g_format_size(total);
		g_autofree char *s = g_strdup_printf("%s of %s used", u, t);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(S.storage_row), s);
	} else {
		adw_action_row_set_subtitle(ADW_ACTION_ROW(S.storage_row), "Data partition not mounted");
	}
	g_autofree char *a = g_format_size(meminfo("MemAvailable"));
	g_autofree char *t = g_format_size(meminfo("MemTotal"));
	g_autofree char *m = g_strdup_printf("%s available of %s", a, t);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(S.memory_row), m);
}

/* ---- storage page ---- */

static void open_storage(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, "Phone storage");
	guint64 total, used, avail;
	if (data_usage(&total, &used, &avail)) {
		GtkWidget *bar = gtk_level_bar_new_for_interval(0, 1);
		gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), total ? (double)used / total : 0);
		gtk_widget_set_margin_top(bar, 6);
		gtk_widget_set_margin_bottom(bar, 12);
		g_autofree char *u = g_format_size(used), *f = g_format_size(avail), *t = g_format_size(total);
		info_row(g, "Used", u);
		info_row(g, "Free", f);
		info_row(g, "Total", t);
		g_autofree char *pct = g_strdup_printf("%d%% used", total ? (int)(100.0 * used / total + 0.5) : 0);
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), pct);
		GtkWidget *bg = group(page, NULL);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(bg), bar);
	} else {
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), "The data partition is not mounted");
	}
	g = group(page, "System");
	struct statvfs v;
	if (statvfs("/usr", &v) == 0) { /* the system image (also inside the sandbox) */
		g_autofree char *s = g_format_size((guint64)v.f_blocks * v.f_frsize);
		info_row(g, "System image", s);
	}
	info_row(g, "System image is read-only", "Updates replace it as a whole (A/B slots)");
	push_page("Storage", "storage", page);
}

/* ---- memory page (live while shown) ---- */

static struct {
	GtkWidget *total, *avail, *used, *cached, *zram;
	guint timer;
} M;

static gboolean memory_update(gpointer data)
{
	(void)data;
	guint64 total = meminfo("MemTotal"), avail = meminfo("MemAvailable");
	g_autofree char *t = g_format_size(total), *a = g_format_size(avail),
			*u = g_format_size(total - avail), *c = g_format_size(meminfo("Cached"));
	adw_action_row_set_subtitle(ADW_ACTION_ROW(M.total), t);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(M.avail), a);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(M.used), u);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(M.cached), c);

	/* zram: mm_stat = orig_data_size compr_data_size mem_used_total ... */
	g_autofree char *mm = read_line("/sys/block/zram0/mm_stat");
	g_autofree char *z = NULL;
	if (mm) {
		guint64 orig = 0, compr = 0;
		if (sscanf(mm, "%" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT, &orig, &compr) == 2 && orig) {
			g_autofree char *o = g_format_size(orig), *cm = g_format_size(compr);
			z = g_strdup_printf("%s compressed into %s", o, cm);
		} else {
			z = g_strdup("Not in use");
		}
	} else {
		z = g_strdup("Off");
	}
	adw_action_row_set_subtitle(ADW_ACTION_ROW(M.zram), z);
	return G_SOURCE_CONTINUE;
}

static void memory_showing(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	memory_update(NULL);
	if (!M.timer)
		M.timer = g_timeout_add_seconds(2, memory_update, NULL);
}

static void memory_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	g_clear_handle_id(&M.timer, g_source_remove);
}

static void open_memory(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, "Memory");
	M.total = info_row(g, "Total", NULL);
	M.avail = info_row(g, "Available for apps", NULL);
	M.used = info_row(g, "In use", NULL);
	M.cached = info_row(g, "File cache (freed when needed)", NULL);
	g = group(page, "Compressed memory");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g),
					      "Memory that apps are not using right now is compressed (zram) instead of "
					      "being written to storage");
	M.zram = info_row(g, "zram", NULL);
	AdwNavigationPage *p = push_page("Memory", "memory", page);
	g_signal_connect(p, "showing", G_CALLBACK(memory_showing), NULL);
	g_signal_connect(p, "hidden", G_CALLBACK(memory_hidden), NULL);
	memory_showing(p, NULL);
}

/* ---- about page ---- */

static void open_about(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, "Phone");
	g_autofree char *model = read_line("/proc/device-tree/model");
	g_autofree char *host = read_line("/proc/sys/kernel/hostname");
	info_row(g, "Device name", host);
	info_row(g, "Model", model ? model : "Unknown");
	g_autofree char *mem = g_format_size(meminfo("MemTotal"));
	info_row(g, "Memory", mem);
	g_autofree char *cpus = g_strdup_printf("%u cores", g_get_num_processors());
	info_row(g, "Processor", cpus);

	g = group(page, "Software");
	g_autofree char *name = os_release("PRETTY_NAME");
	g_autofree char *build = os_release("BUILD_ID");
	info_row(g, "Operating system", name ? name : "TantraOS");
	if (build)
		info_row(g, "Build", build);
	struct utsname u;
	if (uname(&u) == 0) {
		g_autofree char *k = g_strdup_printf("%s (%s)", u.release, u.machine);
		info_row(g, "Kernel", k);
	}
	g_autofree char *slot = boot_slot();
	if (slot)
		info_row(g, "System slot", slot);
	g_autofree char *tk = g_strdup_printf("GTK %u.%u.%u, libadwaita %u.%u.%u", gtk_get_major_version(),
					      gtk_get_minor_version(), gtk_get_micro_version(), adw_get_major_version(),
					      adw_get_minor_version(), adw_get_micro_version());
	info_row(g, "App toolkit", tk);
	push_page("About phone", "about", page);
}

/* ---- screen lock PIN (tantraos-pin) ---- */

static struct {
	GtkWidget *status, *set_btn, *clear_btn;
} P;

static void pin_ui(void)
{
	const char *s = S.pin_set ? "PIN" : "None (swipe up to unlock)";
	if (S.pin_row)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(S.pin_row), S.pin_set ? "On" : "Off");
	if (!P.status)
		return;
	g_autofree char *w = S.pin_wait > 0 ? g_strdup_printf("%s, locked for %ld s after wrong guesses", s, S.pin_wait)
					    : g_strdup(s);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(P.status), w);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(P.set_btn), S.pin_set ? "Change PIN" : "Set PIN");
	gtk_widget_set_visible(P.clear_btn, S.pin_set);
}

static void pin_status_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autofree char *out = NULL;
	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, NULL) || !out)
		return;
	S.pin_set = g_str_has_prefix(out, "set");
	const char *w = strstr(out, "wait ");
	S.pin_wait = w ? atol(w + 5) : 0;
	pin_ui();
}

static void pin_refresh(void)
{
	g_autoptr(GSubprocess) p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
						    NULL, PIN_TOOL, "status", NULL);
	if (p)
		g_subprocess_communicate_utf8_async(p, NULL, NULL, pin_status_done, NULL);
}

static gboolean pin_valid(const char *s)
{
	size_t n = strlen(s);
	if (n < 4 || n > 16)
		return FALSE;
	for (size_t i = 0; i < n; i++)
		if (!g_ascii_isdigit(s[i]))
			return FALSE;
	return TRUE;
}

typedef struct {
	gboolean clear;
	GtkWidget *cur, *new1, *new2;
} PinDialog;

static void pin_dialog_check(GtkEditable *e, gpointer data)
{
	(void)e;
	AdwAlertDialog *d = data;
	PinDialog *pd = g_object_get_data(G_OBJECT(d), "pd");
	gboolean ok = TRUE;
	if (pd->cur)
		ok = ok && pin_valid(gtk_editable_get_text(GTK_EDITABLE(pd->cur)));
	if (pd->new1) {
		const char *a = gtk_editable_get_text(GTK_EDITABLE(pd->new1));
		const char *b = gtk_editable_get_text(GTK_EDITABLE(pd->new2));
		ok = ok && pin_valid(a) && !strcmp(a, b);
	}
	adw_alert_dialog_set_response_enabled(d, "ok", ok);
}

static void wipe_free(gpointer p)
{
	explicit_bzero(p, strlen(p));
	g_free(p);
}

static void pin_run_done(GObject *src, GAsyncResult *res, gpointer data)
{
	gboolean clear = GPOINTER_TO_INT(data);
	g_autoptr(GBytes) outb = NULL;
	GSubprocess *p = G_SUBPROCESS(src);
	if (!g_subprocess_communicate_finish(p, res, &outb, NULL, NULL)) {
		toast("Could not run the PIN tool");
		return;
	}
	int rc = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : 3;
	gsize n = 0;
	const char *o = outb ? g_bytes_get_data(outb, &n) : NULL;
	g_autofree char *out = o ? g_strndup(o, n) : NULL;
	const char *w = out ? strstr(out, "wait ") : NULL;
	g_autofree char *msg = NULL;
	if (rc == 0)
		msg = g_strdup(clear ? "PIN removed" : "PIN saved");
	else if (rc == 1)
		msg = g_strdup("Wrong PIN");
	else if (rc == 2)
		msg = g_strdup_printf("Too many wrong guesses. Try again in %ld s", w ? atol(w + 5) : 0L);
	else
		msg = g_strdup("Could not change the PIN");
	toast(msg);
	pin_refresh();
}

static void pin_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)data;
	PinDialog *pd = g_object_get_data(G_OBJECT(d), "pd");
	if (strcmp(response, "ok"))
		return;
	/* tantraos-pin reads PINs from stdin, one per line: current (if set), new */
	GString *in = g_string_new(NULL);
	if (pd->cur)
		g_string_append_printf(in, "%s\n", gtk_editable_get_text(GTK_EDITABLE(pd->cur)));
	if (pd->new1)
		g_string_append_printf(in, "%s\n", gtk_editable_get_text(GTK_EDITABLE(pd->new1)));
	gsize len = in->len;
	char *buf = g_string_free(in, FALSE);
	g_autoptr(GBytes) bytes = g_bytes_new_with_free_func(buf, len, wipe_free, buf);
	g_autoptr(GError) err = NULL;
	g_autoptr(GSubprocess) p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
							    G_SUBPROCESS_FLAGS_STDERR_SILENCE,
						    &err, PIN_TOOL, pd->clear ? "clear" : "set", NULL);
	if (!p) {
		toast("Could not run the PIN tool");
		return;
	}
	toast(pd->clear ? "Removing PIN…" : "Saving PIN…");
	g_subprocess_communicate_async(p, bytes, NULL, pin_run_done, GINT_TO_POINTER(pd->clear));
}

static GtkWidget *pin_entry(GtkWidget *list, const char *title, AdwAlertDialog *d)
{
	GtkWidget *e = adw_password_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), title);
	g_object_set(e, "input-purpose", GTK_INPUT_PURPOSE_PIN, NULL);
	g_signal_connect(e, "changed", G_CALLBACK(pin_dialog_check), d);
	gtk_list_box_append(GTK_LIST_BOX(list), e);
	return e;
}

static void pin_dialog(gboolean clear)
{
	const char *heading = clear ? "Remove PIN?" : S.pin_set ? "Change PIN" : "Set a PIN";
	const char *body = clear ? "Anyone can then unlock the phone with a swipe."
				 : "4 to 16 digits. It is needed to unlock the phone.";
	AdwAlertDialog *d = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, body));
	PinDialog *pd = g_new0(PinDialog, 1);
	pd->clear = clear;
	g_object_set_data_full(G_OBJECT(d), "pd", pd, g_free);

	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	if (S.pin_set)
		pd->cur = pin_entry(list, "Current PIN", d);
	if (!clear) {
		pd->new1 = pin_entry(list, "New PIN", d);
		pd->new2 = pin_entry(list, "New PIN again", d);
	}
	adw_alert_dialog_set_extra_child(d, list);
	adw_alert_dialog_add_responses(d, "cancel", "Cancel", "ok", clear ? "Remove" : "Save", NULL);
	adw_alert_dialog_set_response_appearance(d, "ok", clear ? ADW_RESPONSE_DESTRUCTIVE : ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_response_enabled(d, "ok", FALSE);
	adw_alert_dialog_set_default_response(d, "ok");
	adw_alert_dialog_set_close_response(d, "cancel");
	g_signal_connect(d, "response", G_CALLBACK(pin_response), NULL);
	adw_dialog_present(ADW_DIALOG(d), GTK_WIDGET(S.win));
}

static void on_pin_set(void) { pin_dialog(FALSE); }
static void on_pin_clear(void) { pin_dialog(TRUE); }

static void pin_page_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	memset(&P, 0, sizeof(P));
}

static void open_pin(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, NULL);
	P.status = info_row(g, "Screen lock", "");
	g = group(page, NULL);
	P.set_btn = adw_button_row_new();
	adw_button_row_set_start_icon_name(ADW_BUTTON_ROW(P.set_btn), "dialog-password-symbolic");
	g_signal_connect(P.set_btn, "activated", G_CALLBACK(on_pin_set), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), P.set_btn);
	P.clear_btn = adw_button_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(P.clear_btn), "Remove PIN");
	gtk_widget_add_css_class(P.clear_btn, "destructive-action");
	g_signal_connect(P.clear_btn, "activated", G_CALLBACK(on_pin_clear), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), P.clear_btn);
	AdwNavigationPage *p = push_page("Screen lock", "pin", page);
	g_signal_connect(p, "hidden", G_CALLBACK(pin_page_hidden), NULL);
	pin_ui();
	pin_refresh();
}

/* ---- developer mode (tantraos-devd: org.tantraos.Developer1, M10) ----
 *
 * One switch puts Debian on the phone (or deletes it). While it is on: SSH,
 * staying awake, and which ports the network can reach. Servers that run in
 * Debian are listed by name, so opening one is a switch, not a port number. */

#define DEV_NAME "org.tantraos.Developer"
#define DEV_PATH "/org/tantraos/Developer"
#define DEV_IFACE "org.tantraos.Developer1"
#define DEV_SSH_PORT 22

static struct {
	GVariant *props;	/* a{sv}, NULL when the service does not answer */
	GVariant *servers;	/* a(qs) */
	guint signal, timer;
	GtkWidget *main_row;
	/* the page, while it is open */
	GtkWidget *page, *sw, *spinner, *server_grp, *ssh, *keep, *net_grp;
	GPtrArray *rows;	/* the rows in net_grp */
	char *shown;		/* what they show, to rebuild them only on a change */
	gboolean updating;
} DV;

static void dev_show(void);
static void dev_refresh(void);

static const char *dev_state(void)
{
	const char *s = "";
	if (DV.props)
		g_variant_lookup(DV.props, "State", "&s", &s);
	return s;
}

static gboolean dev_bool(const char *key)
{
	gboolean b = FALSE;
	if (DV.props)
		g_variant_lookup(DV.props, key, "b", &b);
	return b;
}

static void dev_call_done(GObject *src, GAsyncResult *res, gpointer data)
{
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r) {
		g_dbus_error_strip_remote_error(err);
		toast(err->message);
	} else if (data) {
		toast(data);
	}
	dev_refresh();	/* puts a refused switch back */
}

static void dev_call(const char *method, GVariant *args, const char *done)
{
	g_dbus_connection_call(S.sysbus, DEV_NAME, DEV_PATH, DEV_IFACE, method, args, NULL,
			       G_DBUS_CALL_FLAGS_NONE, 60000, NULL, dev_call_done, (gpointer)done);
}

static void dev_on_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	GtkWidget *pin = data;
	(void)d;
	if (!strcmp(response, "on"))
		dev_call("Enable", g_variant_new("(s)", pin ? gtk_editable_get_text(GTK_EDITABLE(pin)) : ""), NULL);
	else
		dev_show();
}

static void dev_off_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	(void)d, (void)data;
	if (!strcmp(response, "off"))
		dev_call("Disable", NULL, NULL);
	else
		dev_show();
}

static void dev_pin_check(GtkEditable *e, gpointer dialog)
{
	adw_alert_dialog_set_response_enabled(dialog, "on", pin_valid(gtk_editable_get_text(e)));
}

static void dev_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	(void)pspec, (void)data;
	if (DV.updating)
		return;
	AdwAlertDialog *d;
	if (adw_switch_row_get_active(ADW_SWITCH_ROW(row))) {
		GtkWidget *pin = NULL;
		d = ADW_ALERT_DIALOG(adw_alert_dialog_new("Turn on developer mode?",
			"Terminal will open in Debian, where you can install programs and servers with apt. "
			"It uses about 200 MB of storage, and more for what you install.\n\n"
			"Programs you install there can read the files in your phone's documents."));
		adw_alert_dialog_add_responses(d, "cancel", "Cancel", "on", "Turn on", NULL);
		adw_alert_dialog_set_response_appearance(d, "on", ADW_RESPONSE_SUGGESTED);
		if (S.pin_set) {
			GtkWidget *list = gtk_list_box_new();
			gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
			gtk_widget_add_css_class(list, "boxed-list");
			pin = adw_password_entry_row_new();
			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pin), "Screen lock PIN");
			g_object_set(pin, "input-purpose", GTK_INPUT_PURPOSE_PIN, NULL);
			g_signal_connect(pin, "changed", G_CALLBACK(dev_pin_check), d);
			gtk_list_box_append(GTK_LIST_BOX(list), pin);
			adw_alert_dialog_set_extra_child(d, list);
			adw_alert_dialog_set_response_enabled(d, "on", FALSE);
		}
		g_signal_connect(d, "response", G_CALLBACK(dev_on_response), pin);
	} else {
		d = ADW_ALERT_DIALOG(adw_alert_dialog_new("Turn off developer mode?",
			"This deletes Debian, everything installed in it and the files in its home folder. "
			"It cannot be undone. Your phone's documents stay."));
		adw_alert_dialog_add_responses(d, "cancel", "Cancel", "off", "Delete", NULL);
		adw_alert_dialog_set_response_appearance(d, "off", ADW_RESPONSE_DESTRUCTIVE);
		g_signal_connect(d, "response", G_CALLBACK(dev_off_response), NULL);
	}
	adw_alert_dialog_set_close_response(d, "cancel");
	adw_dialog_present(ADW_DIALOG(d), GTK_WIDGET(S.win));
}

static void dev_bool_switch(GObject *row, GParamSpec *pspec, gpointer method)
{
	(void)pspec;
	if (!DV.updating)
		dev_call(method, g_variant_new("(b)", adw_switch_row_get_active(ADW_SWITCH_ROW(row))), NULL);
}

static void dev_port_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	(void)pspec, (void)data;
	if (!DV.updating)
		dev_call(adw_switch_row_get_active(ADW_SWITCH_ROW(row)) ? "OpenPort" : "ClosePort",
			 g_variant_new("(s)", (const char *)g_object_get_data(row, "port")), NULL);
}

/* A dialog with one line to fill in; METHOD gets it (with SUFFIX added). */
static void dev_ask_response(AdwAlertDialog *d, const char *response, gpointer entry)
{
	if (strcmp(response, "ok"))
		return;
	const char *text = gtk_editable_get_text(GTK_EDITABLE(entry));
	const char *suffix = g_object_get_data(G_OBJECT(d), "suffix");
	g_autofree char *arg = g_strconcat(text, strchr(text, '/') ? "" : suffix, NULL);
	dev_call(g_object_get_data(G_OBJECT(d), "method"), g_variant_new("(s)", *suffix ? arg : text),
		 g_object_get_data(G_OBJECT(d), "done"));
}

static void dev_ask(const char *heading, const char *body, const char *label, const char *method,
		    const char *suffix, const char *done)
{
	AdwAlertDialog *d = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, body));
	GtkWidget *list = gtk_list_box_new(), *e = adw_entry_row_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), label);
	gtk_list_box_append(GTK_LIST_BOX(list), e);
	adw_alert_dialog_set_extra_child(d, list);
	g_object_set_data(G_OBJECT(d), "method", (gpointer)method);
	g_object_set_data(G_OBJECT(d), "suffix", (gpointer)suffix);
	g_object_set_data(G_OBJECT(d), "done", (gpointer)done);
	adw_alert_dialog_add_responses(d, "cancel", "Cancel", "ok", "Add", NULL);
	adw_alert_dialog_set_response_appearance(d, "ok", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_close_response(d, "cancel");
	g_signal_connect(d, "response", G_CALLBACK(dev_ask_response), e);
	adw_dialog_present(ADW_DIALOG(d), GTK_WIDGET(S.win));
}

static void dev_add_key(void)
{
	dev_ask("Add an SSH key", "Paste the public key of the computer that will log in: one line, "
		"for example from its .ssh/id_ed25519.pub file.", "Public key", "AddSshKey", "", "Key added");
}

static void dev_add_port(void)
{
	dev_ask("Open a port", "A port number, or a range such as 40000-40010. For UDP, add /udp.",
		"Port", "OpenPort", "/tcp", NULL);
}

static void dev_port_row(const char *port, const char *title, gboolean open)
{
	GtkWidget *r = adw_switch_row_new();
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(r), FALSE);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	g_autofree char *sub = g_strdup_printf("Port %s", port);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(r), sub);
	adw_switch_row_set_active(ADW_SWITCH_ROW(r), open);
	g_object_set_data_full(G_OBJECT(r), "port", g_strdup(port), g_free);
	g_signal_connect(r, "notify::active", G_CALLBACK(dev_port_switch), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(DV.net_grp), r);
	g_ptr_array_add(DV.rows, r);
}

/* Servers that run now, then ports that are open without one. */
static void dev_show_ports(void)
{
	g_autoptr(GVariant) ports = DV.props ? g_variant_lookup_value(DV.props, "Ports", G_VARIANT_TYPE("as")) : NULL;
	g_autofree char *a = ports ? g_variant_print(ports, FALSE) : g_strdup("");
	g_autofree char *b = DV.servers ? g_variant_print(DV.servers, FALSE) : g_strdup("");
	char *now = g_strconcat(a, b, NULL);
	if (!g_strcmp0(now, DV.shown)) {
		g_free(now);
		return;
	}
	g_free(DV.shown);
	DV.shown = now;
	for (guint i = 0; i < DV.rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(DV.net_grp), DV.rows->pdata[i]);
	g_ptr_array_set_size(DV.rows, 0);

	g_autofree const char **open = ports ? g_variant_get_strv(ports, NULL) : g_new0(const char *, 1);
	g_autoptr(GPtrArray) listed = g_ptr_array_new_with_free_func(g_free);
	GVariantIter it;
	guint16 port;
	const char *prog;
	if (DV.servers) {
		g_variant_iter_init(&it, DV.servers);
		while (g_variant_iter_next(&it, "(q&s)", &port, &prog)) {
			if (port == DEV_SSH_PORT)	/* has its own switch */
				continue;
			char *t = g_strdup_printf("%u/tcp", port);
			g_ptr_array_add(listed, t);
			dev_port_row(t, prog, g_strv_contains(open, t));
		}
	}
	for (int i = 0; open[i]; i++)
		if (!g_ptr_array_find_with_equal_func(listed, open[i], g_str_equal, NULL))
			dev_port_row(open[i], "Open port", TRUE);
}

static void dev_show(void)
{
	const char *st = dev_state();
	gboolean on = !strcmp(st, "on"), busy = *st && !on && strcmp(st, "off");
	const char *err = "";
	if (DV.props)
		g_variant_lookup(DV.props, "Error", "&s", &err);
	const char *text = !*st ? "Not available" : !strcmp(st, "installing") ? "Setting up Debian…"
			 : !strcmp(st, "starting") ? "Starting Debian…" : !strcmp(st, "removing") ? "Deleting Debian…"
			 : *err ? err : on ? "On. Terminal opens in Debian" : "Install programs and servers with apt";
	if (DV.main_row)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(DV.main_row), on && !*err ? "On" : busy || *err ? text : "Off");
	if (!DV.page)
		return;
	DV.updating = TRUE;
	adw_action_row_set_subtitle(ADW_ACTION_ROW(DV.sw), text);
	adw_switch_row_set_active(ADW_SWITCH_ROW(DV.sw),
				  on || !strcmp(st, "installing") || !strcmp(st, "starting"));
	gtk_widget_set_sensitive(DV.sw, *st && !busy);
	gtk_widget_set_visible(DV.spinner, busy);
	gtk_widget_set_visible(DV.server_grp, on);
	gtk_widget_set_visible(DV.net_grp, on);
	adw_switch_row_set_active(ADW_SWITCH_ROW(DV.ssh), dev_bool("Ssh"));
	adw_switch_row_set_active(ADW_SWITCH_ROW(DV.keep), dev_bool("KeepRunning"));
	/* this app has no network of its own: the service knows the address */
	const char *ip = "";
	if (DV.props)
		g_variant_lookup(DV.props, "Address", "&s", &ip);
	g_autofree char *sub = dev_bool("Ssh") && *ip ? g_strdup_printf("ssh user@%s", ip)
						     : g_strdup("Log in from a computer. Set a password first: "
								  "sudo passwd user in Terminal");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(DV.ssh), sub);
	g_autofree char *net = g_strdup_printf("Servers in Debian that other devices can reach%s%s",
					       *ip ? " at " : ". The phone is not on a network", ip);
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(DV.net_grp), net);
	dev_show_ports();
	DV.updating = FALSE;
}

static void dev_servers_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	g_clear_pointer(&DV.servers, g_variant_unref);
	if (r)
		DV.servers = g_variant_get_child_value(r, 0);
	dev_show();
}

static void dev_getall_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	g_clear_pointer(&DV.props, g_variant_unref);
	if (r)
		DV.props = g_variant_get_child_value(r, 0);
	dev_show();
	if (DV.page && !strcmp(dev_state(), "on"))
		g_dbus_connection_call(S.sysbus, DEV_NAME, DEV_PATH, DEV_IFACE, "Servers", NULL,
				       G_VARIANT_TYPE("(a(qs))"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
				       dev_servers_done, NULL);
}

static void dev_refresh(void)
{
	g_dbus_connection_call(S.sysbus, DEV_NAME, DEV_PATH, "org.freedesktop.DBus.Properties", "GetAll",
			       g_variant_new("(s)", DEV_IFACE), G_VARIANT_TYPE("(a{sv})"),
			       G_DBUS_CALL_FLAGS_NONE, 10000, NULL, dev_getall_done, NULL);
}

static gboolean dev_tick(gpointer data)
{
	(void)data;
	dev_refresh();	/* servers come and go without a signal */
	return G_SOURCE_CONTINUE;
}

static void dev_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
			const char *signal, GVariant *params, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)params, (void)data;
	dev_refresh();
}

static void dev_start(void)
{
	DV.signal = g_dbus_connection_signal_subscribe(S.sysbus, DEV_NAME, "org.freedesktop.DBus.Properties",
						       "PropertiesChanged", DEV_PATH, DEV_IFACE,
						       G_DBUS_SIGNAL_FLAGS_NONE, dev_changed, NULL, NULL);
	dev_refresh();
}

static void dev_page_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	g_clear_handle_id(&DV.timer, g_source_remove);
	g_clear_pointer(&DV.shown, g_free);
	DV.page = NULL;
	g_ptr_array_set_size(DV.rows, 0);
}

static GtkWidget *dev_switch_row(GtkWidget *g, const char *title, GCallback cb, const char *method)
{
	GtkWidget *r = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	g_signal_connect(r, "notify::active", cb, (gpointer)method);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), r);
	return r;
}

static void open_developer(void)
{
	GtkWidget *page = adw_preferences_page_new();
	if (!DV.rows)
		DV.rows = g_ptr_array_new();
	GtkWidget *g = group(page, NULL);
	DV.sw = dev_switch_row(g, "Developer mode", G_CALLBACK(dev_switch), NULL);
	DV.spinner = adw_spinner_new();
	adw_action_row_add_suffix(ADW_ACTION_ROW(DV.sw), DV.spinner);

	DV.server_grp = group(page, "Use as a server");
	DV.ssh = dev_switch_row(DV.server_grp, "SSH", G_CALLBACK(dev_bool_switch), "SetSsh");
	nav_row(DV.server_grp, NULL, "Add an SSH key", G_CALLBACK(dev_add_key));
	DV.keep = dev_switch_row(DV.server_grp, "Keep running", G_CALLBACK(dev_bool_switch), "SetKeepRunning");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(DV.keep), "Stay reachable with the screen off. Uses more battery");

	DV.net_grp = group(page, "Open to the network");
	GtkWidget *add = gtk_button_new_from_icon_name("list-add-symbolic");
	gtk_widget_add_css_class(add, "flat");
	gtk_widget_set_tooltip_text(add, "Open a port");
	g_signal_connect(add, "clicked", G_CALLBACK(dev_add_port), NULL);
	adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(DV.net_grp), add);

	DV.page = page;
	AdwNavigationPage *p = push_page("Developer mode", "developer", page);
	g_signal_connect(p, "hidden", G_CALLBACK(dev_page_hidden), NULL);
	dev_show();
	pin_refresh();	/* whether turning it on asks for the PIN */
	dev_refresh();
	DV.timer = g_timeout_add_seconds(3, dev_tick, NULL);
}

/* ---- main page ---- */

/* ---- app permissions (M3.5): decisions kept by tantraos-appd ---- */

#define PERM_NAME "org.tantraos.AppScopes"
#define PERM_PATH "/org/tantraos/Permissions"
#define PERM_IFACE "org.tantraos.Permissions1"

static const struct { const char *id, *label; } perm_labels[] = {
	{ "network", "Internet" }, { "user-files", "Your files" }, { "camera", "Camera" },
	{ "microphone", "Microphone" }, { "location", "Location" }, { "contacts", "Contacts" },
};

typedef struct {
	char *app_id, *perm;
} PermRow;

static void perm_row_free(gpointer p, GClosure *c)
{
	(void)c;
	PermRow *r = p;
	g_free(r->app_id);
	g_free(r->perm);
	g_free(r);
}

static void perm_set_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r)
		toast("Could not change the permission");
}

static void on_perm_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	(void)pspec;
	PermRow *pr = data;
	gboolean on = adw_switch_row_get_active(ADW_SWITCH_ROW(row));
	g_dbus_connection_call(S.sysbus, PERM_NAME, PERM_PATH, PERM_IFACE, "Set",
			       g_variant_new("(sss)", pr->app_id, pr->perm, on ? "allow" : "deny"), NULL,
			       G_DBUS_CALL_FLAGS_NONE, 5000, NULL, perm_set_done, NULL);
}

/* decision of app for perm from tantraos-appd's List: 1 allow, 0 deny, -1 none */
static int perm_decision(GVariant *list, const char *app, const char *perm)
{
	GVariantIter it;
	const char *a, *p, *what;
	if (!list)
		return -1;
	g_variant_iter_init(&it, list);
	while (g_variant_iter_next(&it, "(&s&s&s)", &a, &p, &what))
		if (!strcmp(a, app) && !strcmp(p, perm))
			return !strcmp(what, "allow");
	return -1;
}

/* An app that came with the system as a package (tantraos-app preinstall):
 * its permissions are allowed until revoked, as a system app's. */
static gboolean app_preinstalled(const char *id)
{
	g_autofree char *path = g_build_filename("/data/apps/db", id, NULL);
	g_autofree char *text = NULL;
	return g_file_get_contents(path, &text, NULL, NULL) && strstr(text, "\nOrigin=preinstall\n");
}

/* One expander per app that asks for permissions, with a switch for each. */
static void add_app_perms(GtkWidget *grp, const char *path, const char *desktop_id, gboolean system,
			  GVariant *decisions)
{
	g_autoptr(GKeyFile) kf = g_key_file_new();
	if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
		return;
	g_autofree char *perms = g_key_file_get_string(kf, "Desktop Entry", "X-TantraOS-Permissions", NULL);
	g_autofree char *name = g_key_file_get_locale_string(kf, "Desktop Entry", "Name", NULL, NULL);
	g_autofree char *wmclass = g_key_file_get_string(kf, "Desktop Entry", "StartupWMClass", NULL);
	if (!perms || !*perms || !name || g_key_file_get_boolean(kf, "Desktop Entry", "Hidden", NULL))
		return;
	const char *app_id = wmclass && *wmclass ? wmclass : desktop_id;
	GtkWidget *exp = adw_expander_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(exp), name);
	GString *summary = g_string_new(NULL);
	g_auto(GStrv) list = g_strsplit(perms, ";", -1);
	for (int i = 0; list[i]; i++) {
		const char *label = NULL;
		for (size_t j = 0; j < G_N_ELEMENTS(perm_labels); j++)
			if (!strcmp(perm_labels[j].id, list[i]))
				label = perm_labels[j].label;
		if (!label)
			continue;
		int d = perm_decision(decisions, app_id, list[i]);
		gboolean on = d < 0 ? system : d;
		GtkWidget *row = adw_switch_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), label);
		if (d < 0 && !system)
			adw_action_row_set_subtitle(ADW_ACTION_ROW(row), "Asked when the app starts");
		adw_switch_row_set_active(ADW_SWITCH_ROW(row), on);
		PermRow *pr = g_new0(PermRow, 1);
		pr->app_id = g_strdup(app_id);
		pr->perm = g_strdup(list[i]);
		g_signal_connect_data(row, "notify::active", G_CALLBACK(on_perm_switch), pr, perm_row_free, 0);
		adw_expander_row_add_row(ADW_EXPANDER_ROW(exp), row);
		if (on)
			g_string_append_printf(summary, "%s%s", summary->len ? ", " : "", label);
	}
	adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(exp), summary->len ? summary->str : "Nothing allowed");
	g_string_free(summary, TRUE);
	gtk_widget_set_name(exp, app_id); /* for tests and accessibility tools */
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(grp), exp);
}

static void open_permissions(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, NULL);
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g),
		"What each app may use. Turning something off closes the app if it is running.");
	g_autoptr(GVariant) reply = S.sysbus ? g_dbus_connection_call_sync(S.sysbus, PERM_NAME, PERM_PATH, PERM_IFACE,
		"List", NULL, G_VARIANT_TYPE("(a(sss))"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL) : NULL;
	g_autoptr(GVariant) decisions = reply ? g_variant_get_child_value(reply, 0) : NULL;
	/* the same order as the home screen: an app on /data replaces a system one */
	static const char *const dirs[] = { "/data/apps/share/applications", "/usr/share/applications" };
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (int d = 0; d < 2; d++) {
		g_autoptr(GDir) dir = g_dir_open(dirs[d], 0, NULL);
		const char *f;
		g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
		while (dir && (f = g_dir_read_name(dir)))
			if (g_str_has_suffix(f, ".desktop") && f[0] != '.')
				g_ptr_array_add(names, g_strdup(f));
		g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
		for (guint i = 0; i < names->len; i++) {
			const char *n = names->pdata[i];
			g_autofree char *id = g_strndup(n, strlen(n) - 8);
			if (g_hash_table_contains(seen, id))
				continue;
			g_hash_table_add(seen, g_strdup(id));
			g_autofree char *path = g_build_filename(dirs[d], n, NULL);
			add_app_perms(g, path, id, d == 1 || app_preinstalled(id), decisions);
		}
	}
	if (!reply)
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), "The permission service is not running");
	push_page("App permissions", "permissions", page);
}

/* ---- system update (tantraos-updated, M6) ---- */

#define UPD_NAME  "org.tantraos.Update1"
#define UPD_PATH  "/org/tantraos/Update"
#define UPD_IFACE "org.tantraos.Update1"

static void upd_call(const char *method);

static void upd_show(GVariant *st)
{
	const char *state, *current, *available, *message, *slot, *rolled_back;
	gint32 progress;
	g_variant_get(st, "(&s&s&si&s&s&s)", &state, &current, &available, &progress, &message, &slot, &rolled_back);
	if (!S.upd_status)
		return;
	g_snprintf(S.upd_state, sizeof(S.upd_state), "%s", state);
	g_autofree char *title = NULL, *sub = NULL;
	const char *button = NULL;
	gboolean busy = FALSE;
	if (!strcmp(state, "checking")) {
		title = g_strdup("Checking for updates…");
		busy = TRUE;
	} else if (!strcmp(state, "up-to-date")) {
		title = g_strdup("TantraOS is up to date");
		button = "Check again";
	} else if (!strcmp(state, "available")) {
		title = g_strdup("Update available");
		sub = g_strdup_printf("Version %s", available);
		button = "Download and install";
	} else if (!strcmp(state, "downloading") || !strcmp(state, "installing")) {
		title = g_strdup_printf("%s… %d%%", !strcmp(state, "downloading") ? "Downloading" : "Installing", progress);
		sub = g_strdup("You can keep using the phone");
		busy = TRUE;
	} else if (!strcmp(state, "installed")) {
		title = g_strdup("Restart to finish the update");
		sub = *available ? g_strdup_printf("Version %s is installed", available) : NULL;
		button = "Restart now";
	} else if (!strcmp(state, "error")) {
		title = g_strdup("Could not update");
		sub = g_strdup(message);
		button = "Try again";
	} else {
		title = g_strdup("Not checked yet");
		button = "Check for updates";
	}
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(S.upd_status), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(S.upd_status), sub ? sub : "");
	gtk_widget_set_visible(S.upd_progress, busy);
	if (busy)
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(S.upd_progress),
					      !strcmp(state, "checking") ? 0 : progress / 100.0);
	gtk_widget_set_visible(S.upd_button, button != NULL);
	if (button)
		gtk_button_set_label(GTK_BUTTON(S.upd_button), button);
	g_autofree char *ver = g_strdup_printf("%s, slot %s", *current ? current : "unknown",
					       *slot ? slot : "?");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(S.upd_version), ver);
	if (*rolled_back) {
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(S.upd_note),
			"The last update did not start, so the phone went back to this version.");
	}
	/* first visit: look for an update straight away */
	if (!strcmp(state, "idle"))
		upd_call("Check");
}

static void upd_status_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (r) {
		upd_show(r);
	} else if (S.upd_status) {
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(S.upd_status), "The update service is not running");
		gtk_widget_set_visible(S.upd_button, FALSE);
	}
}

static void upd_refresh(void)
{
	if (S.sysbus)
		g_dbus_connection_call(S.sysbus, UPD_NAME, UPD_PATH, UPD_IFACE, "GetStatus", NULL,
				       G_VARIANT_TYPE("(sssisss)"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
				       upd_status_done, NULL);
}

static void upd_call_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)data;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!r) {
		g_dbus_error_strip_remote_error(err);
		toast(err->message);
	}
	upd_refresh();
}

static void upd_call(const char *method)
{
	if (S.sysbus)
		g_dbus_connection_call(S.sysbus, UPD_NAME, UPD_PATH, UPD_IFACE, method, NULL, NULL,
				       G_DBUS_CALL_FLAGS_NONE, 10000, NULL, upd_call_done, NULL);
}

static void upd_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
			const char *signal, GVariant *params, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)params, (void)data;
	upd_refresh();
}

static void on_upd_button(GtkButton *b, gpointer data)
{
	(void)b, (void)data;
	if (!strcmp(S.upd_state, "available"))
		upd_call("Install");
	else if (!strcmp(S.upd_state, "installed"))
		upd_call("Restart");
	else
		upd_call("Check");
}

static void upd_page_hidden(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	if (S.upd_signal && S.sysbus)
		g_dbus_connection_signal_unsubscribe(S.sysbus, S.upd_signal);
	S.upd_signal = 0;
	S.upd_status = NULL;
}

static void open_update(void)
{
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, NULL);
	S.upd_note = g;
	S.upd_status = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(S.upd_status), "Checking for updates…");
	adw_action_row_add_prefix(ADW_ACTION_ROW(S.upd_status), gtk_image_new_from_icon_name("view-refresh-symbolic"));
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), S.upd_status);
	S.upd_progress = gtk_progress_bar_new();
	gtk_widget_set_margin_top(S.upd_progress, 12);
	gtk_widget_set_visible(S.upd_progress, FALSE);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), S.upd_progress);
	S.upd_button = gtk_button_new_with_label("Check for updates");
	gtk_widget_add_css_class(S.upd_button, "pill");
	gtk_widget_add_css_class(S.upd_button, "suggested-action");
	gtk_widget_set_halign(S.upd_button, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(S.upd_button, 18);
	g_signal_connect(S.upd_button, "clicked", G_CALLBACK(on_upd_button), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), S.upd_button);

	g = group(page, "Installed");
	S.upd_version = info_row(g, "Version", "");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g),
		"Updates install into the other system slot while you use the phone. If an update "
		"does not start, the phone goes back to the version it had.");
	S.upd_state[0] = 0;
	if (S.sysbus)
		S.upd_signal = g_dbus_connection_signal_subscribe(S.sysbus, NULL, UPD_IFACE, "Changed", UPD_PATH,
								  NULL, G_DBUS_SIGNAL_FLAGS_NONE, upd_changed, NULL, NULL);
	AdwNavigationPage *p = push_page("System update", "update", page);
	g_signal_connect(p, "hidden", G_CALLBACK(upd_page_hidden), NULL);
	upd_refresh();
}

static void main_showing(AdwNavigationPage *p, gpointer d)
{
	(void)p, (void)d;
	update_device_rows();
	time_show();
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	if (S.win) {
		gtk_window_present(S.win);
		return;
	}
	S.win = GTK_WINDOW(adw_application_window_new(app));
	tantraos_back_init(S.win, NULL);
	gtk_window_set_title(S.win, "Settings");
	gtk_window_set_default_size(S.win, 540, 1038);

	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *g = group(page, "Connections");
	S.qs_groups[0] = g;
	wifi_row(g);
	switch_row(g, &qs[QS_BT]);
	switch_row(g, &qs[QS_MOBILE]);
	switch_row(g, &qs[QS_FLIGHT]);
	VP.main_row = nav_row(g, "changes-prevent-symbolic", "VPN", G_CALLBACK(open_vpn));
	adw_action_row_set_subtitle(ADW_ACTION_ROW(VP.main_row), "Off");

	g = group(page, "Display and notifications");
	S.qs_groups[1] = g;
	GtkWidget *r = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), "Brightness");
	adw_action_row_add_prefix(ADW_ACTION_ROW(r), gtk_image_new_from_icon_name("display-brightness-symbolic"));
	S.bright = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1);
	gtk_widget_set_hexpand(S.bright, TRUE);
	gtk_widget_set_size_request(S.bright, 220, -1);
	gtk_widget_set_valign(S.bright, GTK_ALIGN_CENTER);
	g_signal_connect(S.bright, "value-changed", G_CALLBACK(on_bright), NULL);
	adw_action_row_add_suffix(ADW_ACTION_ROW(r), S.bright);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), r);
	switch_row(g, &qs[QS_ROTATION]);
	switch_row(g, &qs[QS_DND]);
	switch_row(g, &qs[QS_GESTURES]);

	g = group(page, "Security");
	S.pin_row = nav_row(g, "dialog-password-symbolic", "Screen lock PIN", G_CALLBACK(open_pin));
	nav_row(g, "emblem-important-symbolic", "App permissions", G_CALLBACK(open_permissions));

	g = group(page, "Phone");
	TM.main_row = nav_row(g, "document-open-recent-symbolic", "Date and time", G_CALLBACK(open_time));
	KB.main_row = nav_row(g, "text-x-generic-symbolic", "Keyboard", G_CALLBACK(open_keyboard));
	kbd_show();
	S.storage_row = nav_row(g, "drive-harddisk-symbolic", "Storage", G_CALLBACK(open_storage));
	S.memory_row = nav_row(g, "system-run-symbolic", "Memory", G_CALLBACK(open_memory));
	DV.main_row = nav_row(g, "network-server-symbolic", "Developer mode", G_CALLBACK(open_developer));
	nav_row(g, "view-refresh-symbolic", "System update", G_CALLBACK(open_update));
	nav_row(g, "info-outline-symbolic", "About phone", G_CALLBACK(open_about));

	GtkWidget *tv = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), adw_header_bar_new());
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), page);
	AdwNavigationPage *main = adw_navigation_page_new_with_tag(tv, "Settings", "main");
	g_signal_connect(main, "showing", G_CALLBACK(main_showing), NULL);

	S.nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());
	adw_navigation_view_add(S.nav, main);
	S.toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
	adw_toast_overlay_set_child(S.toasts, GTK_WIDGET(S.nav));
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(S.win), GTK_WIDGET(S.toasts));

	update_device_rows();
	qs_connect();
	pin_refresh();
	gtk_window_present(S.win);
}

/* show-page: the home screen's long press on a quick settings tile ("wifi",
 * or "main" for the switches on the main page). */
static void show_page(GSimpleAction *action, GVariant *param, gpointer app)
{
	(void)action;
	activate(GTK_APPLICATION(app), NULL);
	adw_navigation_view_pop_to_tag(S.nav, "main");
	if (!strcmp(g_variant_get_string(param, NULL), "wifi"))
		open_wifi();
	else if (!strcmp(g_variant_get_string(param, NULL), "vpn"))
		open_vpn();
	else if (!strcmp(g_variant_get_string(param, NULL), "developer"))
		open_developer();
	else if (!strcmp(g_variant_get_string(param, NULL), "time"))
		open_time();
	else if (!strcmp(g_variant_get_string(param, NULL), "keyboard"))
		open_keyboard();
}

/* --page=NAME: the same, when the home screen starts the app for it. A copy
 * that is already running gets the action (GApplication sends it over D-Bus). */
static gint local_options(GApplication *app, GVariantDict *opts, gpointer data)
{
	(void)data;
	const char *page;
	if (!g_variant_dict_lookup(opts, "page", "&s", &page))
		return -1;
	g_autoptr(GError) err = NULL;
	if (!g_application_register(app, NULL, &err)) {
		g_warning("settings: %s", err->message);
		return 1;
	}
	g_action_group_activate_action(G_ACTION_GROUP(app), "show-page", g_variant_new_string(page));
	return g_application_get_is_remote(app) ? 0 : -1;
}

int main(int argc, char **argv)
{
	g_autoptr(AdwApplication) app = adw_application_new("org.tantraos.apps.Settings", G_APPLICATION_DEFAULT_FLAGS);
	static const GActionEntry actions[] = { { .name = "show-page", .activate = show_page, .parameter_type = "s" } };
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), app);
	g_application_add_main_option(G_APPLICATION(app), "page", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING,
				      "Open a page: wifi, vpn, time, keyboard, developer, main", "NAME");
	g_signal_connect(app, "handle-local-options", G_CALLBACK(local_options), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
