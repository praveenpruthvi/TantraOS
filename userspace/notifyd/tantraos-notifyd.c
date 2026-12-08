/*
 * tantraos-notifyd: TantraOS notification service.
 *
 * Implements the freedesktop.org notification API (org.freedesktop.Notifications,
 * spec 1.2) on the session bus, so existing Linux apps and notify-send style
 * tools work, and keeps the list of current notifications for the system UI
 * (tantraos-home) through a small private interface:
 *
 *   object    /org/tantraos/Notifications
 *   interface org.tantraos.NotificationList1
 *     List() -> a(usssyxas)      id, app, summary, body, urgency, time (µs, realtime), actions
 *     Dismiss(u id)              user swiped it away
 *     DismissAll()
 *     Invoke(u id, s action)     user tapped it (action "default") or a button
 *     signal Posted(u id, s app, s summary, s body, y urgency)   show a banner
 *     signal Changed()           the list changed; call List()
 *
 * Notifications are kept in memory until dismissed, closed by the app, or
 * expired (expire_timeout > 0). They are plain text (no body-markup).
 * Limits protect a 2 GB phone from a flooding app: at most MAX_NOTIFS kept
 * (oldest dropped first), and long strings are cut.
 *
 * The log (journal) records ids, app names and actions, never the content.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#define FDO_PATH "/org/freedesktop/Notifications"
#define FDO_IFACE "org.freedesktop.Notifications"
#define LIST_PATH "/org/tantraos/Notifications"
#define LIST_IFACE "org.tantraos.NotificationList1"

#define MAX_NOTIFS 64
#define MAX_APP 64
#define MAX_SUMMARY 200
#define MAX_BODY 1000
#define MAX_ACTIONS 16           /* strings: 8 key/label pairs */

/* NotificationClosed reasons (spec) */
enum { CLOSED_EXPIRED = 1, CLOSED_DISMISSED = 2, CLOSED_BY_APP = 3, CLOSED_OTHER = 4 };

struct notif {
	uint32_t id;
	char *app, *summary, *body;
	uint8_t urgency;            /* 0 low, 1 normal, 2 critical */
	uint64_t time_usec;         /* CLOCK_REALTIME, for "5 min ago" */
	uint64_t expire_usec;       /* CLOCK_MONOTONIC deadline, 0 = never */
	char **actions;             /* NULL-terminated key/label pairs */
	bool resident;              /* stays after an action is invoked */
};

static struct notif *notifs[MAX_NOTIFS];   /* oldest first */
static int nnotifs;
static uint32_t next_id = 1;
static sd_bus *bus;
static sd_event *event;
static sd_event_source *expire_timer;

/* ---------- helpers ---------- */

static uint64_t now_usec(clockid_t clk)
{
	struct timespec ts;
	clock_gettime(clk, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* Copy at most max bytes of s, not splitting a UTF-8 character, with control
 * characters (other than newline) replaced by spaces. */
static char *clean_copy(const char *s, size_t max)
{
	size_t n = strlen(s);
	if (n > max) {
		n = max;
		while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
			n--;
	}
	char *out = strndup(s, n);
	if (!out)
		return NULL;
	for (char *p = out; *p; p++)
		if ((unsigned char)*p < 0x20 && *p != '\n')
			*p = ' ';
	return out;
}

static void notif_free(struct notif *n)
{
	if (!n)
		return;
	free(n->app);
	free(n->summary);
	free(n->body);
	if (n->actions)
		for (char **a = n->actions; *a; a++)
			free(*a);
	free(n->actions);
	free(n);
}

static int find(uint32_t id)
{
	for (int i = 0; i < nnotifs; i++)
		if (notifs[i]->id == id)
			return i;
	return -1;
}

static void emit_changed(void)
{
	sd_bus_emit_signal(bus, LIST_PATH, LIST_IFACE, "Changed", "");
}

static void rearm_expiry(void);

/* Remove notification i and tell everyone why. */
static void remove_at(int i, uint32_t reason)
{
	struct notif *n = notifs[i];
	uint32_t id = n->id;
	memmove(&notifs[i], &notifs[i + 1], (nnotifs - i - 1) * sizeof(notifs[0]));
	nnotifs--;
	fprintf(stderr, "notification %u from %s closed (reason %u)\n", id, n->app, reason);
	notif_free(n);
	sd_bus_emit_signal(bus, FDO_PATH, FDO_IFACE, "NotificationClosed", "uu", id, reason);
	emit_changed();
	rearm_expiry();
}

/* ---------- expiry ---------- */

static int expire_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)s; (void)usec; (void)data;
	uint64_t now = now_usec(CLOCK_MONOTONIC);
	for (int i = 0; i < nnotifs;) {
		if (notifs[i]->expire_usec && notifs[i]->expire_usec <= now)
			remove_at(i, CLOSED_EXPIRED); /* rearms */
		else
			i++;
	}
	rearm_expiry();
	return 0;
}

