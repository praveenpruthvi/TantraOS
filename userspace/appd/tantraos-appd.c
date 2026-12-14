/*
 * tantraos-appd: puts the apps the home screen starts into their cgroups (M3.1).
 *
 * tantraos-home runs as the unprivileged user "user". Creating a systemd
 * scope in apps.slice and setting its memory.low are root-only operations of
 * the system manager (there is no polkit), so the home screen asks this
 * service, on the system bus as org.tantraos.AppScopes (interface
 * org.tantraos.AppScopes1):
 *
 *   Start(s app_id, u pid) -> (s unit)
 *       Moves pid into apps.slice/app-<app id>-<pid>.scope. Only for a
 *       process that is the caller's own child, with the caller's uid, so a
 *       client cannot move anyone else's processes.
 *   Protect(s unit, b on)
 *       Sets the scope's MemoryLow to the foreground value of the memory
 *       profile (TANTRAOS_FOREGROUND_LOW_MB) or to 0. Only for a scope this
 *       service made for the same caller.
 *
 * It also keeps the user's permission decisions (M3.5), on
 * /org/tantraos/Permissions, interface org.tantraos.Permissions1:
 *
 *   Get(s app_id) -> a(ss)        (permission, "allow" or "deny") for one app
 *   List() -> a(sss)              (app id, permission, decision) for all
 *   Set(s app_id, s perm, s what) what = "allow", "deny" or "ask" (forget)
 *   signal Changed(s app_id)
 *
 * Permissions: network, user-files, camera, microphone, location, contacts.
 * The decisions are stored in /data/system/permissions/grants, which only
 * root can write and no app sandbox can see. tantraos-home asks the user and
 * applies them when it starts an app (tantraos-app-run); Settings changes
 * them.
 *
 * The bus policy (org.tantraos.AppScopes.conf) lets only root and "user"
 * call it. Everything else about app states stays in tantraos-home.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-event.h>

#define BUS_NAME "org.tantraos.AppScopes"
#define BUS_PATH "/org/tantraos/AppScopes"
#define BUS_IFACE "org.tantraos.AppScopes1"
#define APPS_SLICE "apps.slice"
#define MAX_SCOPES 64
#define PERM_PATH "/org/tantraos/Permissions"
#define PERM_IFACE "org.tantraos.Permissions1"
#define GRANTS_DIR "/data/system/permissions"
#define GRANTS_FILE GRANTS_DIR "/grants"
#define MAX_GRANTS 1024

static const char *const known_perms[] = { "network", "user-files", "camera", "microphone", "location",
					   "contacts", NULL };
struct grant {
	char app[128];
	char perm[16];
	int allow;
};
static struct grant grants[MAX_GRANTS];
static int ngrants;

struct scope {
	char unit[200];
	pid_t owner; /* pid of the process that asked for it */
	uid_t uid;
};
static struct scope scopes[MAX_SCOPES];
static int nscopes;
static uint64_t foreground_low = 128ULL << 20;
static sd_bus *bus;

/* Reads "Key:\t<number>" from /proc/<pid>/status (first number). -1 if absent. */
static long status_field(pid_t pid, const char *key)
{
	char path[64], line[256];
	size_t kl = strlen(key);
	long v = -1;
	snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
	FILE *f = fopen(path, "re");
	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, key, kl) && line[kl] == ':') {
			v = strtol(line + kl + 1, NULL, 10);
			break;
		}
	fclose(f);
	return v;
}

static void scope_name(char *out, size_t n, const char *app_id, pid_t pid)
{
	char id[128];
	size_t i = 0;
	for (; app_id[i] && i < sizeof(id) - 1; i++) {
		char c = app_id[i];
		id[i] = (isalnum((unsigned char)c) || c == ':' || c == '_' || c == '.') ? c : '_';
	}
	id[i] = 0;
	snprintf(out, n, "app-%s-%d.scope", id[0] ? id : "unknown", (int)pid);
}

