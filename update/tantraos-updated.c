/*
 * tantraos-updated (M6): system updates for Settings, on the system bus as
 * org.tantraos.Update1 at /org/tantraos/Update. Started by D-Bus activation
 * and gone again after two idle minutes.
 *
 *   GetStatus() -> (state, current, available, progress, message, slot, rolled_back)
 *       state: idle, checking, up-to-date, available, downloading, installing,
 *              installed (restart to finish) or error
 *   Check()     look for an update (tantraos-update check)
 *   Install()   download and install it into the other slot (tantraos-update install)
 *   Restart()   reboot into the installed update
 *   signal Changed()   GetStatus has news
 *
 * The work is done by /usr/libexec/tantraos-update, whose status lines this
 * reads; RAUC writes the slots and checks the bundle's signature.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#define BUS_NAME  "org.tantraos.Update1"
#define BUS_PATH  "/org/tantraos/Update"
#define BUS_IFACE "org.tantraos.Update1"
#define HELPER    "/usr/libexec/tantraos-update"
#define SLOT_TOOL "/usr/bin/tantraos-slot"
#define INSTALLED "/data/updates/installed"
#define IDLE_USEC (120ULL * 1000000ULL)

static struct {
	sd_bus *bus;
	sd_event *event;
	sd_event_source *idle;
	char state[16];
	char current[64];
	char available[64];
	char message[160];
	char slot[4];
	char rolled_back[4];
	int progress;
	pid_t child;
	int child_fd;
	char line[256];
	size_t line_len;
	int job_install; /* the running job is an install */
} S = { .child = -1, .child_fd = -1 };

static void set_str(char *dst, size_t size, const char *src)
{
	snprintf(dst, size, "%s", src ? src : "");
}

