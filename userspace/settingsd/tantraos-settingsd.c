/*
 * tantraos-settingsd: TantraOS quick settings service (system bus).
 *
 * Owns the settings behind the quick settings panel, saves them on /data and
 * applies the ones the kernel can apply today:
 *
 *   bus name  org.tantraos.Settings
 *   object    /org/tantraos/Settings
 *   interface org.tantraos.QuickSettings1   (read-write properties, PropertiesChanged)
 *     WiFi b          Wi-Fi radio on (rfkill, type wlan)
 *     Bluetooth b     Bluetooth radio on (rfkill, type bluetooth)
 *     MobileData b    mobile data allowed (stored; ModemManager uses it in M5.2)
 *     FlightMode b    all radios off (rfkill, each type); Wi-Fi and Bluetooth may
 *                     be turned back on while it is on, as on Android
 *     Brightness u    screen brightness, 1..100 percent (/sys/class/backlight;
 *                     a device may cap 100 % in /etc/tantraos/backlight.conf)
 *     Volume u        volume of all sound, 0..100 percent (0 is silence; volume.c)
 *     RotationLock b  keep the current orientation (stored; auto-rotate in M5.5)
 *     DoNotDisturb b  no banners except critical ones (applied by tantraos-home)
 *     GestureNavigation b  swipes instead of the Back, Home and Recent apps
 *                     bar (applied by tantraos-home and the shell); off by default
 *     Keyboards s     languages of the on-screen keyboard next to English, as
 *                     ids with commas ("hi,te"; applied by tantraos-home)
 *
 * Radios changed by something else (a hardware switch, the rfkill tool) are
 * noticed through /dev/rfkill and reported as property changes, so the panel
 * shows the real state. Saving is delayed by a second so dragging the
 * brightness slider writes the file once, not a hundred times.
 *
 * The same object also serves org.tantraos.Vpn1 (WireGuard VPNs, vpn.c) and
 * org.tantraos.Time1 (the time zone, time.c).
 *
 * Who may call it is set by the D-Bus policy (org.tantraos.Settings.conf):
 * root and the phone's user (the shell, the home screen and Settings).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <linux/rfkill.h>
#include <signal.h>
#include <stddef.h>
#include <sys/epoll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#include "time.h"
#include "volume.h"
#include "vpn.h"

#define PATH "/org/tantraos/Settings"
#define IFACE "org.tantraos.QuickSettings1"
#define DIR_ "/data/system/settings"
#define FILE_ DIR_ "/quick.conf"
#define BACKLIGHT "/sys/class/backlight"
#define BACKLIGHT_CONF "/etc/tantraos/backlight.conf"
#define RFKILL_DEV "/dev/rfkill"

static struct qs {
	bool wifi, bluetooth, mobile_data, flight, rotation_lock, dnd, gestures;
	uint32_t brightness, volume;
	char keyboards[64];
	/* radio states to restore when flight mode is turned off */
	bool wifi_before_flight, bt_before_flight;
} qs = { .wifi = true, .bluetooth = false, .mobile_data = true, .brightness = 70, .volume = 100,
	 .wifi_before_flight = true };

static sd_bus *bus;
static sd_event *event;
static sd_event_source *save_timer;

/* ---------- saving ---------- */

static struct { const char *key; bool *b; } bool_keys[] = {
	{ "wifi", &qs.wifi }, { "bluetooth", &qs.bluetooth }, { "mobile_data", &qs.mobile_data },
	{ "flight", &qs.flight }, { "rotation_lock", &qs.rotation_lock }, { "dnd", &qs.dnd },
	{ "gesture_navigation", &qs.gestures },
	{ "wifi_before_flight", &qs.wifi_before_flight }, { "bt_before_flight", &qs.bt_before_flight },
};
#define NKEYS (sizeof(bool_keys) / sizeof(bool_keys[0]))

/* Short ids and commas only; fits the field. */
static bool keyboards_ok(const char *s)
{
	return strlen(s) < sizeof(qs.keyboards) && !s[strspn(s, "abcdefghijklmnopqrstuvwxyz,")];
}

static void load(void)
{
	FILE *f = fopen(FILE_, "re");
	char line[128], key[64];
	unsigned v;
	if (!f)
		return; /* first boot: defaults */
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "keyboards=", 10)) {
			line[strcspn(line, "\n")] = 0;
			if (keyboards_ok(line + 10))
				strcpy(qs.keyboards, line + 10);
			continue;
		}
		if (sscanf(line, "%63[a-z_]=%u", key, &v) != 2)
			continue;
		if (!strcmp(key, "brightness")) {
			if (v >= 1 && v <= 100)
				qs.brightness = v;
			continue;
		}
		if (!strcmp(key, "volume")) {
			if (v <= 100)
				qs.volume = v;
			continue;
		}
		for (size_t i = 0; i < NKEYS; i++)
			if (!strcmp(key, bool_keys[i].key))
				*bool_keys[i].b = v != 0;
	}
	fclose(f);
}

