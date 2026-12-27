/*
 * tantraos-devd: developer mode (PLAN.md M10), a root service on the system bus.
 *
 * Developer mode is a Debian system in /data/dev/debian that runs as a
 * container (tantraos-debian.service), sharing the phone's network. The
 * phone's own system stays read-only; apt, sudo and servers live in Debian.
 *
 *   bus name  org.tantraos.Developer
 *   object    /org/tantraos/Developer
 *   interface org.tantraos.Developer1
 *     State s        off, installing, starting, on, removing
 *     Error s        why the last change failed, "" if it did not
 *     Ssh b          Debian's SSH server is on (and its port open)
 *     KeepRunning b  the phone does not suspend, so servers stay reachable
 *     Ports as       ports let in from the network: "21/tcp", "40000-40010/tcp"
 *     Address s      the phone's IPv4 address on the network, "" without one
 *                    (read when asked, no change signal)
 *     Enable(s pin)  unpacks and starts Debian; needs the screen lock PIN if
 *                    one is set. Returns at once, State tells the rest
 *     Disable()      deletes Debian and everything in it
 *     SetSsh(b), SetKeepRunning(b), OpenPort(s), ClosePort(s)
 *     AddSshKey(s)   adds a public key for the user in Debian
 *     Servers() -> a(qs)   TCP ports programs in Debian listen on, and which program
 *     OpenShell(s term) -> h   a login shell's pty. Errors .Off and .Starting
 *                    (starting now: try again)
 *
 * The firewall (nftables.conf) lets nothing in; it has two empty sets,
 * dev_tcp and dev_udp, that this service fills. The settings are kept in
 * /data/system/dev/config. The slow steps run in tantraos-dev-setup, one at a
 * time. Who may call is set by the D-Bus policy (org.tantraos.Developer.conf).
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#define PATH_ "/org/tantraos/Developer"
#define IFACE "org.tantraos.Developer1"
#define CONF_DIR "/data/system/dev"
#define CONF CONF_DIR "/config"
#define DEBIAN "/data/dev/debian"
#define SETUP "/usr/lib/tantraos/tantraos-dev-setup"
#define PIN_TOOL "/usr/bin/tantraos-pin"
#define UNIT "tantraos-debian.service"
#define WAKELOCK "tantraos-dev"
#define MAX_PORTS 32
#define SSH_PORT 22

struct port {
	uint16_t lo, hi;
	bool udp;
};

static struct {
	bool enabled, ssh, keep;
	struct port ports[MAX_PORTS];
	int nports;
} cf;

static sd_bus *bus;
static sd_event *event;
static const char *state = "off";
static char error_[200];

/* the running tantraos-dev-setup */
static struct {
	pid_t pid;
	const char *verb;
	sd_bus_message *call;  /* answered when it ends */
} job;

static void changed(const char *prop)
{
	sd_bus_emit_properties_changed(bus, PATH_, IFACE, prop, NULL);
}

static void set_state(const char *s)
{
	if (!strcmp(state, s))
		return;
	state = s;
	fprintf(stderr, "tantraos-devd: %s\n", s);
	changed("State");
}

static void set_error(const char *e)
{
	snprintf(error_, sizeof(error_), "%s", e);
	changed("Error");
}

/* ---------- settings ---------- */

static bool port_parse(const char *s, struct port *p)
{
	unsigned lo, hi;
	char proto[4];
	int n = 0;
	if (!isdigit((unsigned char)s[0]))
		return false;
	if (sscanf(s, "%5u-%5u/%3s%n", &lo, &hi, proto, &n) != 3 || s[n]) {
		n = 0;
		if (sscanf(s, "%5u/%3s%n", &lo, proto, &n) != 2 || s[n])
			return false;
		hi = lo;
	}
	if (!lo || lo > hi || hi > 65535 || (strcmp(proto, "tcp") && strcmp(proto, "udp")))
		return false;
	*p = (struct port){ .lo = lo, .hi = hi, .udp = !strcmp(proto, "udp") };
	return true;
}

static void port_text(const struct port *p, char *buf, size_t n)
{
	if (p->lo == p->hi)
		snprintf(buf, n, "%u/%s", p->lo, p->udp ? "udp" : "tcp");
	else
		snprintf(buf, n, "%u-%u/%s", p->lo, p->hi, p->udp ? "udp" : "tcp");
}

