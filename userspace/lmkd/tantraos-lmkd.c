/*
 * tantraos-lmkd: low memory killer for TantraOS (M2.3).
 *
 * When memory runs short, background apps are ended in a sensible order
 * before the phone stalls or the kernel's OOM killer picks something
 * important:
 *
 *   1. cached apps, least recently used first,
 *   2. then background apps, least recently used first,
 *   never the foreground app, the shell or a system service.
 *
 * Only apps the home screen started are candidates: each runs in its own
 * scope under apps.slice, and tantraos-home publishes their states
 * (org.tantraos.Apps1 on the system bus). The list is cached and refreshed
 * on its Changed signal, so nothing waits on D-Bus while memory is short.
 * An app is ended as a whole with cgroup.kill.
 *
 * Pressure comes from PSI triggers on /proc/pressure/memory:
 *   some: tasks stalled on memory for SOME_US within each WINDOW_US
 *   full: all tasks stalled for FULL_US within each WINDOW_US
 * (Thresholds scale with RAM: the memory profile sets them.)
 * A "some" event kills only if MemAvailable is below LOW_AVAIL_PCT of RAM
 * (a stall alone can be page cache churn); a "full" event always kills.
 * While pressure is recent, MemAvailable is also checked every POLL_MS and
 * an app is ended below CRIT_AVAIL_PCT, in case memory is used up faster
 * than one PSI window. After a kill, nothing more is killed until the app's
 * cgroup is empty (its memory is free; at most EXIT_WAIT_MS) and COOLDOWN_MS
 * have passed, so the memory it frees is counted before deciding on another.
 *
 * Every kill is logged (stderr, so the journal).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>

#define PSI_PATH "/proc/pressure/memory"
#define WINDOW_US 1000000
#define SOME_US 70000
#define FULL_US 100000
/* From the memory profile (tantraos-memory-generator, by RAM size); 2 GB defaults */
static int LOW_AVAIL_PCT = 20;
static int CRIT_AVAIL_PCT = 6;
#define POLL_MS 250
#define RECENT_S 10.0
#define COOLDOWN_MS 500
#define EXIT_WAIT_MS 3000
#define CGROUP_APPS "/sys/fs/cgroup/apps.slice"
#define APPS_NAME "org.tantraos.Apps"
#define APPS_PATH "/org/tantraos/Apps"
#define APPS_IFACE "org.tantraos.Apps1"
#define MAX_APPS 64

struct app {
	char app_id[128];
	char unit[200];
	char state[16];
	uint64_t last_used; /* CLOCK_MONOTONIC usec */
	int gone;           /* killed here; the next list from tantraos-home drops it */
};

static struct app apps[MAX_APPS];
static int napps;
static sd_bus *bus;
static unsigned kills;
static char exiting[200]; /* scope of the last app killed, until it is empty */
static double exiting_until;

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static long meminfo_kb(const char *key)
{
	char line[128];
	size_t kl = strlen(key);
	long v = -1;
	FILE *f = fopen("/proc/meminfo", "re");
	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, key, kl) && line[kl] == ':') {
			v = strtol(line + kl + 1, NULL, 10);
			break;
		}
	if (f)
		fclose(f);
	return v;
}

static long avail_pct(long *avail_mb)
{
	long total = meminfo_kb("MemTotal"), avail = meminfo_kb("MemAvailable");
	*avail_mb = avail / 1024;
	return total > 0 ? avail * 100 / total : 100;
}

static long cgroup_mb(const char *unit)
{
	char path[300];
	long long bytes = -1;
	snprintf(path, sizeof(path), CGROUP_APPS "/%s/memory.current", unit);
	FILE *f = fopen(path, "re");
	if (f && fscanf(f, "%lld", &bytes) != 1)
		bytes = -1;
	if (f)
		fclose(f);
	return bytes < 0 ? -1 : (long)(bytes >> 20);
}

