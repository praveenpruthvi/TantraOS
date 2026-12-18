/*
 * tantraos-powerd: TantraOS power service (system bus).
 *
 * Watches the battery and the chargers in /sys/class/power_supply (uevents,
 * and a re-read every minute for gauges that do not send them) and:
 *
 *   bus name  org.tantraos.Power
 *   object    /org/tantraos/Power
 *   interface org.tantraos.Power1   (read-only properties, PropertiesChanged)
 *     Level i     battery charge 0..100, -1 when there is no battery
 *     State s     "charging", "full", "discharging", "not-charging" or "none"
 *     Plugged b   a charger is connected (a supply that is not the battery
 *                 is online, or the battery says it is charging or full)
 *     PowerOff()  turn the phone off  } the power menu (long press of the
 *     Reboot()    restart it          } power key); only root and the home
 *                                       screen, /usr/bin/tantraos-home, may
 *                                       call them
 *
 *   - warns at 15 % and again at 5 % (a notification on the TantraOS session
 *     bus; it is closed when a charger is plugged in);
 *   - turns the phone off cleanly when the battery reports 0 % and no charger
 *     is connected, after a 10 s notice, instead of letting it die.
 *
 * Suspend, as Android's suspend service does it (no kernel autosleep: the
 * phone's 4.14 kernel lacks it): a thread reads /sys/power/wakeup_count,
 * which blocks while any wakelock is held, writes it back and writes "mem"
 * to /sys/power/state. Wakelocks it holds itself in /sys/power/wake_lock:
 *   tantraos-screen   while the screen is on. The shell, which is not root,
 *                     writes "on" or "off" to /run/tantraos-power/screen;
 *   tantraos-boot     at start, until the shell reports the screen (120 s
 *                     at most);
 *   tantraos-plugged  while a charger is connected, if stay-awake-plugged.
 * After each resume it stays up for a few seconds, so the shell can turn the
 * screen on (and take its wakelock) when the power key woke the phone.
 * /etc/tantraos/power.conf: "suspend = yes|no", "stay-awake-plugged =
 * yes|no"; TANTRAOS_POWERD_SUSPEND and TANTRAOS_POWERD_RESUME_GRACE_S
 * override, for tests.
 *
 * With --charger it runs alone in tantraos-charger.target, the boot a
 * phone's bootloader makes when a charger is plugged into a phone that is
 * off: holding the power key for a second starts the phone normally (a
 * reboot), and unplugging the charger turns the phone off again.
 *
 * Commands, overridable for tests (the service's environment):
 *   TANTRAOS_POWERD_POWEROFF   default "systemctl poweroff"
 *   TANTRAOS_POWERD_REBOOT     default "systemctl reboot"
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-device.h>
#include <systemd/sd-event.h>

#define PS "/sys/class/power_supply"
#define PATH "/org/tantraos/Power"
#define IFACE "org.tantraos.Power1"
#define SESSION_BUS "unix:path=/run/tantraos-bus/bus"

#define LOW 15
#define VERY_LOW 5
#define EMPTY_NOTICE_US (10 * 1000000ULL)
#define REREAD_US (60 * 1000000ULL)
#define LONG_PRESS_US (1000000ULL)
#define UNPLUG_US (3 * 1000000ULL)

static sd_event *event;
static sd_bus *bus;
static bool charger_mode;

static void suspend_plugged(void);

static struct {
	int level;
	char state[32];
	bool plugged;
} bat = { -1, "none", false };

/* ---------- reading the supplies ---------- */

