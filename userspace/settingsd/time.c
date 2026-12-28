/*
 * The phone's time zone: part of tantraos-settingsd.
 *
 *   object    /org/tantraos/Settings
 *   interface org.tantraos.Time1
 *     TimeZone s      e.g. "Asia/Kolkata" (read only, PropertiesChanged)
 *     Automatic b     look the zone up when the phone gets online (read-write)
 *     SetTimeZone(s)  the user's choice; turns Automatic off
 *     Clock24 b       show times as 18:30 or as 6:30 PM (read-write)
 *
 * The clock itself is set by systemd-timesyncd. The system partition is read
 * only, so /etc/localtime there is a link to LINK, which this service keeps
 * pointing at the zone's file; app sandboxes see LINK's folder too. The clock
 * format is in CLOCK there ("24" or "12"), for apps: tantraos/clock.h in the SDK.
 *
 * The lookup asks a web service which zone this internet connection is in. It
 * needs HTTPS, so a unit of its own does it (LOOKUP_UNIT, no privileges); the
 * answer appears in FOUND. Not while a VPN is on: that would give the zone of
 * the VPN's server.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "time.h"
#include "vpn.h"

#define PATH "/org/tantraos/Settings"
#define IFACE "org.tantraos.Time1"
#define DIR_ "/data/system/settings"
#define FILE_ DIR_ "/time.conf"
#define RUN_ "/run/tantraos-time"
#define LINK RUN_ "/localtime"
#define CLOCK RUN_ "/clock"
#define FOUND "found"
#define ZONES "/usr/share/zoneinfo/"
#define LOOKUP_UNIT "tantraos-timezone.service"
#define LOOKUP_EVERY 3600 /* s: not more often, however often the network comes and goes */

static sd_bus *bus;
static char zone[64] = "Etc/UTC";
static bool automatic = true;
static bool clock24 = true;
static bool online;
static time_t looked_up; /* CLOCK_BOOTTIME of the last answer, 0 = none */

static time_t uptime(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return ts.tv_sec + 1;
}

/* A name from the zone database, and nothing else: it becomes a link. */
static bool valid_zone(const char *z)
{
	char path[128], magic[4];
	size_t n = strlen(z);
	if (!n || n >= sizeof(zone) || z[0] == '/' || strstr(z, "..") ||
	    strspn(z, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+-/") != n)
		return false;
	snprintf(path, sizeof(path), ZONES "%s", z);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	bool ok = read(fd, magic, 4) == 4 && !memcmp(magic, "TZif", 4);
	close(fd);
	return ok;
}

static void load(void)
{
	FILE *f = fopen(FILE_, "re");
	char line[128], z[64];
	int v;
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "automatic=%d", &v) == 1)
			automatic = v != 0;
		else if (sscanf(line, "clock24=%d", &v) == 1)
			clock24 = v != 0;
		else if (sscanf(line, "zone=%63s", z) == 1 && valid_zone(z))
			strcpy(zone, z);
	}
	fclose(f);
}

static void save(void)
{
	char tmp[] = FILE_ ".XXXXXX";
	mkdir("/data/system", 0755);
	mkdir(DIR_, 0700);
	int fd = mkostemp(tmp, O_CLOEXEC);
	FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
	if (f) {
		fprintf(f, "zone=%s\nautomatic=%d\nclock24=%d\n", zone, automatic, clock24);
		bool ok = fflush(f) == 0 && fsync(fd) == 0;
		fclose(f);
		if (ok && rename(tmp, FILE_) == 0)
			return;
		unlink(tmp);
	}
	fprintf(stderr, "tantraos-settingsd: cannot save %s: %s\n", FILE_, strerror(errno));
}

static void apply(void)
{
	char target[128];
	mkdir(RUN_, 0755);
	snprintf(target, sizeof(target), ZONES "%s", zone);
	unlink(LINK ".new");
	if (symlink(target, LINK ".new") < 0 || rename(LINK ".new", LINK) < 0)
		fprintf(stderr, "tantraos-settingsd: %s: %s\n", LINK, strerror(errno));
}

static void apply_clock(void)
{
	FILE *f = fopen(CLOCK ".new", "we");
	bool ok = f && fprintf(f, "%d\n", clock24 ? 24 : 12) > 0;
	if (f)
		ok = fclose(f) == 0 && ok;
	if (!ok || chmod(CLOCK ".new", 0644) < 0 || rename(CLOCK ".new", CLOCK) < 0)
		fprintf(stderr, "tantraos-settingsd: %s: %s\n", CLOCK, strerror(errno));
}

static void set_zone(const char *z, const char *who)
{
	if (!strcmp(z, zone))
		return;
	strcpy(zone, z);
	apply();
	save();
	fprintf(stderr, "tantraos-settingsd: time zone %s (%s)\n", zone, who);
	sd_bus_emit_properties_changed(bus, PATH, IFACE, "TimeZone", NULL);
}

/* ---------- looking it up ---------- */

static void look_up(void)
{
	if (!automatic || !online || vpn_active() || (looked_up && uptime() - looked_up < LOOKUP_EVERY))
		return;
	int r = sd_bus_call_method_async(bus, NULL, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
					 "org.freedesktop.systemd1.Manager", "StartUnit", NULL, NULL, "ss",
					 LOOKUP_UNIT, "replace");
	if (r < 0)
		fprintf(stderr, "tantraos-settingsd: %s: %s\n", LOOKUP_UNIT, strerror(-r));
}