/* The running apps and their states, from tantraos-home. */
static void refresh(void)
{
	sd_bus_message *reply = NULL;
	sd_bus_error err = SD_BUS_ERROR_NULL;
	const char *id, *unit, *state;
	uint32_t pid;
	uint64_t last;

	int r = sd_bus_call_method(bus, APPS_NAME, APPS_PATH, APPS_IFACE, "List", &err, &reply, "");
	if (r < 0) {
		if (!sd_bus_error_has_name(&err, SD_BUS_ERROR_SERVICE_UNKNOWN) &&
		    !sd_bus_error_has_name(&err, SD_BUS_ERROR_NAME_HAS_NO_OWNER))
			fprintf(stderr, "tantraos-lmkd: cannot list apps: %s\n", err.message ? err.message : strerror(-r));
		napps = 0;
		sd_bus_error_free(&err);
		return;
	}
	napps = 0;
	r = sd_bus_message_enter_container(reply, 'a', "(sssut)");
	while (r >= 0 && (r = sd_bus_message_read(reply, "(sssut)", &id, &unit, &state, &pid, &last)) > 0) {
		if (napps == MAX_APPS)
			continue;
		struct app *a = &apps[napps++];
		snprintf(a->app_id, sizeof(a->app_id), "%s", id);
		snprintf(a->unit, sizeof(a->unit), "%s", unit);
		snprintf(a->state, sizeof(a->state), "%s", state);
		a->last_used = last;
		a->gone = 0;
	}
	sd_bus_message_unref(reply);
}

static int on_changed(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)m; (void)data; (void)err;
	refresh();
	return 0;
}

/* Least recently used app in this state that can be killed, or NULL. */
static struct app *pick(const char *state)
{
	struct app *best = NULL;
	for (int i = 0; i < napps; i++) {
		struct app *a = &apps[i];
		if (a->gone || !a->unit[0] || strcmp(a->state, state))
			continue;
		if (!best || a->last_used < best->last_used)
			best = a;
	}
	return best;
}

/* Ends one app; returns 1 if one was killed. */
static int kill_one(const char *why)
{
	static double last_none;
	struct app *a = pick("cached");
	if (!a)
		a = pick("background");
	long avail_mb;
	long pct = avail_pct(&avail_mb);
	if (!a) {
		if (now_s() - last_none > 10) {
			fprintf(stderr, "tantraos-lmkd: %s, MemAvailable %ld MB (%ld%%): no background app left to end\n",
				why, avail_mb, pct);
			last_none = now_s();
		}
		return 0;
	}
	char path[300];
	snprintf(path, sizeof(path), CGROUP_APPS "/%s/cgroup.kill", a->unit);
	long mb = cgroup_mb(a->unit);
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	int ok = fd >= 0 && write(fd, "1", 1) == 1;
	int e = errno;
	if (fd >= 0)
		close(fd);
	a->gone = 1; /* also if it had already gone: do not try it again */
	if (!ok) {
		fprintf(stderr, "tantraos-lmkd: cannot end %s (%s): %s\n", a->app_id, a->unit, strerror(e));
		return 0;
	}
	kills++;
	snprintf(exiting, sizeof(exiting), "%s", a->unit);
	exiting_until = now_s() + EXIT_WAIT_MS / 1000.0;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	double idle = ((uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000 - a->last_used) / 1e6;
	fprintf(stderr, "tantraos-lmkd: kill %s (%s, unused %.0f s, %ld MB): %s, MemAvailable %ld MB (%ld%%), "
		"kill %u\n", a->app_id, a->state, idle, mb, why, avail_mb, pct, kills);
	return 1;
}

/* 1 while the last killed app still has processes (and memory) */
static int still_exiting(void)
{
	char path[300], line[64];
	int populated = 0;
	if (!exiting[0] || now_s() > exiting_until)
		return 0;
	snprintf(path, sizeof(path), CGROUP_APPS "/%s/cgroup.events", exiting);
	FILE *f = fopen(path, "re");
	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, "populated ", 10))
			populated = atoi(line + 10);
	if (f)
		fclose(f);
	if (!populated)
		exiting[0] = 0;
	return populated;
}