static bool read_line(const char *dir, const char *name, const char *attr, char *buf, size_t len)
{
	char p[PATH_MAX];
	snprintf(p, sizeof(p), "%s/%s/%s", dir, name, attr);
	FILE *f = fopen(p, "re");
	if (!f)
		return false;
	bool ok = fgets(buf, (int)len, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = '\0';
	return ok;
}

static void lower(char *s)
{
	for (; *s; s++) {
		if (*s >= 'A' && *s <= 'Z')
			*s += 'a' - 'A';
		else if (*s == ' ')
			*s = '-';
	}
}

/* Reads the battery and chargers into `bat`; returns whether anything changed. */
static bool read_supplies(void)
{
	int level = -1;
	char state[32] = "none";
	bool plugged = false, have_bat = false;
	DIR *d = opendir(PS);
	struct dirent *e;

	while (d && (e = readdir(d))) {
		char type[32], v[32];
		if (e->d_name[0] == '.' || !read_line(PS, e->d_name, "type", type, sizeof(type)))
			continue;
		if (!strcmp(type, "Battery")) {
			if (have_bat) /* the first battery is the phone's */
				continue;
			if (read_line(PS, e->d_name, "present", v, sizeof(v)) && !strcmp(v, "0"))
				continue;
			have_bat = true;
			if (read_line(PS, e->d_name, "capacity", v, sizeof(v)))
				level = atoi(v) < 0 ? 0 : atoi(v) > 100 ? 100 : atoi(v);
			if (read_line(PS, e->d_name, "status", v, sizeof(v))) {
				lower(v);
				if (!strcmp(v, "unknown"))
					strcpy(v, "discharging");
				snprintf(state, sizeof(state), "%s", v);
			}
			if (!strcmp(state, "charging") || !strcmp(state, "full"))
				plugged = true;
		} else if (read_line(PS, e->d_name, "online", v, sizeof(v)) && !strcmp(v, "1")) {
			plugged = true; /* Mains, USB, Wireless, ... */
		}
	}
	if (d)
		closedir(d);
	if (!have_bat)
		strcpy(state, "none");

	bool changed = level != bat.level || strcmp(state, bat.state) || plugged != bat.plugged;
	bat.level = level;
	strcpy(bat.state, state);
	bat.plugged = plugged;
	return changed;
}

/* ---------- commands and notifications ---------- */

static void run(const char *env, const char *def)
{
	const char *cmd = getenv(env);
	if (!cmd || !*cmd)
		cmd = def;
	fprintf(stderr, "tantraos-powerd: running %s\n", cmd);
	pid_t pid = fork();
	if (pid == 0) {
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

static uint32_t notif_id;

static sd_bus *session(void)
{
	sd_bus *b = NULL;
	if (sd_bus_new(&b) < 0)
		return NULL;
	if (sd_bus_set_address(b, SESSION_BUS) < 0 || sd_bus_set_bus_client(b, 1) < 0 ||
	    sd_bus_start(b) < 0) {
		sd_bus_unref(b);
		return NULL;
	}
	return b;
}

static void notify(bool critical, const char *summary, const char *body)
{
	sd_bus *b = session();
	sd_bus_message *reply = NULL;
	sd_bus_error err = SD_BUS_ERROR_NULL;

	fprintf(stderr, "tantraos-powerd: notification: %s: %s\n", summary, body);
	if (!b)
		return;
	if (sd_bus_call_method(b, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "Notify", &err, &reply, "susssasa{sv}i",
			       "Battery", notif_id, "", summary, body, 0, 1, "urgency", "y",
			       (uint8_t)(critical ? 2 : 1), -1) >= 0)
		sd_bus_message_read(reply, "u", &notif_id);
	else
		fprintf(stderr, "tantraos-powerd: notify: %s\n", err.message ? err.message : "failed");
	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	sd_bus_flush_close_unref(b);
}

static void notify_close(void)
{
	if (!notif_id)
		return;
	sd_bus *b = session();
	if (b) {
		sd_bus_call_method(b, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
				   "org.freedesktop.Notifications", "CloseNotification", NULL, NULL, "u",
				   notif_id);
		sd_bus_flush_close_unref(b);
	}
	notif_id = 0;
}

/* ---------- policy ---------- */

static sd_event_source *empty_timer, *unplug_timer, *press_timer;
static bool warned_low, warned_very_low;
static void update(void);

static int empty_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)s; (void)usec; (void)data;
	update();
	if (bat.level == 0 && !bat.plugged) {
		fprintf(stderr, "tantraos-powerd: battery empty, turning off\n");
		run("TANTRAOS_POWERD_POWEROFF", "systemctl poweroff");
	} else {
		fprintf(stderr, "tantraos-powerd: battery no longer empty (%d %%, %s), staying on\n",
			bat.level, bat.state);
	}
	return 0;
}

static int unplug_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)s; (void)usec; (void)data;
	update();
	if (!bat.plugged) {
		fprintf(stderr, "tantraos-powerd: charger removed in charger mode, turning off\n");
		run("TANTRAOS_POWERD_POWEROFF", "systemctl poweroff");
	}
	return 0;
}

static void set_timer(sd_event_source **src, uint64_t after, sd_event_time_handler_t cb)
{
	uint64_t now;
	sd_event_now(event, CLOCK_MONOTONIC, &now);
	if (*src) {
		sd_event_source_set_time(*src, now + after);
		sd_event_source_set_enabled(*src, SD_EVENT_ONESHOT);
	} else {
		sd_event_add_time(event, src, CLOCK_MONOTONIC, now + after, 0, cb, NULL);
	}
}