static int found_cb(sd_event_source *s, const struct inotify_event *ev, void *data)
{
	(void)s, (void)data;
	char z[64] = "";
	if (!ev->len || strcmp(ev->name, FOUND))
		return 0;
	FILE *f = fopen(RUN_ "/" FOUND, "re");
	if (!f)
		return 0;
	if (fscanf(f, "%63s", z) != 1)
		z[0] = 0;
	fclose(f);
	/* a VPN or the switch may have been turned while it was looking */
	if (!z[0] || !automatic || vpn_active())
		return 0;
	if (!valid_zone(z)) {
		fprintf(stderr, "tantraos-settingsd: the time zone lookup gave no known zone\n");
		return 0;
	}
	looked_up = uptime();
	set_zone(z, "looked up");
	return 0;
}

static void set_online(const char *state)
{
	bool on = !strcmp(state, "online") || !strcmp(state, "partial");
	bool came = on && !online;
	online = on;
	if (came)
		look_up();
}

static int online_reply(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data, (void)err;
	const char *state;
	if (!sd_bus_message_is_method_error(m, NULL) && sd_bus_message_read(m, "v", "s", &state) >= 0)
		set_online(state);
	return 0;
}

static void ask_online(void)
{
	sd_bus_call_method_async(bus, NULL, "org.freedesktop.network1", "/org/freedesktop/network1",
				 "org.freedesktop.DBus.Properties", "Get", online_reply, NULL, "ss",
				 "org.freedesktop.network1.Manager", "OnlineState");
}

static int network_changed(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)m, (void)data, (void)err;
	ask_online();
	return 0;
}

/* ---------- D-Bus ---------- */

static int get_zone(sd_bus *b, const char *path, const char *iface, const char *prop,
		    sd_bus_message *reply, void *data, sd_bus_error *err)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)err;
	return sd_bus_message_append(reply, "s", zone);
}

static int get_automatic(sd_bus *b, const char *path, const char *iface, const char *prop,
			 sd_bus_message *reply, void *data, sd_bus_error *err)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)err;
	return sd_bus_message_append(reply, "b", automatic);
}

static void set_auto(bool on)
{
	if (on == automatic)
		return;
	automatic = on;
	save();
	fprintf(stderr, "tantraos-settingsd: automatic time zone %s\n", on ? "on" : "off");
	sd_bus_emit_properties_changed(bus, PATH, IFACE, "Automatic", NULL);
	if (on) {
		looked_up = 0;
		look_up();
	}
}

static int set_automatic(sd_bus *b, const char *path, const char *iface, const char *prop,
			 sd_bus_message *value, void *data, sd_bus_error *err)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)err;
	int v, r = sd_bus_message_read(value, "b", &v);
	if (r >= 0)
		set_auto(v != 0);
	return r < 0 ? r : 0;
}

static int get_clock24(sd_bus *b, const char *path, const char *iface, const char *prop,
		       sd_bus_message *reply, void *data, sd_bus_error *err)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)err;
	return sd_bus_message_append(reply, "b", clock24);
}

static int set_clock24(sd_bus *b, const char *path, const char *iface, const char *prop,
		       sd_bus_message *value, void *data, sd_bus_error *err)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)err;
	int v, r = sd_bus_message_read(value, "b", &v);
	if (r < 0 || clock24 == (v != 0))
		return r < 0 ? r : 0;
	clock24 = v != 0;
	apply_clock();
	save();
	sd_bus_emit_properties_changed(bus, PATH, IFACE, "Clock24", NULL);
	return 0;
}

static int method_set_zone(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data;
	const char *z;
	int r = sd_bus_message_read(m, "s", &z);
	if (r < 0)
		return r;
	if (!valid_zone(z))
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "No such time zone");
	set_auto(false);
	set_zone(z, "chosen");
	return sd_bus_reply_method_return(m, NULL);
}

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_PROPERTY("TimeZone", "s", get_zone, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
	SD_BUS_WRITABLE_PROPERTY("Automatic", "b", get_automatic, set_automatic, 0,
				 SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_WRITABLE_PROPERTY("Clock24", "b", get_clock24, set_clock24, 0,
				 SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("SetTimeZone", "s", "", method_set_zone, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END,
};

int time_init(sd_bus *b, sd_event *event)
{
	int r;
	bus = b;
	load();
	apply();
	apply_clock();
	if ((r = sd_bus_add_object_vtable(bus, NULL, PATH, IFACE, vtable, NULL)) < 0)
		return r;
	if ((r = sd_event_add_inotify(event, NULL, RUN_, IN_CLOSE_WRITE, found_cb, NULL)) < 0)
		fprintf(stderr, "tantraos-settingsd: %s: %s\n", RUN_, strerror(-r));
	sd_bus_match_signal_async(bus, NULL, "org.freedesktop.network1", "/org/freedesktop/network1",
				  "org.freedesktop.DBus.Properties", "PropertiesChanged", network_changed, NULL, NULL);
	ask_online();
	fprintf(stderr, "tantraos-settingsd: time zone %s, automatic %s\n", zone, automatic ? "on" : "off");
	return 0;
}