static int caller(sd_bus_message *m, pid_t *pid, uid_t *uid)
{
	sd_bus_creds *c = NULL;
	int r = sd_bus_query_sender_creds(m, SD_BUS_CREDS_PID | SD_BUS_CREDS_EUID, &c);
	if (r >= 0)
		r = sd_bus_creds_get_pid(c, pid);
	if (r >= 0)
		r = sd_bus_creds_get_euid(c, uid);
	sd_bus_creds_unref(c);
	return r;
}

/* Forgets scopes whose cgroup is gone (the app exited). */
static void prune(void)
{
	for (int i = 0; i < nscopes;) {
		char path[300];
		snprintf(path, sizeof(path), "/sys/fs/cgroup/" APPS_SLICE "/%s", scopes[i].unit);
		if (access(path, F_OK) == 0) {
			i++;
			continue;
		}
		scopes[i] = scopes[--nscopes];
	}
}

static int method_start(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *app_id;
	uint32_t pid;
	pid_t cpid;
	uid_t cuid;
	char unit[200], path[64], buf[512];
	int r;

	if ((r = sd_bus_message_read(m, "su", &app_id, &pid)) < 0)
		return r;
	if ((r = caller(m, &cpid, &cuid)) < 0)
		return sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED, "caller unknown");
	/* only the caller's own child, running as the caller */
	if (pid <= 1 || status_field(pid, "PPid") != cpid || status_field(pid, "Uid") != (long)cuid)
		return sd_bus_error_setf(err, SD_BUS_ERROR_ACCESS_DENIED, "process %u is not a child of the caller", pid);
	prune();
	if (nscopes >= MAX_SCOPES)
		return sd_bus_error_set(err, SD_BUS_ERROR_LIMITS_EXCEEDED, "too many apps");
	scope_name(unit, sizeof(unit), app_id, pid);

	sd_bus_message *call = NULL, *reply = NULL;
	r = sd_bus_message_new_method_call(bus, &call, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
					   "org.freedesktop.systemd1.Manager", "StartTransientUnit");
	if (r >= 0)
		r = sd_bus_message_append(call, "ss", unit, "fail");
	if (r >= 0)
		r = sd_bus_message_open_container(call, 'a', "(sv)");
	if (r >= 0)
		r = sd_bus_message_append(call, "(sv)(sv)(sv)(sv)(sv)", "PIDs", "au", 1, pid, "Slice", "s", APPS_SLICE,
					  "Description", "s", app_id, "CollectMode", "s", "inactive-or-failed",
					  "MemoryAccounting", "b", 1);
	if (r >= 0)
		r = sd_bus_message_close_container(call);
	if (r >= 0)
		r = sd_bus_message_append(call, "a(sa(sv))", 0);
	if (r >= 0)
		r = sd_bus_call(bus, call, 3 * 1000000ULL, err, &reply);
	sd_bus_message_unref(call);
	sd_bus_message_unref(reply);
	if (r < 0)
		return r;
	/* the job moves the process asynchronously: wait (briefly) until it has */
	snprintf(path, sizeof(path), "/proc/%u/cgroup", pid);
	for (int i = 0;; i++) {
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		ssize_t n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
		if (fd >= 0)
			close(fd);
		if (n > 0) {
			buf[n] = 0;
			if (strstr(buf, unit))
				break;
		}
		if (i == 100)
			return sd_bus_error_set(err, SD_BUS_ERROR_TIMEOUT, "process was not moved");
		usleep(5000);
	}
	struct scope *s = &scopes[nscopes++];
	snprintf(s->unit, sizeof(s->unit), "%s", unit);
	s->owner = cpid;
	s->uid = cuid;
	fprintf(stderr, "tantraos-appd: %s for pid %d (uid %d)\n", unit, (int)cpid, (int)cuid);
	return sd_bus_reply_method_return(m, "s", unit);
}