static int port_find(const struct port *p)
{
	for (int i = 0; i < cf.nports; i++)
		if (cf.ports[i].lo == p->lo && cf.ports[i].hi == p->hi && cf.ports[i].udp == p->udp)
			return i;
	return -1;
}

static void load(void)
{
	FILE *f = fopen(CONF, "re");
	char line[64];
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		struct port p;
		if (!strcmp(line, "enabled"))
			cf.enabled = true;
		else if (!strcmp(line, "ssh"))
			cf.ssh = true;
		else if (!strcmp(line, "keep-running"))
			cf.keep = true;
		else if (!strncmp(line, "port ", 5) && cf.nports < MAX_PORTS && port_parse(line + 5, &p))
			cf.ports[cf.nports++] = p;
	}
	if (f)
		fclose(f);
}

static int save(void)
{
	mkdir(CONF_DIR, 0700);
	FILE *f = fopen(CONF ".new", "we");
	if (!f)
		return -errno;
	fprintf(f, "%s%s%s", cf.enabled ? "enabled\n" : "", cf.ssh ? "ssh\n" : "", cf.keep ? "keep-running\n" : "");
	for (int i = 0; i < cf.nports; i++) {
		char t[32];
		port_text(&cf.ports[i], t, sizeof(t));
		fprintf(f, "port %s\n", t);
	}
	bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(CONF ".new", CONF) < 0) {
		fprintf(stderr, "tantraos-devd: cannot save %s: %m\n", CONF);
		return -EIO;
	}
	return 0;
}

/* ---------- what the settings do ---------- */

static int firewall(void)
{
	FILE *f = popen("/usr/sbin/nft -f -", "we");
	if (!f)
		return -errno;
	for (int udp = 0; udp < 2; udp++) {
		const char *set = udp ? "dev_udp" : "dev_tcp";
		fprintf(f, "flush set inet filter %s\n", set);
		if (!cf.enabled)
			continue;
		if (cf.ssh && !udp)
			fprintf(f, "add element inet filter %s { %d }\n", set, SSH_PORT);
		for (int i = 0; i < cf.nports; i++) {
			const struct port *p = &cf.ports[i];
			if (p->udp != (bool)udp)
				continue;
			if (p->lo == p->hi)
				fprintf(f, "add element inet filter %s { %u }\n", set, p->lo);
			else
				fprintf(f, "add element inet filter %s { %u-%u }\n", set, p->lo, p->hi);
		}
	}
	int rc = pclose(f);
	if (rc)
		fprintf(stderr, "tantraos-devd: the firewall did not take the open ports\n");
	return rc ? -EIO : 0;
}

static void keep_awake(void)
{
	static bool held;
	bool want = cf.enabled && cf.keep;
	if (want == held)
		return;
	int fd = open(want ? "/sys/power/wake_lock" : "/sys/power/wake_unlock", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, WAKELOCK, strlen(WAKELOCK)) < 0)
			fprintf(stderr, "tantraos-devd: wakelock: %m\n");
		close(fd);
	}
	held = want;
}

/* ---------- jobs ---------- */

static int spawn(char *const argv[], const char *input, pid_t *pid)
{
	int in[2];
	if (pipe2(in, O_CLOEXEC) < 0)
		return -errno;
	*pid = fork();
	if (*pid < 0) {
		int e = errno;
		close(in[0]);
		close(in[1]);
		return -e;
	}
	if (*pid == 0) {
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		signal(SIGPIPE, SIG_DFL);
		dup2(in[0], 0);
		dup2(2, 1); /* messages go to the journal */
		execv(argv[0], argv);
		_exit(127);
	}
	close(in[0]);
	/* short (a PIN or a key): fits in the pipe */
	if (input && write(in[1], input, strlen(input)) < 0)
		fprintf(stderr, "tantraos-devd: %s: %m\n", argv[0]);
	close(in[1]);
	return 0;
}

static int job_start(const char *verb, const char *input, sd_bus_message *call);