static void cancel_timer(sd_event_source *src)
{
	if (src)
		sd_event_source_set_enabled(src, SD_EVENT_OFF);
}

static bool timer_armed(sd_event_source *src)
{
	int on = SD_EVENT_OFF;
	return src && sd_event_source_get_enabled(src, &on) >= 0 && on != SD_EVENT_OFF;
}

static void policy(void)
{
	if (charger_mode) {
		if (bat.plugged)
			cancel_timer(unplug_timer);
		else if (!timer_armed(unplug_timer))
			set_timer(&unplug_timer, UNPLUG_US, unplug_cb);
		return;
	}
	if (bat.level < 0)
		return;
	if (bat.plugged) {
		warned_low = warned_very_low = false;
		cancel_timer(empty_timer);
		notify_close();
		return;
	}
	if (bat.level == 0) {
		if (!timer_armed(empty_timer)) {
			notify(true, "Battery empty", "The phone will turn off in 10 seconds. Plug in the charger.");
			set_timer(&empty_timer, EMPTY_NOTICE_US, empty_cb);
		}
		return;
	}
	cancel_timer(empty_timer);
	if (bat.level > LOW + 2)
		warned_low = false;
	if (bat.level > VERY_LOW + 2)
		warned_very_low = false;
	char body[96];
	if (bat.level <= VERY_LOW && !warned_very_low) {
		warned_very_low = warned_low = true;
		snprintf(body, sizeof(body), "%d %% left. Plug in the charger now.", bat.level);
		notify(true, "Battery very low", body);
	} else if (bat.level <= LOW && !warned_low) {
		warned_low = true;
		snprintf(body, sizeof(body), "%d %% left. Plug in the charger soon.", bat.level);
		notify(false, "Battery low", body);
	}
}

/* ---------- D-Bus ---------- */

static int get_level(sd_bus *b, const char *path, const char *iface, const char *prop,
		     sd_bus_message *reply, void *data, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)data; (void)err;
	return sd_bus_message_append(reply, "i", bat.level);
}

static int get_state(sd_bus *b, const char *path, const char *iface, const char *prop,
		     sd_bus_message *reply, void *data, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)data; (void)err;
	return sd_bus_message_append(reply, "s", bat.state);
}

static int get_plugged(sd_bus *b, const char *path, const char *iface, const char *prop,
		       sd_bus_message *reply, void *data, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)data; (void)err;
	return sd_bus_message_append(reply, "b", (int)bat.plugged);
}

/* Who may turn the phone off or restart it: root, and the home screen,
 * which shows the power menu. Settings and apps go through it. */
#define HOME_EXE "/usr/bin/tantraos-home"

static bool caller_allowed(sd_bus_message *m)
{
	sd_bus_creds *c = NULL;
	uid_t euid;
	pid_t pid;
	bool ok = false;

	if (sd_bus_query_sender_creds(m, SD_BUS_CREDS_EUID | SD_BUS_CREDS_PID, &c) < 0)
		return false;
	if (sd_bus_creds_get_euid(c, &euid) >= 0 && euid == 0)
		ok = true;
	else if (sd_bus_creds_get_pid(c, &pid) >= 0) {
		char link[64], exe[PATH_MAX];
		snprintf(link, sizeof(link), "/proc/%d/exe", (int)pid);
		ssize_t n = readlink(link, exe, sizeof(exe) - 1);
		if (n > 0) {
			exe[n] = 0;
			ok = !strcmp(exe, HOME_EXE);
		}
	}
	sd_bus_creds_unref(c);
	return ok;
}

/* Runs after the reply has gone out. */
static int shutdown_cb(sd_event_source *s, void *data)
{
	bool reboot = data != NULL;
	(void)s; /* a one-shot floating source: the event loop frees it */
	if (reboot)
		run("TANTRAOS_POWERD_REBOOT", "systemctl reboot");
	else
		run("TANTRAOS_POWERD_POWEROFF", "systemctl poweroff");
	return 0;
}