static int method_protect(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *unit;
	int on, r;
	pid_t cpid;
	uid_t cuid;

	if ((r = sd_bus_message_read(m, "sb", &unit, &on)) < 0)
		return r;
	if ((r = caller(m, &cpid, &cuid)) < 0)
		return sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED, "caller unknown");
	struct scope *s = NULL;
	for (int i = 0; i < nscopes; i++)
		if (!strcmp(scopes[i].unit, unit))
			s = &scopes[i];
	if (!s || s->owner != cpid || s->uid != cuid)
		return sd_bus_error_setf(err, SD_BUS_ERROR_ACCESS_DENIED, "%s is not the caller's app", unit);
	r = sd_bus_call_method(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
			       "org.freedesktop.systemd1.Manager", "SetUnitProperties", err, NULL, "sba(sv)", unit, 1, 1,
			       "MemoryLow", "t", on ? foreground_low : (uint64_t)0);
	if (r < 0)
		return r;
	return sd_bus_reply_method_return(m, "");
}

/* ---------- permissions (M3.5) ---------- */

static int perm_known(const char *p)
{
	for (int i = 0; known_perms[i]; i++)
		if (!strcmp(p, known_perms[i]))
			return 1;
	return 0;
}

/* The same rule as tantraos-app-run: no path tricks, nothing a shell would split. */
static int app_id_valid(const char *id)
{
	size_t n = strlen(id);
	if (!n || n >= sizeof(grants[0].app) || id[0] == '.' || strstr(id, ".."))
		return 0;
	for (size_t i = 0; i < n; i++)
		if (!isalnum((unsigned char)id[i]) && !strchr("._-", id[i]))
			return 0;
	return 1;
}

static void grants_load(void)
{
	FILE *f = fopen(GRANTS_FILE, "re");
	char app[128], perm[16], what[8];
	ngrants = 0;
	while (f && ngrants < MAX_GRANTS && fscanf(f, "%127s %15s %7s", app, perm, what) == 3)
		if (app_id_valid(app) && perm_known(perm) && (!strcmp(what, "allow") || !strcmp(what, "deny"))) {
			struct grant *g = &grants[ngrants++];
			snprintf(g->app, sizeof(g->app), "%s", app);
			snprintf(g->perm, sizeof(g->perm), "%s", perm);
			g->allow = !strcmp(what, "allow");
		}
	if (f)
		fclose(f);
}

/* Atomic: temp file, fsync, rename. */
static int grants_save(void)
{
	char tmp[] = GRANTS_FILE ".tmp";
	mkdir("/data/system", 0755);
	mkdir(GRANTS_DIR, 0700);
	FILE *f = fopen(tmp, "we");
	if (!f)
		return -errno;
	fprintf(f, "# tantraos-appd: permission decisions (app id, permission, allow|deny)\n");
	for (int i = 0; i < ngrants; i++)
		fprintf(f, "%s %s %s\n", grants[i].app, grants[i].perm, grants[i].allow ? "allow" : "deny");
	int r = fflush(f) == 0 && fsync(fileno(f)) == 0 ? 0 : -errno;
	fclose(f);
	if (r == 0 && rename(tmp, GRANTS_FILE) < 0)
		r = -errno;
	return r;
}

static int method_perm_get(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	(void)err;
	const char *app;
	sd_bus_message *reply = NULL;
	int r = sd_bus_message_read(m, "s", &app);
	if (r >= 0)
		r = sd_bus_message_new_method_return(m, &reply);
	if (r >= 0)
		r = sd_bus_message_open_container(reply, 'a', "(ss)");
	for (int i = 0; r >= 0 && i < ngrants; i++)
		if (!strcmp(grants[i].app, app))
			r = sd_bus_message_append(reply, "(ss)", grants[i].perm, grants[i].allow ? "allow" : "deny");
	if (r >= 0)
		r = sd_bus_message_close_container(reply);
	if (r >= 0)
		r = sd_bus_send(NULL, reply, NULL);
	sd_bus_message_unref(reply);
	return r;
}

static int method_perm_list(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	(void)err;
	sd_bus_message *reply = NULL;
	int r = sd_bus_message_new_method_return(m, &reply);
	if (r >= 0)
		r = sd_bus_message_open_container(reply, 'a', "(sss)");
	for (int i = 0; r >= 0 && i < ngrants; i++)
		r = sd_bus_message_append(reply, "(sss)", grants[i].app, grants[i].perm,
					  grants[i].allow ? "allow" : "deny");
	if (r >= 0)
		r = sd_bus_message_close_container(reply);
	if (r >= 0)
		r = sd_bus_send(NULL, reply, NULL);
	sd_bus_message_unref(reply);
	return r;
}