static int job_done(sd_event_source *s, const siginfo_t *si, void *data)
{
	(void)data;
	sd_event_source_unref(s);
	int rc = si->si_code == CLD_EXITED ? si->si_status : 255;
	const char *verb = job.verb;
	sd_bus_message *call = job.call;
	job.pid = 0;
	job.call = NULL;
	if (rc)
		fprintf(stderr, "tantraos-devd: %s failed (%d)\n", verb, rc);

	if (!strcmp(verb, "install")) {
		if (rc == 0) {
			cf.enabled = true;
			rc = save();
		}
		if (rc) {
			cf.enabled = false;
			set_error(rc == 3 ? "Not enough free space: Debian needs 1 GB" : "Debian could not be unpacked");
			set_state("off");
		} else {
			firewall();
			keep_awake();
			job_start("start", NULL, NULL);
		}
	} else if (!strcmp(verb, "start")) {
		set_error(rc ? "Debian did not start" : "");
		set_state("on");
	} else if (!strcmp(verb, "remove")) {
		set_error(rc ? "Debian could not be deleted completely" : "");
		set_state("off");
	} else if (!strcmp(verb, "ssh-on") || !strcmp(verb, "ssh-off")) {
		if (rc == 0) {
			cf.ssh = !strcmp(verb, "ssh-on");
			if (save() < 0 || firewall() < 0)
				rc = 1;
			changed("Ssh");
		}
	}
	if (call) {
		if (rc)
			sd_bus_reply_method_errorf(call, IFACE ".Failed", "Debian reported an error");
		else
			sd_bus_reply_method_return(call, NULL);
		sd_bus_message_unref(call);
	}
	return 0;
}

static int job_start(const char *verb, const char *input, sd_bus_message *call)
{
	char *argv[] = { SETUP, (char *)verb, NULL };
	int r = spawn(argv, input, &job.pid);
	if (r < 0) {
		job.pid = 0;
		return r;
	}
	job.verb = verb;
	job.call = call ? sd_bus_message_ref(call) : NULL;
	if (!strcmp(verb, "install"))
		set_state("installing");
	else if (!strcmp(verb, "start"))
		set_state("starting");
	else if (!strcmp(verb, "remove"))
		set_state("removing");
	sd_event_source *s; /* freed in job_done */
	return sd_event_add_child(event, &s, job.pid, WEXITED, job_done, NULL);
}

#define BUSY(e) sd_bus_error_setf(e, IFACE ".Busy", "Debian is busy, try again in a moment")
#define OFF(e) sd_bus_error_setf(e, IFACE ".Off", "Developer mode is off")

/* Debian is running and has finished booting. */
static bool running(void)
{
	char *s = NULL;
	int r = sd_bus_get_property_string(bus, "org.freedesktop.systemd1",
					   "/org/freedesktop/systemd1/unit/tantraos_2ddebian_2eservice",
					   "org.freedesktop.systemd1.Unit", "ActiveState", NULL, &s);
	bool on = r >= 0 && !strcmp(s, "active");
	free(s);
	return on;
}

/* ---------- methods ---------- */

/* 0 right (or no PIN is set), 1 wrong, 2 locked out, else an error */
static int pin_check(const char *pin)
{
	char line[40];
	for (const char *c = pin; *c; c++)
		if (!isdigit((unsigned char)*c) || c - pin >= 16)
			return 1;
	snprintf(line, sizeof(line), "%s\n", pin);
	char *argv[] = { PIN_TOOL, "check", NULL };
	pid_t pid;
	int st, r = spawn(argv, line, &pid);
	explicit_bzero(line, sizeof(line));
	if (r < 0)
		return 3;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 3;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 3;
}

static int m_enable(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	const char *pin;
	int r = sd_bus_message_read(m, "s", &pin);
	if (r < 0)
		return r;
	if (job.pid)
		return BUSY(e);
	if (cf.enabled)
		return sd_bus_reply_method_return(m, NULL);
	sd_bus_message_sensitive(m);
	switch (pin_check(pin)) {
	case 0: break;
	case 1: return sd_bus_error_setf(e, IFACE ".WrongPin", "Wrong PIN");
	case 2: return sd_bus_error_setf(e, IFACE ".LockedOut", "Too many wrong guesses. Try again later");
	default: return sd_bus_error_setf(e, IFACE ".Failed", "The PIN could not be checked");
	}
	set_error("");
	r = job_start("install", NULL, NULL);
	return r < 0 ? r : sd_bus_reply_method_return(m, NULL);
}