static int method_shutdown(sd_bus_message *m, void *data, sd_bus_error *err)
{
	bool reboot = !strcmp(sd_bus_message_get_member(m), "Reboot");
	(void)data;
	if (!caller_allowed(m))
		return sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED,
					"only the home screen may turn the phone off or restart it");
	fprintf(stderr, "tantraos-powerd: %s asked for by the power menu\n", reboot ? "restart" : "power off");
	sd_event_add_defer(sd_bus_get_event(sd_bus_message_get_bus(m)), NULL, shutdown_cb,
			   reboot ? (void *)1 : NULL);
	return sd_bus_reply_method_return(m, NULL);
}

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_PROPERTY("Level", "i", get_level, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
	SD_BUS_PROPERTY("State", "s", get_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
	SD_BUS_PROPERTY("Plugged", "b", get_plugged, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
	SD_BUS_METHOD("PowerOff", "", "", method_shutdown, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Reboot", "", "", method_shutdown, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END,
};

/* Re-reads the supplies and tells the bus about any change. */
static void update(void)
{
	if (read_supplies()) {
		fprintf(stderr, "tantraos-powerd: battery %d %% %s, charger %s\n", bat.level, bat.state,
			bat.plugged ? "connected" : "not connected");
		if (bus)
			sd_bus_emit_properties_changed(bus, PATH, IFACE, "Level", "State", "Plugged", NULL);
	}
}

static void refresh(void)
{
	update();
	policy();
	suspend_plugged();
}

/* ---------- suspend ---------- */

#define POWER_DIR "/run/tantraos-power"
#define SCREEN_FILE "screen"
#define POWER_CONF "/etc/tantraos/power.conf"
#define BOOT_LOCK_NS 120000000000LL

static struct {
	bool enabled;            /* suspend when nothing holds a wakelock */
	bool stay_awake_plugged; /* hold a wakelock while a charger is connected */
	double grace_s;          /* awake after each resume */
	int screen;              /* -1 unknown, 0 off, 1 on */
	bool boot_lock, plugged_lock;
	char state[16];          /* what to write to /sys/power/state */
} SP = { .grace_s = 3, .screen = -1 };

static bool yes(const char *v)
{
	return !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "on");
}

static void write_sys(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0 || write(fd, text, strlen(text)) < 0)
		fprintf(stderr, "tantraos-powerd: %s: %s\n", path, strerror(errno));
	if (fd >= 0)
		close(fd);
}

/* Takes (timeout_ns 0: until released) or releases a wakelock. */
static void wakelock(const char *name, bool hold, long long timeout_ns)
{
	char buf[96];
	if (hold && timeout_ns > 0)
		snprintf(buf, sizeof(buf), "%s %lld", name, timeout_ns);
	else
		snprintf(buf, sizeof(buf), "%s", name);
	if (access("/sys/power/wake_lock", W_OK) < 0)
		return; /* kernel without CONFIG_PM_WAKELOCKS */
	write_sys(hold ? "/sys/power/wake_lock" : "/sys/power/wake_unlock", buf);
}

static void read_power_conf(void)
{
	char line[256];
	FILE *f = fopen(POWER_CONF, "re");
	SP.enabled = true;
	while (f && fgets(line, sizeof(line), f)) {
		char k[64], v[64];
		if (line[0] == '#' || sscanf(line, " %63[^= ] = %63s", k, v) != 2)
			continue;
		if (!strcmp(k, "suspend"))
			SP.enabled = yes(v);
		else if (!strcmp(k, "stay-awake-plugged"))
			SP.stay_awake_plugged = yes(v);
	}
	if (f)
		fclose(f);
	const char *e = getenv("TANTRAOS_POWERD_SUSPEND");
	if (e && *e)
		SP.enabled = yes(e);
	e = getenv("TANTRAOS_POWERD_RESUME_GRACE_S");
	if (e && atof(e) > 0)
		SP.grace_s = atof(e);
}

static void suspend_plugged(void)
{
	bool want = SP.stay_awake_plugged && bat.plugged && !charger_mode;
	if (want == SP.plugged_lock)
		return;
	SP.plugged_lock = want;
	wakelock("tantraos-plugged", want, 0);
	fprintf(stderr, "tantraos-powerd: %s awake while plugged in\n", want ? "staying" : "no longer staying");
}

/* The shell reported the screen on or off. */
static void screen_changed(void)
{
	char buf[16] = "";
	FILE *f = fopen(POWER_DIR "/" SCREEN_FILE, "re");
	if (!f)
		return;
	if (!fgets(buf, sizeof(buf), f))
		buf[0] = 0;
	fclose(f);
	int on = !strncmp(buf, "on", 2) ? 1 : !strncmp(buf, "off", 3) ? 0 : -1;
	if (on < 0 || on == SP.screen)
		return;
	SP.screen = on;
	wakelock("tantraos-screen", on, 0);
	if (SP.boot_lock) { /* the shell is up */
		SP.boot_lock = false;
		wakelock("tantraos-boot", false, 0);
	}
	fprintf(stderr, "tantraos-powerd: screen %s\n", on ? "on" : "off"); /* read by make test */
}

static int inotify_cb(sd_event_source *s, int fd, uint32_t revents, void *data)
{
	(void)s; (void)revents; (void)data;
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	bool changed = false;
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *ev = (struct inotify_event *)p;
			if (ev->len && !strcmp(ev->name, SCREEN_FILE))
				changed = true;
			p += sizeof(*ev) + ev->len;
		}
	if (changed)
		screen_changed();
	return 0;
}