static int method_perm_set(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *app, *perm, *what;
	int r = sd_bus_message_read(m, "sss", &app, &perm, &what);
	if (r < 0)
		return r;
	if (!app_id_valid(app))
		return sd_bus_error_setf(err, SD_BUS_ERROR_INVALID_ARGS, "bad app id '%s'", app);
	if (!perm_known(perm))
		return sd_bus_error_setf(err, SD_BUS_ERROR_INVALID_ARGS, "unknown permission '%s'", perm);
	int allow = !strcmp(what, "allow"), forget = !strcmp(what, "ask");
	if (!allow && !forget && strcmp(what, "deny"))
		return sd_bus_error_setf(err, SD_BUS_ERROR_INVALID_ARGS, "'%s' is not allow, deny or ask", what);
	int i = 0;
	while (i < ngrants && (strcmp(grants[i].app, app) || strcmp(grants[i].perm, perm)))
		i++;
	if (forget) {
		if (i < ngrants)
			grants[i] = grants[--ngrants];
	} else {
		if (i == ngrants) {
			if (ngrants >= MAX_GRANTS)
				return sd_bus_error_set(err, SD_BUS_ERROR_LIMITS_EXCEEDED, "too many decisions");
			snprintf(grants[i].app, sizeof(grants[i].app), "%s", app);
			snprintf(grants[i].perm, sizeof(grants[i].perm), "%s", perm);
			ngrants++;
		}
		grants[i].allow = allow;
	}
	if ((r = grants_save()) < 0)
		return sd_bus_error_set_errnof(err, -r, "cannot save " GRANTS_FILE ": %s", strerror(-r));
	fprintf(stderr, "tantraos-appd: %s %s: %s\n", app, perm, what);
	sd_bus_emit_signal(bus, PERM_PATH, PERM_IFACE, "Changed", "s", app);
	return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable perm_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Get", "s", "a(ss)", method_perm_get, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("List", "", "a(sss)", method_perm_list, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Set", "sss", "", method_perm_set, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("Changed", "s", 0),
	SD_BUS_VTABLE_END
};

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Start", "su", "s", method_start, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Protect", "sb", "", method_protect, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END
};

int main(void)
{
	sd_event *event = NULL;
	const char *low = getenv("TANTRAOS_FOREGROUND_LOW_MB");
	int r;

	if (low && atoi(low) > 0)
		foreground_low = (uint64_t)atoi(low) << 20;
	sigset_t ss;
	sigemptyset(&ss);
	sigaddset(&ss, SIGTERM);
	sigaddset(&ss, SIGINT);
	sigprocmask(SIG_BLOCK, &ss, NULL);
	if ((r = sd_event_default(&event)) < 0 || (r = sd_bus_open_system(&bus)) < 0 ||
	    (r = sd_bus_attach_event(bus, event, 0)) < 0) {
		fprintf(stderr, "tantraos-appd: system bus: %s\n", strerror(-r));
		return 1;
	}
	sd_event_add_signal(event, NULL, SIGTERM, NULL, NULL);
	sd_event_add_signal(event, NULL, SIGINT, NULL, NULL);
	grants_load();
	if ((r = sd_bus_add_object_vtable(bus, NULL, BUS_PATH, BUS_IFACE, vtable, NULL)) < 0 ||
	    (r = sd_bus_add_object_vtable(bus, NULL, PERM_PATH, PERM_IFACE, perm_vtable, NULL)) < 0 ||
	    (r = sd_bus_request_name(bus, BUS_NAME, 0)) < 0) {
		fprintf(stderr, "tantraos-appd: %s: %s\n", BUS_NAME, strerror(-r));
		return 1;
	}
	sd_notify(0, "READY=1");
	r = sd_event_loop(event);
	sd_bus_flush_close_unref(bus);
	sd_event_unref(event);
	return r < 0 ? 1 : 0;
}