static int m_disable(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	if (job.pid)
		return BUSY(e);
	if (!cf.enabled)
		return sd_bus_reply_method_return(m, NULL);
	/* everything off first: a restart in the middle carries on deleting */
	memset(&cf, 0, sizeof(cf));
	int r = save();
	if (r < 0)
		return r;
	firewall();
	keep_awake();
	sd_bus_emit_properties_changed(bus, PATH_, IFACE, "Ssh", "KeepRunning", "Ports", NULL);
	r = job_start("remove", NULL, NULL);
	return r < 0 ? r : sd_bus_reply_method_return(m, NULL);
}

static int in_debian(sd_bus_message *m, const char *verb, const char *input, sd_bus_error *e)
{
	if (!cf.enabled)
		return OFF(e);
	if (job.pid)
		return BUSY(e);
	if (!running())
		return sd_bus_error_setf(e, IFACE ".NotRunning", "Debian is not running. Open Terminal to start it");
	int r = job_start(verb, input, m);
	return r < 0 ? r : 1; /* answered in job_done */
}

static int m_set_ssh(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	int on, r = sd_bus_message_read(m, "b", &on);
	return r < 0 ? r : in_debian(m, on ? "ssh-on" : "ssh-off", NULL, e);
}

static int m_add_key(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	const char *key;
	char line[2048];
	int r = sd_bus_message_read(m, "s", &key);
	if (r < 0)
		return r;
	key += strspn(key, " \t\r\n");
	size_t n = strlen(key);
	while (n && isspace((unsigned char)key[n - 1]))
		n--;
	bool ok = n > 60 && n < sizeof(line) - 1 &&
		  (!strncmp(key, "ssh-", 4) || !strncmp(key, "ecdsa-sha2-", 11) || !strncmp(key, "sk-", 3));
	for (size_t i = 0; ok && i < n; i++)
		ok = (unsigned char)key[i] >= ' ' && key[i] != 127;
	if (!ok)
		return sd_bus_error_setf(e, IFACE ".BadKey", "That is not a public SSH key (one line, as in id_ed25519.pub)");
	snprintf(line, sizeof(line), "%.*s\n", (int)n, key);
	return in_debian(m, "add-key", line, e);
}

static int m_set_keep(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	int on, r = sd_bus_message_read(m, "b", &on);
	if (r < 0)
		return r;
	if (!cf.enabled)
		return OFF(e);
	cf.keep = on;
	r = save();
	keep_awake();
	changed("KeepRunning");
	return r < 0 ? r : sd_bus_reply_method_return(m, NULL);
}

static int m_port(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	bool open = !strcmp(sd_bus_message_get_member(m), "OpenPort");
	const char *s;
	struct port p;
	int r = sd_bus_message_read(m, "s", &s);
	if (r < 0)
		return r;
	if (!cf.enabled)
		return OFF(e);
	if (!port_parse(s, &p))
		return sd_bus_error_setf(e, IFACE ".BadPort", "Not a port: use 8080/tcp or 40000-40010/tcp");
	int i = port_find(&p);
	if (open && i < 0) {
		if (cf.nports == MAX_PORTS)
			return sd_bus_error_setf(e, IFACE ".Failed", "Too many open ports");
		cf.ports[cf.nports++] = p;
	} else if (!open && i >= 0) {
		memmove(&cf.ports[i], &cf.ports[i + 1], (--cf.nports - i) * sizeof(p));
	}
	r = save();
	int f = firewall();
	changed("Ports");
	return r < 0 ? r : f < 0 ? f : sd_bus_reply_method_return(m, NULL);
}

/* The program in Debian that holds this socket, or false. */
static bool socket_owner(unsigned long inode, char *name, size_t len)
{
	static const char cg[] = UNIT;
	char want[48], path[300], buf[4096];
	snprintf(want, sizeof(want), "socket:[%lu]", inode);
	DIR *d = opendir("/proc");
	bool found = false;
	for (struct dirent *de; d && !found && (de = readdir(d));) {
		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		snprintf(path, sizeof(path), "/proc/%.20s/cgroup", de->d_name);
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		ssize_t n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
		if (fd >= 0)
			close(fd);
		if (n <= 0)
			continue;
		buf[n] = 0;
		if (!strstr(buf, cg))
			continue;
		snprintf(path, sizeof(path), "/proc/%.20s/fd", de->d_name);
		DIR *fds = opendir(path);
		for (struct dirent *fe; fds && !found && (fe = readdir(fds));) {
			char link[64];
			ssize_t l = readlinkat(dirfd(fds), fe->d_name, link, sizeof(link) - 1);
			if (l <= 0)
				continue;
			link[l] = 0;
			found = !strcmp(link, want);
		}
		if (fds)
			closedir(fds);
		if (found) {
			snprintf(path, sizeof(path), "/proc/%.20s/comm", de->d_name);
			FILE *f = fopen(path, "re");
			if (!f || !fgets(name, len, f))
				snprintf(name, len, "?");
			name[strcspn(name, "\n")] = 0;
			/* the name goes on the bus as text: plain characters only */
			for (char *c = name; *c; c++)
				if (*c < ' ' || *c > '~')
					*c = '?';
			if (f)
				fclose(f);
		}
	}
	if (d)
		closedir(d);
	return found;
}