/* Write a temporary file, fsync it and rename it over the old one, so a power
 * cut leaves either the old or the new settings, never half a file. */
static int save_now(void)
{
	char tmp[] = FILE_ ".XXXXXX";
	mkdir("/data/system", 0755);
	mkdir(DIR_, 0700);
	int fd = mkostemp(tmp, O_CLOEXEC);
	if (fd < 0)
		return -errno;
	FILE *f = fdopen(fd, "w");
	if (!f) {
		close(fd);
		unlink(tmp);
		return -ENOMEM;
	}
	for (size_t i = 0; i < NKEYS; i++)
		fprintf(f, "%s=%d\n", bool_keys[i].key, *bool_keys[i].b);
	fprintf(f, "brightness=%u\nvolume=%u\nkeyboards=%s\n", qs.brightness, qs.volume, qs.keyboards);
	int ok = fflush(f) == 0 && fsync(fd) == 0;
	fclose(f);
	if (!ok || rename(tmp, FILE_) < 0) {
		int e = errno;
		unlink(tmp);
		return -e;
	}
	return 0;
}

static int save_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)s; (void)usec; (void)data;
	int r = save_now();
	if (r < 0)
		fprintf(stderr, "tantraos-settingsd: cannot save %s: %s\n", FILE_, strerror(-r));
	return 0;
}

static void save_later(void)
{
	uint64_t now;
	sd_event_now(event, CLOCK_MONOTONIC, &now);
	if (!save_timer) {
		if (sd_event_add_time(event, &save_timer, CLOCK_MONOTONIC, now + 1000000, 0, save_cb, NULL) < 0)
			return;
	} else {
		sd_event_source_set_time(save_timer, now + 1000000);
	}
	sd_event_source_set_enabled(save_timer, SD_EVENT_ONESHOT);
}

/* ---------- applying ---------- */

static const char *rfkill_name(uint8_t type)
{
	switch (type) {
	case RFKILL_TYPE_ALL: return "all";
	case RFKILL_TYPE_WLAN: return "wlan";
	case RFKILL_TYPE_BLUETOOTH: return "bluetooth";
	case RFKILL_TYPE_WWAN: return "wwan";
	default: return "other";
	}
}

/* Soft-block or unblock every radio of a type. The kernel also keeps this as
 * the state for radios of that type that appear later. */
static void rfkill_set(uint8_t type, bool block)
{
	struct rfkill_event ev = { .type = type, .op = RFKILL_OP_CHANGE_ALL, .soft = block };
	int fd = open(RFKILL_DEV, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "tantraos-settingsd: %s: %s\n", RFKILL_DEV, strerror(errno));
		return;
	}
	if (write(fd, &ev, RFKILL_EVENT_SIZE_V1) != RFKILL_EVENT_SIZE_V1)
		fprintf(stderr, "tantraos-settingsd: rfkill %s: %s\n", rfkill_name(type), strerror(errno));
	else if (strcmp(rfkill_name(type), "other"))
		fprintf(stderr, "tantraos-settingsd: rfkill %s %s\n", rfkill_name(type),
			block ? "blocked" : "unblocked");
	close(fd);
}

/* Each radio type is set on its own: switching "all" off and then some back
 * on would flash radios on and look like changes made outside settings. */
static void apply_radios(void)
{
	for (uint8_t t = RFKILL_TYPE_ALL + 1; t < NUM_RFKILL_TYPES; t++)
		rfkill_set(t, t == RFKILL_TYPE_WLAN ? !qs.wifi
			      : t == RFKILL_TYPE_BLUETOOTH ? !qs.bluetooth : qs.flight);
}

/* The device's own limit for a backlight, from BACKLIGHT_CONF lines
 * "NAME MAX" (# starts a comment), or 0. Some panels go above what is meant
 * for everyday use (Samsung's outdoor boost): 100 % is then MAX. */
static long backlight_cap(const char *name)
{
	FILE *f = fopen(BACKLIGHT_CONF, "re");
	char line[128], n[64];
	long cap = 0, v;
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
		if (line[0] != '#' && sscanf(line, "%63s %ld", n, &v) == 2 && !strcmp(n, name) && v > 0)
			cap = v;
	fclose(f);
	return cap;
}