static int psi_trigger(const char *kind, int stall_us)
{
	char t[64];
	int fd = open(PSI_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;
	int n = snprintf(t, sizeof(t), "%s %d %d", kind, stall_us, WINDOW_US);
	if (write(fd, t, n + 1) < 0) {
		fprintf(stderr, "tantraos-lmkd: PSI trigger \"%s\": %s\n", t, strerror(errno));
		close(fd);
		return -1;
	}
	return fd;
}

static int env_pct(const char *name, int def)
{
	const char *v = getenv(name);
	int n = v ? atoi(v) : -1;
	return n > 0 && n < 100 ? n : def;
}

int main(void)
{
	LOW_AVAIL_PCT = env_pct("TANTRAOS_LMKD_LOW_PCT", LOW_AVAIL_PCT);
	CRIT_AVAIL_PCT = env_pct("TANTRAOS_LMKD_CRIT_PCT", CRIT_AVAIL_PCT);
	int some = psi_trigger("some", SOME_US), full = psi_trigger("full", FULL_US);
	if (some < 0 || full < 0) {
		fprintf(stderr, "tantraos-lmkd: no PSI (%s): CONFIG_PSI and root needed\n", PSI_PATH);
		return 1;
	}
	/* Never wait for our own pages to come back from swap while memory is short. */
	if (mlockall(MCL_CURRENT | MCL_FUTURE) < 0)
		fprintf(stderr, "tantraos-lmkd: mlockall: %s\n", strerror(errno));
	signal(SIGPIPE, SIG_IGN);

	int r = sd_bus_open_system(&bus);
	if (r < 0) {
		fprintf(stderr, "tantraos-lmkd: no system bus: %s\n", strerror(-r));
		return 1;
	}
	sd_bus_match_signal(bus, NULL, NULL, APPS_PATH, APPS_IFACE, "Changed", on_changed, NULL);
	/* tantraos-home (re)starting: its apps list starts over */
	sd_bus_add_match(bus, NULL, "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',"
			 "arg0='" APPS_NAME "'", on_changed, NULL);
	refresh();
	fprintf(stderr, "tantraos-lmkd: watching memory: PSI some %d ms / full %d ms per %d ms, "
		"kill below %d%% (some) / %d%% (polled) MemAvailable\n",
		SOME_US / 1000, FULL_US / 1000, WINDOW_US / 1000, LOW_AVAIL_PCT, CRIT_AVAIL_PCT);

	double last_pressure = -1e9, quiet_until = 0;
	for (;;) {
		struct pollfd pfd[3] = { { .fd = some, .events = POLLPRI }, { .fd = full, .events = POLLPRI },
					 { .fd = sd_bus_get_fd(bus), .events = (short)sd_bus_get_events(bus) } };
		int recent = now_s() - last_pressure < RECENT_S;
		r = poll(pfd, 3, recent ? POLL_MS : -1);
		if (r < 0 && errno != EINTR)
			break;
		while (sd_bus_process(bus, NULL) > 0)
			;
		if ((pfd[0].revents | pfd[1].revents) & POLLERR) {
			fprintf(stderr, "tantraos-lmkd: PSI trigger lost\n");
			return 1;
		}
		double now = now_s();
		int is_full = pfd[1].revents & POLLPRI, is_some = pfd[0].revents & POLLPRI;
		if (is_full || is_some)
			last_pressure = now;
		if (now < quiet_until || still_exiting())
			continue;
		long avail_mb, pct = avail_pct(&avail_mb);
		const char *why = NULL;
		if (is_full)
			why = "full memory stall";
		else if (is_some && pct < LOW_AVAIL_PCT)
			why = "memory stall, little available";
		else if (recent && pct < CRIT_AVAIL_PCT)
			why = "available memory critical";
		if (why && kill_one(why))
			quiet_until = now + COOLDOWN_MS / 1000.0;
	}
	return 1;
}