static void rearm_expiry(void)
{
	uint64_t next = 0;
	for (int i = 0; i < nnotifs; i++)
		if (notifs[i]->expire_usec && (!next || notifs[i]->expire_usec < next))
			next = notifs[i]->expire_usec;
	if (!next) {
		if (expire_timer)
			sd_event_source_set_enabled(expire_timer, SD_EVENT_OFF);
		return;
	}
	if (!expire_timer) {
		if (sd_event_add_time(event, &expire_timer, CLOCK_MONOTONIC, next, 1000, expire_cb, NULL) < 0)
			return;
	} else {
		sd_event_source_set_time(expire_timer, next);
	}
	sd_event_source_set_enabled(expire_timer, SD_EVENT_ONESHOT);
}

/* ---------- org.freedesktop.Notifications ---------- */

static int m_get_capabilities(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	sd_bus_message *reply = NULL;
	int r = sd_bus_message_new_method_return(m, &reply);
	if (r >= 0)
		r = sd_bus_message_append(reply, "as", 3, "body", "actions", "persistence");
	if (r >= 0)
		r = sd_bus_send(NULL, reply, NULL);
	sd_bus_message_unref(reply);
	return r;
}

static int m_get_server_information(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	return sd_bus_reply_method_return(m, "ssss", "tantraos-notifyd", "TantraOS", "0.1", "1.2");
}

/* Read the hints dictionary; we use urgency (y) and resident (b). */
static int read_hints(sd_bus_message *m, uint8_t *urgency, bool *resident)
{
	int r = sd_bus_message_enter_container(m, 'a', "{sv}");
	if (r < 0)
		return r;
	while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
		const char *key, *contents;
		char type;
		if ((r = sd_bus_message_read(m, "s", &key)) < 0)
			return r;
		if ((r = sd_bus_message_peek_type(m, &type, &contents)) < 0)
			return r;
		if (!strcmp(key, "urgency") && !strcmp(contents, "y")) {
			r = sd_bus_message_read(m, "v", "y", urgency);
		} else if (!strcmp(key, "resident") && !strcmp(contents, "b")) {
			int b = 0;
			r = sd_bus_message_read(m, "v", "b", &b);
			*resident = b;
		} else {
			r = sd_bus_message_skip(m, "v");
		}
		if (r < 0)
			return r;
		if ((r = sd_bus_message_exit_container(m)) < 0)
			return r;
	}
	if (r < 0)
		return r;
	return sd_bus_message_exit_container(m);
}

static int m_notify(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data;
	const char *app, *icon, *summary, *body;
	uint32_t replaces;
	char **actions = NULL;
	uint8_t urgency = 1;
	bool resident = false;
	int32_t timeout;
	int r;

	if ((r = sd_bus_message_read(m, "susss", &app, &replaces, &icon, &summary, &body)) < 0)
		return r;
	if ((r = sd_bus_message_read_strv(m, &actions)) < 0)
		return r;
	if ((r = read_hints(m, &urgency, &resident)) < 0)
		goto out;
	if ((r = sd_bus_message_read(m, "i", &timeout)) < 0)
		goto out;
	(void)icon; /* icons come later (app registry, M1.11) */

	struct notif *n = calloc(1, sizeof(*n));
	if (!n) {
		r = -ENOMEM;
		goto out;
	}
	n->app = clean_copy(app[0] ? app : "App", MAX_APP);
	n->summary = clean_copy(summary, MAX_SUMMARY);
	n->body = clean_copy(body, MAX_BODY);
	n->urgency = urgency > 2 ? 2 : urgency;
	n->resident = resident;
	n->time_usec = now_usec(CLOCK_REALTIME);
	n->expire_usec = timeout > 0 ? now_usec(CLOCK_MONOTONIC) + (uint64_t)timeout * 1000 : 0;
	n->actions = calloc(MAX_ACTIONS + 1, sizeof(char *));
	if (!n->app || !n->summary || !n->body || !n->actions) {
		notif_free(n);
		r = -ENOMEM;
		goto out;
	}
	int na = 0;
	for (char **a = actions; a && a[0] && a[1] && na + 2 <= MAX_ACTIONS; a += 2) {
		n->actions[na++] = clean_copy(a[0], 64);
		n->actions[na++] = clean_copy(a[1], 64);
	}

	int i = replaces ? find(replaces) : -1;
	if (i >= 0) { /* update in place, same id */
		n->id = replaces;
		notif_free(notifs[i]);
		notifs[i] = n;
	} else {
		if (nnotifs == MAX_NOTIFS) {
			/* full: drop the oldest that is not critical, else the oldest */
			int drop = 0;
			for (int k = 0; k < nnotifs; k++)
				if (notifs[k]->urgency < 2) {
					drop = k;
					break;
				}
			remove_at(drop, CLOSED_OTHER);
		}
		n->id = next_id++;
		if (next_id == 0)
			next_id = 1;
		notifs[nnotifs++] = n;
	}
	fprintf(stderr, "notification %u from %s posted (urgency %u)\n", n->id, n->app, n->urgency);
	sd_bus_emit_signal(bus, LIST_PATH, LIST_IFACE, "Posted", "usssy",
			   n->id, n->app, n->summary, n->body, n->urgency);
	emit_changed();
	rearm_expiry();
	r = sd_bus_reply_method_return(m, "u", n->id);
out:
	if (actions)
		for (char **a = actions; *a; a++)
			free(*a);
	free(actions);
	(void)err;
	return r;
}