static void apply_brightness(void)
{
	DIR *d = opendir(BACKLIGHT);
	struct dirent *e;
	if (!d)
		return;
	while ((e = readdir(d))) {
		char p[512];
		long max = 0;
		FILE *f;
		if (e->d_name[0] == '.')
			continue;
		snprintf(p, sizeof(p), BACKLIGHT "/%s/max_brightness", e->d_name);
		if (!(f = fopen(p, "re")))
			continue;
		if (fscanf(f, "%ld", &max) != 1)
			max = 0;
		fclose(f);
		if (max <= 0)
			continue;
		long cap = backlight_cap(e->d_name);
		if (cap > 0 && cap < max)
			max = cap;
		long v = (max * qs.brightness + 50) / 100;
		if (v < 1)
			v = 1; /* never fully dark: the user could not see to turn it up */
		snprintf(p, sizeof(p), BACKLIGHT "/%s/brightness", e->d_name);
		if ((f = fopen(p, "we"))) {
			fprintf(f, "%ld\n", v);
			fclose(f);
		}
	}
	closedir(d);
}

/* ---------- D-Bus ---------- */

static void changed(const char *a, const char *b, const char *c)
{
	sd_bus_emit_properties_changed(bus, PATH, IFACE, a, b, c, NULL);
	save_later();
}

static int set_bool(sd_bus *b, const char *path, const char *iface, const char *prop,
		    sd_bus_message *value, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)userdata; (void)err;
	int v, r;
	if ((r = sd_bus_message_read(value, "b", &v)) < 0)
		return r;
	bool on = v != 0;
	if (!strcmp(prop, "FlightMode")) {
		if (on == qs.flight)
			return 0;
		qs.flight = on;
		if (on) {
			qs.wifi_before_flight = qs.wifi;
			qs.bt_before_flight = qs.bluetooth;
			qs.wifi = qs.bluetooth = false;
		} else {
			qs.wifi = qs.wifi_before_flight;
			qs.bluetooth = qs.bt_before_flight;
		}
		apply_radios();
		fprintf(stderr, "tantraos-settingsd: flight mode %s\n", on ? "on" : "off");
		changed("FlightMode", "WiFi", "Bluetooth");
		return 0;
	}
	bool *field = !strcmp(prop, "WiFi") ? &qs.wifi
		    : !strcmp(prop, "Bluetooth") ? &qs.bluetooth
		    : !strcmp(prop, "MobileData") ? &qs.mobile_data
		    : !strcmp(prop, "RotationLock") ? &qs.rotation_lock
		    : !strcmp(prop, "DoNotDisturb") ? &qs.dnd
		    : !strcmp(prop, "GestureNavigation") ? &qs.gestures : NULL;
	if (!field)
		return -EINVAL;
	if (*field == on)
		return 0;
	*field = on;
	if (field == &qs.wifi)
		rfkill_set(RFKILL_TYPE_WLAN, !on);
	else if (field == &qs.bluetooth)
		rfkill_set(RFKILL_TYPE_BLUETOOTH, !on);
	else
		fprintf(stderr, "tantraos-settingsd: %s %s\n", prop, on ? "on" : "off");
	changed(prop, NULL, NULL);
	return 0;
}

static int get_bool(sd_bus *b, const char *path, const char *iface, const char *prop,
		    sd_bus_message *reply, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)err;
	return sd_bus_message_append(reply, "b", *(bool *)userdata);
}

static int set_brightness(sd_bus *b, const char *path, const char *iface, const char *prop,
			  sd_bus_message *value, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)userdata;
	uint32_t v;
	int r;
	if ((r = sd_bus_message_read(value, "u", &v)) < 0)
		return r;
	if (v < 1 || v > 100)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Brightness must be 1..100");
	if (v == qs.brightness)
		return 0;
	qs.brightness = v;
	apply_brightness();
	changed("Brightness", NULL, NULL);
	return 0;
}

static int set_volume(sd_bus *b, const char *path, const char *iface, const char *prop,
		      sd_bus_message *value, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)userdata;
	uint32_t v;
	int r;
	if ((r = sd_bus_message_read(value, "u", &v)) < 0)
		return r;
	if (v > 100)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Volume must be 0..100");
	if (v == qs.volume)
		return 0;
	qs.volume = v;
	volume_apply(event, v);
	changed("Volume", NULL, NULL);
	return 0;
}

static int get_keyboards(sd_bus *b, const char *path, const char *iface, const char *prop,
			 sd_bus_message *reply, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)userdata; (void)err;
	return sd_bus_message_append(reply, "s", qs.keyboards);
}

static int set_keyboards(sd_bus *b, const char *path, const char *iface, const char *prop,
			 sd_bus_message *value, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)userdata;
	const char *v;
	int r;
	if ((r = sd_bus_message_read(value, "s", &v)) < 0)
		return r;
	if (!keyboards_ok(v))
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Keyboards must be ids like \"hi,te\"");
	if (!strcmp(v, qs.keyboards))
		return 0;
	strcpy(qs.keyboards, v);
	changed("Keyboards", NULL, NULL);
	return 0;
}