static int m_servers(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data, (void)e;
	sd_bus_message *reply = NULL;
	uint16_t seen[64];
	int nseen = 0;
	int r = sd_bus_message_new_method_return(m, &reply);
	if (r >= 0)
		r = sd_bus_message_open_container(reply, 'a', "(qs)");
	for (int v6 = 0; r >= 0 && cf.enabled && v6 < 2; v6++) {
		FILE *f = fopen(v6 ? "/proc/net/tcp6" : "/proc/net/tcp", "re");
		char line[512];
		while (f && r >= 0 && fgets(line, sizeof(line), f)) {
			char addr[40], name[32];
			unsigned port, st;
			unsigned long inode;
			if (sscanf(line, " %*d: %32[0-9A-Fa-f]:%x %*[0-9A-Fa-f]:%*x %x %*s %*s %*s %*u %*u %lu",
				   addr, &port, &st, &inode) != 4 || st != 0x0a)
				continue;
			/* reachable only from the phone itself (127.x.x.x, ::1) */
			if (v6 ? !strcmp(addr, "00000000000000000000000001000000") : !strcmp(addr + 6, "7F"))
				continue;
			bool dup = false;
			for (int i = 0; i < nseen; i++)
				dup = dup || seen[i] == port;
			if (dup || nseen == 64 || !socket_owner(inode, name, sizeof(name)))
				continue;
			seen[nseen++] = port;
			r = sd_bus_message_append(reply, "(qs)", (uint16_t)port, name);
		}
		if (f)
			fclose(f);
	}
	if (r >= 0)
		r = sd_bus_message_close_container(reply);
	if (r >= 0)
		r = sd_bus_send(bus, reply, NULL);
	sd_bus_message_unref(reply);
	return r < 0 ? r : 1;
}

static int m_open_shell(sd_bus_message *m, void *data, sd_bus_error *e)
{
	(void)data;
	const char *term;
	int r = sd_bus_message_read(m, "s", &term);
	if (r < 0)
		return r;
	if (!cf.enabled && !(job.pid && !strcmp(job.verb, "install")))
		return OFF(e);
	if (job.pid && (!strcmp(job.verb, "install") || !strcmp(job.verb, "start")))
		return sd_bus_error_setf(e, IFACE ".Starting", "Debian is starting");
	if (!running()) { /* "sudo poweroff" in Debian, or it failed */
		if (job.pid)
			return BUSY(e);
		r = job_start("start", NULL, NULL);
		return r < 0 ? r : sd_bus_error_setf(e, IFACE ".Starting", "Debian is starting");
	}
	char env[80];
	size_t n = strspn(term, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-+.");
	snprintf(env, sizeof(env), "TERM=%s", term[0] && !term[n] && n < 64 ? term : "xterm");
	sd_bus_message *reply = NULL;
	sd_bus_error me = SD_BUS_ERROR_NULL;
	int fd;
	r = sd_bus_call_method(bus, "org.freedesktop.machine1", "/org/freedesktop/machine1",
			       "org.freedesktop.machine1.Manager", "OpenMachineShell", &me, &reply,
			       "sssasas", "debian", "user", "", 0, 1, env);
	if (r >= 0)
		r = sd_bus_message_read(reply, "hs", &fd, NULL);
	if (r >= 0)
		r = sd_bus_reply_method_return(m, "h", fd);
	else
		sd_bus_error_setf(e, IFACE ".Failed", "%s", me.message ? me.message : strerror(-r));
	sd_bus_error_free(&me);
	sd_bus_message_unref(reply);
	return r;
}

/* ---------- properties ---------- */

static int get_str(sd_bus *b, const char *path, const char *iface, const char *prop,
		   sd_bus_message *reply, void *data, sd_bus_error *e)
{
	(void)b, (void)path, (void)iface, (void)data, (void)e;
	return sd_bus_message_append(reply, "s", !strcmp(prop, "State") ? state : error_);
}

static int get_bool(sd_bus *b, const char *path, const char *iface, const char *prop,
		    sd_bus_message *reply, void *data, sd_bus_error *e)
{
	(void)b, (void)path, (void)iface, (void)data, (void)e;
	return sd_bus_message_append(reply, "b", (int)(!strcmp(prop, "Ssh") ? cf.ssh : cf.keep));
}

static int get_address(sd_bus *b, const char *path, const char *iface, const char *prop,
		       sd_bus_message *reply, void *data, sd_bus_error *e)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)e;
	struct ifaddrs *all = NULL;
	char ip[INET_ADDRSTRLEN] = "";
	if (getifaddrs(&all) < 0)
		all = NULL;
	for (struct ifaddrs *a = all; a && !ip[0]; a = a->ifa_next)
		if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && (a->ifa_flags & IFF_UP) &&
		    !(a->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)))
			inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, ip, sizeof(ip));
	freeifaddrs(all);
	return sd_bus_message_append(reply, "s", ip);
}