static int m_close_notification(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	uint32_t id;
	int r = sd_bus_message_read(m, "u", &id);
	if (r < 0)
		return r;
	int i = find(id);
	if (i >= 0)
		remove_at(i, CLOSED_BY_APP);
	return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable fdo_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("GetCapabilities", "", "as", m_get_capabilities, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", m_notify, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("CloseNotification", "u", "", m_close_notification, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("GetServerInformation", "", "ssss", m_get_server_information,
		      SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
	SD_BUS_SIGNAL("ActionInvoked", "us", 0),
	SD_BUS_VTABLE_END,
};

/* ---------- org.tantraos.NotificationList1 ---------- */

static int m_list(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	sd_bus_message *reply = NULL;
	int r = sd_bus_message_new_method_return(m, &reply);
	if (r < 0)
		return r;
	r = sd_bus_message_open_container(reply, 'a', "(usssyxas)");
	for (int i = 0; r >= 0 && i < nnotifs; i++) {
		struct notif *n = notifs[i];
		r = sd_bus_message_open_container(reply, 'r', "usssyxas");
		if (r >= 0)
			r = sd_bus_message_append(reply, "usssyx", n->id, n->app, n->summary, n->body,
						  n->urgency, (int64_t)n->time_usec);
		if (r >= 0)
			r = sd_bus_message_append_strv(reply, n->actions);
		if (r >= 0)
			r = sd_bus_message_close_container(reply);
	}
	if (r >= 0)
		r = sd_bus_message_close_container(reply);
	if (r >= 0)
		r = sd_bus_send(NULL, reply, NULL);
	sd_bus_message_unref(reply);
	return r;
}

static int m_dismiss(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	uint32_t id;
	int r = sd_bus_message_read(m, "u", &id);
	if (r < 0)
		return r;
	int i = find(id);
	if (i >= 0)
		remove_at(i, CLOSED_DISMISSED);
	return sd_bus_reply_method_return(m, "");
}

static int m_dismiss_all(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	while (nnotifs > 0)
		remove_at(nnotifs - 1, CLOSED_DISMISSED);
	return sd_bus_reply_method_return(m, "");
}

static int m_invoke(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	uint32_t id;
	const char *action;
	int r = sd_bus_message_read(m, "us", &id, &action);
	if (r < 0)
		return r;
	int i = find(id);
	if (i < 0)
		return sd_bus_reply_method_return(m, "");
	struct notif *n = notifs[i];
	bool known = false;
	for (char **a = n->actions; a[0] && a[1]; a += 2)
		if (!strcmp(a[0], action))
			known = true;
	/* Only actions the app offered are sent back to it. Tapping a
	 * notification without a "default" action just dismisses it. */
	if (known) {
		fprintf(stderr, "notification %u from %s: action %s\n", id, n->app, action);
		sd_bus_emit_signal(bus, FDO_PATH, FDO_IFACE, "ActionInvoked", "us", id, action);
	}
	if (!n->resident)
		remove_at(i, CLOSED_DISMISSED);
	return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable list_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("List", "", "a(usssyxas)", m_list, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Dismiss", "u", "", m_dismiss, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("DismissAll", "", "", m_dismiss_all, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Invoke", "us", "", m_invoke, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("Posted", "usssy", 0),
	SD_BUS_SIGNAL("Changed", "", 0),
	SD_BUS_VTABLE_END,
};

int main(void)
{
	int r;
	setvbuf(stderr, NULL, _IOLBF, 0);
	if ((r = sd_event_default(&event)) < 0)
		goto fail;
	/* the session bus from DBUS_SESSION_BUS_ADDRESS (tantraos-session-bus) */
	if ((r = sd_bus_open_user(&bus)) < 0)
		goto fail;
	if ((r = sd_bus_add_object_vtable(bus, NULL, FDO_PATH, FDO_IFACE, fdo_vtable, NULL)) < 0)
		goto fail;
	if ((r = sd_bus_add_object_vtable(bus, NULL, LIST_PATH, LIST_IFACE, list_vtable, NULL)) < 0)
		goto fail;
	if ((r = sd_bus_request_name(bus, "org.freedesktop.Notifications", 0)) < 0)
		goto fail;
	if ((r = sd_bus_attach_event(bus, event, 0)) < 0)
		goto fail;
	fprintf(stderr, "tantraos-notifyd ready\n");
	r = sd_event_loop(event);
fail:
	if (r < 0)
		fprintf(stderr, "tantraos-notifyd: %s\n", strerror(-r));
	return r < 0 ? 1 : 0;
}