static double clock_s(clockid_t id)
{
	struct timespec ts;
	clock_gettime(id, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* The suspend loop, on its own thread: the wakeup_count read blocks. */
static void *suspend_thread(void *arg)
{
	(void)arg;
	for (;;) {
		char count[32];
		int fd = open("/sys/power/wakeup_count", O_RDONLY | O_CLOEXEC);
		ssize_t n = fd >= 0 ? read(fd, count, sizeof(count) - 1) : -1; /* waits for no wakelocks */
		if (fd >= 0)
			close(fd);
		if (n <= 0) {
			sleep(1);
			continue;
		}
		count[n] = 0;
		fd = open("/sys/power/wakeup_count", O_WRONLY | O_CLOEXEC);
		bool ok = fd >= 0 && write(fd, count, strlen(count)) > 0; /* fails if a wakeup came in */
		if (fd >= 0)
			close(fd);
		if (!ok)
			continue;
		fprintf(stderr, "tantraos-powerd: suspending (%s)\n", SP.state);
		double mono = clock_s(CLOCK_MONOTONIC), boot = clock_s(CLOCK_BOOTTIME);
		fd = open("/sys/power/state", O_WRONLY | O_CLOEXEC);
		ok = fd >= 0 && write(fd, SP.state, strlen(SP.state)) > 0; /* returns on resume */
		int err = errno;
		if (fd >= 0)
			close(fd);
		/* the monotonic clock stops while asleep; boot time does not */
		double total = clock_s(CLOCK_BOOTTIME) - boot;
		double slept = total - (clock_s(CLOCK_MONOTONIC) - mono);
		if (ok) /* read by make test */
			fprintf(stderr, "tantraos-powerd: resumed after %.1f s (%.1f s asleep)\n", total,
				slept > 0 ? slept : 0);
		else
			fprintf(stderr, "tantraos-powerd: suspend failed: %s\n", strerror(err));
		/* the power key may have woken us: give the shell time to turn
		 * the screen on and take its wakelock */
		usleep((useconds_t)(SP.grace_s * 1e6));
	}
	return NULL;
}

static void suspend_init(void)
{
	char states[64] = "";
	read_power_conf();
	FILE *f = fopen("/sys/power/state", "re");
	if (f) {
		if (!fgets(states, sizeof(states), f))
			states[0] = 0;
		fclose(f);
	}
	snprintf(SP.state, sizeof(SP.state), "%s", strstr(states, "mem") ? "mem" : "freeze");

	/* the shell reports the screen through a file in this directory */
	int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (ifd >= 0 && inotify_add_watch(ifd, POWER_DIR, IN_CLOSE_WRITE | IN_MOVED_TO) >= 0)
		sd_event_add_io(event, NULL, ifd, EPOLLIN, inotify_cb, NULL);
	else
		fprintf(stderr, "tantraos-powerd: cannot watch %s: %s\n", POWER_DIR, strerror(errno));
	SP.boot_lock = true;
	wakelock("tantraos-boot", true, BOOT_LOCK_NS);
	screen_changed();
	suspend_plugged();

	if (!SP.enabled || access("/sys/power/wakeup_count", W_OK) < 0) {
		fprintf(stderr, "tantraos-powerd: suspend off\n");
		return;
	}
	pthread_t t;
	if (pthread_create(&t, NULL, suspend_thread, NULL) == 0)
		pthread_detach(t);
	fprintf(stderr, "tantraos-powerd: suspend on (%s when nothing holds a wakelock%s)\n", SP.state,
		SP.stay_awake_plugged ? ", not while plugged in" : "");
}

static int uevent_cb(sd_device_monitor *m, sd_device *dev, void *data)
{
	(void)m; (void)dev; (void)data;
	refresh();
	return 0;
}

static int reread_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)data;
	refresh();
	sd_event_source_set_time(s, usec + REREAD_US);
	return 0;
}