static int get_ports(sd_bus *b, const char *path, const char *iface, const char *prop,
		     sd_bus_message *reply, void *data, sd_bus_error *e)
{
	(void)b, (void)path, (void)iface, (void)prop, (void)data, (void)e;
	int r = sd_bus_message_open_container(reply, 'a', "s");
	for (int i = 0; r >= 0 && i < cf.nports; i++) {
		char t[32];
		port_text(&cf.ports[i], t, sizeof(t));
		r = sd_bus_message_append(reply, "s", t);
	}
	return r < 0 ? r : sd_bus_message_close_container(reply);
}

#define PROP(name, sig, get) SD_BUS_PROPERTY(name, sig, get, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)
#define METHOD(name, in, out, fn) SD_BUS_METHOD(name, in, out, fn, SD_BUS_VTABLE_UNPRIVILEGED)
static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	PROP("State", "s", get_str),
	PROP("Error", "s", get_str),
	PROP("Ssh", "b", get_bool),
	PROP("KeepRunning", "b", get_bool),
	PROP("Ports", "as", get_ports),
	SD_BUS_PROPERTY("Address", "s", get_address, 0, 0),
	METHOD("Enable", "s", "", m_enable),
	METHOD("Disable", "", "", m_disable),
	METHOD("SetSsh", "b", "", m_set_ssh),
	METHOD("AddSshKey", "s", "", m_add_key),
	METHOD("SetKeepRunning", "b", "", m_set_keep),
	METHOD("OpenPort", "s", "", m_port),
	METHOD("ClosePort", "s", "", m_port),
	METHOD("Servers", "", "a(qs)", m_servers),
	METHOD("OpenShell", "s", "h", m_open_shell),
	SD_BUS_VTABLE_END
};

int main(void)
{
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGCHLD); /* for sd_event_add_child */
	sigaddset(&mask, SIGTERM);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	signal(SIGPIPE, SIG_IGN);

	load();
	int r = sd_event_default(&event);
	if (r >= 0)
		r = sd_event_add_signal(event, NULL, SIGTERM, NULL, NULL);
	if (r >= 0)
		r = sd_bus_open_system(&bus);
	if (r >= 0)
		r = sd_bus_attach_event(bus, event, 0);
	if (r >= 0)
		r = sd_bus_add_object_vtable(bus, NULL, PATH_, IFACE, vtable, NULL);
	if (r < 0)
		goto fail;
	firewall();
	keep_awake();
	if (cf.enabled) {
		r = job_start("start", NULL, NULL);
	} else if (!access(DEBIAN, F_OK) || !access(DEBIAN ".new", F_OK)) {
		/* the phone restarted while Debian was unpacked or deleted */
		r = job_start("remove", NULL, NULL);
	}
	if (r >= 0)
		r = sd_bus_request_name(bus, "org.tantraos.Developer", 0);
	if (r >= 0)
		r = sd_event_loop(event);
fail:
	if (r < 0)
		fprintf(stderr, "tantraos-devd: %s\n", strerror(-r));
	return r < 0;
}