#define QS_BOOL(name, field) \
	SD_BUS_WRITABLE_PROPERTY(name, "b", get_bool, set_bool, offsetof(struct qs, field), \
				 SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED)

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	QS_BOOL("WiFi", wifi),
	QS_BOOL("Bluetooth", bluetooth),
	QS_BOOL("MobileData", mobile_data),
	QS_BOOL("FlightMode", flight),
	QS_BOOL("RotationLock", rotation_lock),
	QS_BOOL("DoNotDisturb", dnd),
	QS_BOOL("GestureNavigation", gestures),
	SD_BUS_WRITABLE_PROPERTY("Brightness", "u", NULL, set_brightness, offsetof(struct qs, brightness),
				 SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_WRITABLE_PROPERTY("Volume", "u", NULL, set_volume, offsetof(struct qs, volume),
				 SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_WRITABLE_PROPERTY("Keyboards", "s", get_keyboards, set_keyboards, 0,
				 SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END,
};

/* ---------- radios changed by something else ---------- */

static int rfkill_cb(sd_event_source *s, int fd, uint32_t revents, void *data)
{
	(void)s; (void)revents; (void)data;
	struct rfkill_event ev;
	ssize_t n;
	while ((n = read(fd, &ev, sizeof(ev))) >= (ssize_t)RFKILL_EVENT_SIZE_V1) {
		/* New radios (ADD) get the per-type state from the kernel; their
		 * first event can show the state from before that was applied. */
		if (ev.op != RFKILL_OP_CHANGE)
			continue;
		bool on = !ev.soft && !ev.hard;
		if (ev.type == RFKILL_TYPE_WLAN && on != qs.wifi) {
			qs.wifi = on;
			fprintf(stderr, "tantraos-settingsd: wlan radio %u turned %s outside settings\n", ev.idx,
				on ? "on" : "off");
			changed("WiFi", NULL, NULL);
		} else if (ev.type == RFKILL_TYPE_BLUETOOTH && on != qs.bluetooth) {
			qs.bluetooth = on;
			fprintf(stderr, "tantraos-settingsd: bluetooth radio %u turned %s outside settings\n", ev.idx,
				on ? "on" : "off");
			changed("Bluetooth", NULL, NULL);
		}
	}
	return 0;
}

int main(void)
{
	int r;
	setvbuf(stderr, NULL, _IOLBF, 0);
	load();
	if ((r = sd_event_default(&event)) < 0)
		goto fail;
	/* stop cleanly on SIGTERM so a pending save is written */
	sigset_t ss;
	sigemptyset(&ss);
	sigaddset(&ss, SIGTERM);
	sigaddset(&ss, SIGINT);
	sigprocmask(SIG_BLOCK, &ss, NULL);
	sd_event_add_signal(event, NULL, SIGTERM, NULL, NULL);
	sd_event_add_signal(event, NULL, SIGINT, NULL, NULL);
	if ((r = sd_bus_open_system(&bus)) < 0)
		goto fail;
	/* Apply before taking the name, so nobody sees settings that are not in
	 * effect yet. New radios pick up the per-type state from the kernel. */
	apply_radios();
	apply_brightness();
	volume_apply(event, qs.volume);
	/* Radio events: CHANGE events tell of radios switched by something else. */
	int rfd = open(RFKILL_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (rfd >= 0)
		sd_event_add_io(event, NULL, rfd, EPOLLIN, rfkill_cb, NULL);
	if ((r = sd_bus_add_object_vtable(bus, NULL, PATH, IFACE, vtable, &qs)) < 0)
		goto fail;
	if ((r = vpn_init(bus, event)) < 0)
		goto fail;
	if ((r = time_init(bus, event)) < 0)
		goto fail;
	if ((r = sd_bus_request_name(bus, "org.tantraos.Settings", 0)) < 0)
		goto fail;
	if ((r = sd_bus_attach_event(bus, event, 0)) < 0)
		goto fail;
	fprintf(stderr, "tantraos-settingsd ready: wifi=%d bluetooth=%d flight=%d brightness=%u\n",
		qs.wifi, qs.bluetooth, qs.flight, qs.brightness);
	r = sd_event_loop(event);
	vpn_stop();
	if (save_timer && sd_event_source_get_enabled(save_timer, NULL) > 0)
		save_now();
fail:
	if (r < 0)
		fprintf(stderr, "tantraos-settingsd: %s\n", strerror(-r));
	return r < 0 ? 1 : 0;
}