/* ---------- charger mode: the power key ---------- */

static int press_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)s; (void)usec; (void)data;
	fprintf(stderr, "tantraos-powerd: power key held, starting the phone\n");
	run("TANTRAOS_POWERD_REBOOT", "systemctl reboot");
	return 0;
}

static int key_cb(sd_event_source *s, int fd, uint32_t revents, void *data)
{
	(void)s; (void)revents; (void)data;
	struct input_event ev[16];
	ssize_t n;
	while ((n = read(fd, ev, sizeof(ev))) > 0) {
		for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++) {
			if (ev[i].type != EV_KEY || ev[i].code != KEY_POWER)
				continue;
			if (ev[i].value == 1)
				set_timer(&press_timer, LONG_PRESS_US, press_cb);
			else if (ev[i].value == 0)
				cancel_timer(press_timer);
		}
	}
	if (n == 0 || (n < 0 && errno != EAGAIN))
		sd_event_source_disable_unref(s); /* device gone */
	return 0;
}

static int watch_power_keys(void)
{
	int found = 0;
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (strncmp(e->d_name, "event", 5))
			continue;
		char p[PATH_MAX];
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		unsigned long keys[KEY_MAX / (8 * sizeof(long)) + 1] = { 0 };
		if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0 &&
		    (keys[KEY_POWER / (8 * sizeof(long))] >> (KEY_POWER % (8 * sizeof(long)))) & 1) {
			sd_event_source *src;
			if (sd_event_add_io(event, &src, fd, EPOLLIN, key_cb, NULL) >= 0) {
				sd_event_source_set_io_fd_own(src, 1);
				sd_event_source_set_floating(src, 1);
				sd_event_source_unref(src);
				fprintf(stderr, "tantraos-powerd: power key on %s\n", p);
				found++;
				continue;
			}
		}
		close(fd);
	}
	if (d)
		closedir(d);
	return found;
}

/* ---------- main ---------- */

int main(int argc, char **argv)
{
	int r;
	sd_device_monitor *mon = NULL;

	setvbuf(stderr, NULL, _IOLBF, 0);
	if (argc > 1 && !strcmp(argv[1], "--charger"))
		charger_mode = true;
	else if (argc > 1) {
		fprintf(stderr, "usage: tantraos-powerd [--charger]\n");
		return 2;
	}

	if ((r = sd_event_default(&event)) < 0)
		goto fail;
	sigset_t ss;
	sigemptyset(&ss);
	sigaddset(&ss, SIGTERM);
	sigaddset(&ss, SIGINT);
	sigprocmask(SIG_BLOCK, &ss, NULL);
	sd_event_add_signal(event, NULL, SIGTERM, NULL, NULL);
	sd_event_add_signal(event, NULL, SIGINT, NULL, NULL);

	read_supplies();
	if ((r = sd_device_monitor_new(&mon)) < 0 ||
	    (r = sd_device_monitor_filter_add_match_subsystem_devtype(mon, "power_supply", NULL)) < 0 ||
	    (r = sd_device_monitor_attach_event(mon, event)) < 0 ||
	    (r = sd_device_monitor_start(mon, uevent_cb, NULL)) < 0)
		goto fail;
	uint64_t now;
	sd_event_now(event, CLOCK_MONOTONIC, &now);
	sd_event_add_time(event, NULL, CLOCK_MONOTONIC, now + REREAD_US, 0, reread_cb, NULL);

	if (charger_mode) {
		if (!watch_power_keys())
			fprintf(stderr, "tantraos-powerd: no power key found\n");
	} else {
		if ((r = sd_bus_open_system(&bus)) < 0 ||
		    (r = sd_bus_add_object_vtable(bus, NULL, PATH, IFACE, vtable, NULL)) < 0 ||
		    (r = sd_bus_request_name(bus, "org.tantraos.Power", 0)) < 0 ||
		    (r = sd_bus_attach_event(bus, event, 0)) < 0)
			goto fail;
	}
	if (!charger_mode)
		suspend_init();
	fprintf(stderr, "tantraos-powerd ready%s: battery %d %% %s, charger %s\n",
		charger_mode ? " (charger mode)" : "", bat.level, bat.state,
		bat.plugged ? "connected" : "not connected");
	policy();
	r = sd_event_loop(event);
fail:
	if (r < 0)
		fprintf(stderr, "tantraos-powerd: %s\n", strerror(-r));
	sd_device_monitor_unref(mon);
	sd_bus_flush_close_unref(bus);
	return r < 0 ? 1 : 0;
}