/* First line of a command's output (no shell). */
static void run_line(char *out, size_t size, const char *cmd, const char *arg)
{
	int p[2];
	out[0] = 0;
	if (pipe2(p, O_CLOEXEC) < 0)
		return;
	pid_t pid = fork();
	if (pid == 0) {
		dup2(p[1], 1);
		int null = open("/dev/null", O_RDWR);
		if (null >= 0)
			dup2(null, 2);
		execl(cmd, cmd, arg, (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	if (pid > 0) {
		ssize_t n = read(p[0], out, size - 1);
		out[n > 0 ? n : 0] = 0;
		out[strcspn(out, "\n")] = 0;
		waitpid(pid, NULL, 0);
	}
	close(p[0]);
}

static void read_version(void)
{
	FILE *f = fopen("/usr/lib/os-release", "r");
	char l[160];
	S.current[0] = 0;
	while (f && fgets(l, sizeof(l), f))
		if (!strncmp(l, "IMAGE_VERSION=", 14)) {
			char *v = l + 14;
			v[strcspn(v, "\n")] = 0;
			if (*v == '"') {
				v++;
				v[strcspn(v, "\"")] = 0;
			}
			set_str(S.current, sizeof(S.current), v);
		}
	if (f)
		fclose(f);
}

static void changed(void)
{
	sd_bus_emit_signal(S.bus, BUS_PATH, BUS_IFACE, "Changed", "");
}

static int on_idle(sd_event_source *s, uint64_t usec, void *u)
{
	(void)s; (void)usec; (void)u;
	if (S.child > 0) /* busy: look again later */
		return sd_event_source_set_time_relative(S.idle, IDLE_USEC) < 0 ? 0 :
		       sd_event_source_set_enabled(S.idle, SD_EVENT_ONESHOT);
	sd_event_exit(S.event, 0);
	return 0;
}

static void touch_idle(void)
{
	if (S.idle) {
		sd_event_source_set_time_relative(S.idle, IDLE_USEC);
		sd_event_source_set_enabled(S.idle, SD_EVENT_ONESHOT);
	}
}

/* One status line from the helper. */
static void helper_line(const char *l)
{
	int p;
	char v[64];
	if (sscanf(l, "download %d", &p) == 1) {
		set_str(S.state, sizeof(S.state), "downloading");
		S.progress = p;
	} else if (sscanf(l, "install %d", &p) == 1) {
		set_str(S.state, sizeof(S.state), "installing");
		S.progress = p;
	} else if (sscanf(l, "available %63s", v) == 1) {
		set_str(S.state, sizeof(S.state), "available");
		set_str(S.available, sizeof(S.available), v);
	} else if (sscanf(l, "up-to-date %63s", v) == 1) {
		set_str(S.state, sizeof(S.state), "up-to-date");
		set_str(S.available, sizeof(S.available), v);
	} else if (sscanf(l, "installed %63s", v) == 1) {
		set_str(S.state, sizeof(S.state), "installed");
		set_str(S.available, sizeof(S.available), v);
		S.progress = 100;
		FILE *f = fopen(INSTALLED, "w");
		if (f) {
			fprintf(f, "%s\n", v);
			fclose(f);
		}
	} else if (!strncmp(l, "error ", 6)) {
		set_str(S.state, sizeof(S.state), "error");
		set_str(S.message, sizeof(S.message), l + 6);
	} else {
		return;
	}
	changed();
}

static int on_child_out(sd_event_source *s, int fd, uint32_t revents, void *u)
{
	(void)revents; (void)u;
	char buf[256];
	ssize_t n = read(fd, buf, sizeof(buf));
	if (n < 0 && errno == EINTR)
		return 0;
	for (ssize_t i = 0; i < n; i++) {
		if (buf[i] == '\n' || S.line_len == sizeof(S.line) - 1) {
			S.line[S.line_len] = 0;
			helper_line(S.line);
			S.line_len = 0;
		} else {
			S.line[S.line_len++] = buf[i];
		}
	}
	if (n <= 0) { /* end of output: the job is over */
		sd_event_source_unref(s);
		close(fd);
		S.child_fd = -1;
		if (S.child > 0)
			waitpid(S.child, NULL, 0);
		S.child = -1;
		if (!strcmp(S.state, "checking") || !strcmp(S.state, "downloading") ||
		    !strcmp(S.state, "installing")) {
			set_str(S.state, sizeof(S.state), "error");
			set_str(S.message, sizeof(S.message), "the update stopped unexpectedly");
			changed();
		}
		touch_idle();
	}
	return 0;
}

static int start_job(const char *what, sd_bus_error *err)
{
	int p[2];
	if (S.child > 0)
		return sd_bus_error_set(err, "org.tantraos.Update1.Busy", "an update job is running");
	if (!strcmp(S.state, "installed") && !strcmp(what, "install"))
		return sd_bus_error_set(err, "org.tantraos.Update1.Installed", "restart to finish the update");
	if (pipe2(p, O_CLOEXEC) < 0)
		return sd_bus_error_set_errno(err, errno);
	pid_t pid = fork();
	if (pid == 0) {
		dup2(p[1], 1);
		int null = open("/dev/null", O_RDWR);
		if (null >= 0)
			dup2(null, 2);
		execl(HELPER, HELPER, what, (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	if (pid < 0) {
		close(p[0]);
		return sd_bus_error_set_errno(err, errno);
	}
	S.child = pid;
	S.child_fd = p[0];
	S.line_len = 0;
	S.job_install = !strcmp(what, "install");
	S.progress = 0;
	S.message[0] = 0;
	set_str(S.state, sizeof(S.state), S.job_install ? "downloading" : "checking");
	sd_event_add_io(S.event, NULL, p[0], EPOLLIN, on_child_out, NULL);
	changed();
	return 0;
}

static int m_get_status(sd_bus_message *m, void *u, sd_bus_error *e)
{
	(void)u; (void)e;
	touch_idle();
	return sd_bus_reply_method_return(m, "sssisss", S.state, S.current, S.available, S.progress,
					  S.message, S.slot, S.rolled_back);
}

static int m_check(sd_bus_message *m, void *u, sd_bus_error *e)
{
	(void)u;
	touch_idle();
	int r = start_job("check", e);
	return r < 0 ? r : sd_bus_reply_method_return(m, "");
}

static int m_install(sd_bus_message *m, void *u, sd_bus_error *e)
{
	(void)u;
	touch_idle();
	int r = start_job("install", e);
	return r < 0 ? r : sd_bus_reply_method_return(m, "");
}

static int m_restart(sd_bus_message *m, void *u, sd_bus_error *e)
{
	(void)u;
	if (strcmp(S.state, "installed"))
		return sd_bus_error_set(e, "org.tantraos.Update1.NotInstalled", "no update waits for a restart");
	sd_bus_reply_method_return(m, "");
	return sd_bus_call_method(S.bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
				  "org.freedesktop.systemd1.Manager", "StartUnit", e, NULL, "ss",
				  "reboot.target", "replace-irreversibly");
}

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("GetStatus", "", "sssisss", m_get_status, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Check", "", "", m_check, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Install", "", "", m_install, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Restart", "", "", m_restart, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("Changed", "", 0),
	SD_BUS_VTABLE_END
};

int main(void)
{
	int r;
	signal(SIGPIPE, SIG_IGN);
	read_version();
	run_line(S.slot, sizeof(S.slot), SLOT_TOOL, "booted");
	run_line(S.rolled_back, sizeof(S.rolled_back), SLOT_TOOL, "rolled-back");
	char primary[8];
	run_line(primary, sizeof(primary), SLOT_TOOL, "get-primary");
	set_str(S.state, sizeof(S.state), "idle");
	if (primary[0] && S.slot[0] && strcmp(primary, S.slot)) {
		/* an installed update waits for the restart */
		FILE *f = fopen(INSTALLED, "r");
		set_str(S.state, sizeof(S.state), "installed");
		S.progress = 100;
		if (f) {
			if (fgets(S.available, sizeof(S.available), f))
				S.available[strcspn(S.available, "\n")] = 0;
			fclose(f);
		}
	} else {
		unlink(INSTALLED);
	}

	if ((r = sd_event_default(&S.event)) < 0 || (r = sd_bus_open_system(&S.bus)) < 0 ||
	    (r = sd_bus_attach_event(S.bus, S.event, 0)) < 0) {
		fprintf(stderr, "tantraos-updated: bus: %s\n", strerror(-r));
		return 1;
	}
	sd_event_add_signal(S.event, NULL, SIGTERM | SD_EVENT_SIGNAL_PROCMASK, NULL, NULL);
	sd_event_add_time_relative(S.event, &S.idle, CLOCK_MONOTONIC, IDLE_USEC, 0, on_idle, NULL);
	if ((r = sd_bus_add_object_vtable(S.bus, NULL, BUS_PATH, BUS_IFACE, vtable, NULL)) < 0 ||
	    (r = sd_bus_request_name(S.bus, BUS_NAME, 0)) < 0) {
		fprintf(stderr, "tantraos-updated: %s: %s\n", BUS_NAME, strerror(-r));
		return 1;
	}
	r = sd_event_loop(S.event);
	if (S.child > 0) {
		kill(S.child, SIGTERM);
		waitpid(S.child, NULL, 0);
	}
	sd_bus_flush_close_unref(S.bus);
	sd_event_unref(S.event);
	return r < 0 ? 1 : 0;
}
