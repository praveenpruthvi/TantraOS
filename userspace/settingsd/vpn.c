/*
 * VPN for tantraos-settingsd: WireGuard, through systemd-networkd.
 *
 *   object    /org/tantraos/Settings
 *   interface org.tantraos.Vpn1
 *     Profiles a(ss)   saved VPNs: (id, name)
 *     Active s         id of the VPN that is on, or ""
 *     State s          off, connecting (no handshake yet), connected, failed
 *     Handshake t      last handshake with the server (Unix time), 0 if none
 *     Error s          why the last Connect failed, or ""
 *     Import(ss name, config) -> s id   a wg-quick style file: [Interface]
 *                      PrivateKey, Address, DNS, MTU, ListenPort; [Peer]
 *                      PublicKey, PresharedKey, Endpoint, AllowedIPs,
 *                      PersistentKeepalive. Scripts (PreUp, PostUp...) are refused.
 *     Remove(s id)
 *     Details(s id) -> (ssssb)  name, addresses, DNS, endpoint, all traffic
 *     Connect(s id)
 *     Disconnect()
 *
 * Profiles are kept in /data/system/vpn (root only). Turning one on writes a
 * .netdev and a .network for the interface tvpn0 to /run/systemd/network (the
 * private key readable by systemd-network only) and asks networkd to reload.
 * Routing is wg-quick's: the tunnel's routes go to their own table, used by
 * everything except WireGuard's own packets (marked with FIREWALL_MARK), and
 * the main table is used first for everything but its default route. So a VPN
 * for all traffic (AllowedIPs 0.0.0.0/0) keeps reaching its server through
 * Wi-Fi, and a VPN for some networks only leaves the rest alone.
 *
 * Private keys never leave this service: Details does not return them.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <net/if.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#include "vpn.h"

#define VPN_PATH "/org/tantraos/Settings"
#define VPN_IFACE "org.tantraos.Vpn1"
#define VPN_DIR "/data/system/vpn"
#define RUN_DIR "/run/systemd/network"
#define NETDEV RUN_DIR "/90-tantraos-vpn.netdev"
#define NETWORK RUN_DIR "/90-tantraos-vpn.network"
#define IFNAME "tvpn0"
#define ROUTE_TABLE "51820"
#define FIREWALL_MARK "0x7476"
#define RULE_PRIO_MAIN "30001"   /* main table, but not its default route */
#define RULE_PRIO_VPN "30002"    /* everything not from WireGuard itself: the tunnel's table */
#define MAX_PROFILES 32
#define MAX_PEERS 8
#define CREATE_TIMEOUT 8         /* seconds for networkd to make the interface */
#define CONNECT_TIMEOUT 30       /* seconds without a handshake before "failed" */

extern char **environ;

static sd_bus *bus;
static sd_event *event;
static sd_event_source *poll_timer;

static struct {
	char active[17];
	const char *state;
	uint64_t handshake;
	char error[160];
	uint64_t connect_started; /* CLOCK_MONOTONIC usec */
} V = { .state = "off" };

struct peer {
	char public_key[64], preshared_key[64], endpoint[128], allowed_ips[512];
	int keepalive;
};

struct profile {
	char name[64];
	char private_key[64], address[256], dns[256];
	int mtu, listen_port;
	struct peer peers[MAX_PEERS];
	int npeers;
};

/* ---------- parsing ---------- */

static char *trim(char *s)
{
	while (isspace((unsigned char)*s))
		s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

/* Only characters that keys, addresses, host names and lists use: nothing that
 * could start a new line or section in the files written for networkd. */
static bool safe_value(const char *v)
{
	if (!*v)
		return false;
	for (const char *p = v; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("+/=.:,_-[] ", *p))
			return false;
	return true;
}

static bool wg_key(const char *v) /* 32 bytes in base64: 43 characters and "=" */
{
	if (strlen(v) != 44 || v[43] != '=')
		return false;
	for (int i = 0; i < 43; i++)
		if (!isalnum((unsigned char)v[i]) && v[i] != '+' && v[i] != '/')
			return false;
	return true;
}

static int set_str(char *dst, size_t n, const char *v, const char *key, char *err, size_t en)
{
	if (!safe_value(v) || strlen(v) >= n) {
		snprintf(err, en, "%s has a value that is not allowed", key);
		return -EINVAL;
	}
	strcpy(dst, v);
	return 0;
}

/* Parses wg-quick text into p. On error returns -EINVAL with a message for the
 * user in err. Lines starting with "#" are comments; "# Name = X" names it. */
static int parse(const char *text, struct profile *p, char *err, size_t en)
{
	memset(p, 0, sizeof(*p));
	char *copy = strdup(text), *save = NULL;
	enum { NONE, IFACE, PEER } sec = NONE;
	int r = 0;
	if (!copy)
		return -ENOMEM;
	for (char *line = strtok_r(copy, "\n", &save); line && !r; line = strtok_r(NULL, "\n", &save)) {
		char *l = trim(line);
		if (!*l)
			continue;
		if (*l == '#') {
			char *n = trim(l + 1);
			if (!strncasecmp(n, "Name", 4) && (n = strchr(n, '=')))
				snprintf(p->name, sizeof(p->name), "%s", trim(n + 1));
			continue;
		}
		if (!strcasecmp(l, "[Interface]")) {
			sec = IFACE;
			continue;
		}
		if (!strcasecmp(l, "[Peer]")) {
			if (p->npeers == MAX_PEERS) {
				snprintf(err, en, "More than %d peers", MAX_PEERS);
				r = -EINVAL;
				break;
			}
			p->npeers++;
			sec = PEER;
			continue;
		}
		char *eq = strchr(l, '=');
		if (!eq || sec == NONE) {
			snprintf(err, en, "Not a WireGuard configuration (line \"%.30s\")", l);
			r = -EINVAL;
			break;
		}
		*eq = 0;
		char *k = trim(l), *v = trim(eq + 1);
		struct peer *pe = p->npeers ? &p->peers[p->npeers - 1] : NULL;
		if (!strcasecmp(k, "PreUp") || !strcasecmp(k, "PostUp") || !strcasecmp(k, "PreDown") ||
		    !strcasecmp(k, "PostDown")) {
			snprintf(err, en, "%s runs commands, which TantraOS does not allow", k);
			r = -EINVAL;
			break;
		}
		if (sec == IFACE && !strcasecmp(k, "PrivateKey")) {
			if (!wg_key(v)) {
				snprintf(err, en, "PrivateKey is not a WireGuard key");
				r = -EINVAL;
			} else {
				strcpy(p->private_key, v);
			}
		} else if (sec == IFACE && !strcasecmp(k, "Address")) {
			r = set_str(p->address, sizeof(p->address), v, k, err, en);
		} else if (sec == IFACE && !strcasecmp(k, "DNS")) {
			r = set_str(p->dns, sizeof(p->dns), v, k, err, en);
		} else if (sec == IFACE && !strcasecmp(k, "MTU")) {
			p->mtu = atoi(v);
			if (p->mtu < 1280 || p->mtu > 9000) {
				snprintf(err, en, "MTU must be 1280..9000");
				r = -EINVAL;
			}
		} else if (sec == IFACE && !strcasecmp(k, "ListenPort")) {
			p->listen_port = atoi(v);
			if (p->listen_port < 1 || p->listen_port > 65535) {
				snprintf(err, en, "ListenPort must be 1..65535");
				r = -EINVAL;
			}
		} else if (sec == IFACE && (!strcasecmp(k, "Table") || !strcasecmp(k, "SaveConfig") ||
					    !strcasecmp(k, "FwMark"))) {
			/* wg-quick options with no meaning here */
		} else if (sec == PEER && !strcasecmp(k, "PublicKey")) {
			if (!wg_key(v)) {
				snprintf(err, en, "PublicKey is not a WireGuard key");
				r = -EINVAL;
			} else {
				strcpy(pe->public_key, v);
			}
		} else if (sec == PEER && !strcasecmp(k, "PresharedKey")) {
			if (!wg_key(v)) {
				snprintf(err, en, "PresharedKey is not a WireGuard key");
				r = -EINVAL;
			} else {
				strcpy(pe->preshared_key, v);
			}
		} else if (sec == PEER && !strcasecmp(k, "Endpoint")) {
			r = set_str(pe->endpoint, sizeof(pe->endpoint), v, k, err, en);
		} else if (sec == PEER && !strcasecmp(k, "AllowedIPs")) {
			r = set_str(pe->allowed_ips, sizeof(pe->allowed_ips), v, k, err, en);
		} else if (sec == PEER && !strcasecmp(k, "PersistentKeepalive")) {
			pe->keepalive = !strcasecmp(v, "off") ? 0 : atoi(v);
			if (pe->keepalive < 0 || pe->keepalive > 65535) {
				snprintf(err, en, "PersistentKeepalive must be 0..65535");
				r = -EINVAL;
			}
		} else {
			snprintf(err, en, "Unknown setting %.40s", k);
			r = -EINVAL;
		}
	}
	free(copy);
	if (r)
		return r;
	if (!*p->private_key || !*p->address) {
		snprintf(err, en, "The [Interface] needs a PrivateKey and an Address");
		return -EINVAL;
	}
	if (!p->npeers) {
		snprintf(err, en, "There is no [Peer]");
		return -EINVAL;
	}
	for (int i = 0; i < p->npeers; i++)
		if (!*p->peers[i].public_key || !*p->peers[i].allowed_ips) {
			snprintf(err, en, "Each [Peer] needs a PublicKey and AllowedIPs");
			return -EINVAL;
		}
	return 0;
}

static bool all_traffic(const struct profile *p)
{
	for (int i = 0; i < p->npeers; i++)
		if (strstr(p->peers[i].allowed_ips, "0.0.0.0/0") || strstr(p->peers[i].allowed_ips, "::/0"))
			return true;
	return false;
}

/* ---------- profiles on /data ---------- */

static bool valid_id(const char *id)
{
	if (strlen(id) != 16)
		return false;
	for (const char *p = id; *p; p++)
		if (!isxdigit((unsigned char)*p) || isupper((unsigned char)*p))
			return false;
	return true;
}

static char *read_file(const char *path)
{
	FILE *f = fopen(path, "re");
	if (!f)
		return NULL;
	char *buf = NULL;
	size_t n = 0;
	ssize_t got = getdelim(&buf, &n, 0, f);
	fclose(f);
	if (got < 0) {
		free(buf);
		return NULL;
	}
	return buf;
}

static int load_profile(const char *id, struct profile *p)
{
	char path[128], err[160];
	if (!valid_id(id))
		return -EINVAL;
	snprintf(path, sizeof(path), VPN_DIR "/%s.conf", id);
	char *text = read_file(path);
	if (!text)
		return -ENOENT;
	int r = parse(text, p, err, sizeof(err));
	free(text);
	return r;
}

static int write_file(const char *path, const char *text, mode_t mode, gid_t gid)
{
	char tmp[256];
	snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
	int fd = mkostemp(tmp, O_CLOEXEC);
	if (fd < 0)
		return -errno;
	size_t len = strlen(text);
	bool ok = fchmod(fd, mode) == 0 && (gid == (gid_t)-1 || fchown(fd, 0, gid) == 0) &&
		  write(fd, text, len) == (ssize_t)len && fsync(fd) == 0;
	close(fd);
	if (!ok || rename(tmp, path) < 0) {
		int e = errno ? errno : EIO;
		unlink(tmp);
		return -e;
	}
	return 0;
}

/* ---------- running programs ---------- */

/* Runs argv, returns its exit status (or -errno); with out, its first n-1
 * bytes of output. */
static int run(char *const argv[], char *out, size_t n)
{
	int pfd[2] = { -1, -1 };
	posix_spawn_file_actions_t fa;
	pid_t pid;
	posix_spawn_file_actions_init(&fa);
	if (out) {
		if (pipe2(pfd, O_CLOEXEC) < 0)
			return -errno;
		posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
	}
	posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
	int r = posix_spawn(&pid, argv[0], &fa, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&fa);
	if (out) {
		close(pfd[1]);
		size_t got = 0;
		ssize_t k;
		if (!r)
			while (got + 1 < n && (k = read(pfd[0], out + got, n - 1 - got)) > 0)
				got += k;
		out[got] = 0;
		close(pfd[0]);
	}
	if (r)
		return -r;
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -EIO;
}

static void networkd_reload(void)
{
	int r = sd_bus_call_method_async(bus, NULL, "org.freedesktop.network1", "/org/freedesktop/network1",
					 "org.freedesktop.network1.Manager", "Reload", NULL, NULL, "");
	if (r < 0)
		fprintf(stderr, "tantraos-settingsd: vpn: networkd reload: %s\n", strerror(-r));
}

/* ---------- state ---------- */

static void vpn_changed(const char *a, const char *b, const char *c)
{
	sd_bus_emit_properties_changed(bus, VPN_PATH, VPN_IFACE, a, b, c, NULL);
}

static void set_state(const char *state)
{
	if (strcmp(V.state, state)) {
		V.state = state;
		fprintf(stderr, "tantraos-settingsd: vpn %s %s\n", V.active, state);
		vpn_changed("State", NULL, NULL);
	}
}

/* The newest handshake of any peer, from "wg show tvpn0 latest-handshakes". */
static uint64_t latest_handshake(void)
{
	char out[1024];
	char *argv[] = { "/usr/bin/wg", "show", IFNAME, "latest-handshakes", NULL };
	if (run(argv, out, sizeof(out)) != 0)
		return 0;
	uint64_t best = 0;
	for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n")) {
		char *t = strchr(l, '\t');
		uint64_t v = t ? strtoull(t + 1, NULL, 10) : 0;
		if (v > best)
			best = v;
	}
	return best;
}

static int poll_cb(sd_event_source *s, uint64_t usec, void *data)
{
	(void)data;
	if (!*V.active)
		return 0;
	uint64_t hs = if_nametoindex(IFNAME) ? latest_handshake() : 0;
	if (hs != V.handshake) {
		V.handshake = hs;
		vpn_changed("Handshake", NULL, NULL);
	}
	/* WireGuard keeps a session for 3 minutes and renews it every 2 while
	 * traffic flows; with none for longer, the server is not answering. */
	uint64_t now = (uint64_t)time(NULL);
	if (hs && now - hs < 180) {
		if (V.error[0]) {
			V.error[0] = 0;
			vpn_changed("Error", NULL, NULL);
		}
		set_state("connected");
	} else if (usec - V.connect_started > CREATE_TIMEOUT * 1000000ULL && !if_nametoindex(IFNAME)) {
		if (!V.error[0]) {	/* not the server's fault: say so */
			snprintf(V.error, sizeof(V.error), "The phone could not set up the connection");
			vpn_changed("Error", NULL, NULL);
		}
		set_state("failed");
	}
	else if (usec - V.connect_started > CONNECT_TIMEOUT * 1000000ULL && (!hs || now - hs >= 180))
		set_state(hs ? "connecting" : "failed");
	sd_event_source_set_time(s, usec + 3000000);
	sd_event_source_set_enabled(s, SD_EVENT_ON);
	return 0;
}

static void rules_del(void)
{
	char *v4a[] = { "/sbin/ip", "rule", "del", "pref", RULE_PRIO_MAIN, NULL };
	char *v4b[] = { "/sbin/ip", "rule", "del", "pref", RULE_PRIO_VPN, NULL };
	char *v6a[] = { "/sbin/ip", "-6", "rule", "del", "pref", RULE_PRIO_MAIN, NULL };
	char *v6b[] = { "/sbin/ip", "-6", "rule", "del", "pref", RULE_PRIO_VPN, NULL };
	run(v4a, NULL, 0);
	run(v4b, NULL, 0);
	run(v6a, NULL, 0);
	run(v6b, NULL, 0);
}

static void vpn_down(void)
{
	unlink(NETDEV);
	unlink(NETWORK);
	networkd_reload();
	/* networkd leaves a netdev in place when its file goes */
	if (if_nametoindex(IFNAME)) {
		char *argv[] = { "/sbin/ip", "link", "del", IFNAME, NULL };
		run(argv, NULL, 0);
	}
	rules_del();
}

/* WireGuard may be a module (kernels before 5.6), and the kernel may not load
 * modules by itself (CONFIG_STATIC_USERMODEHELPER, as on the Galaxy M02). Does
 * nothing where it is built in or loaded already. */
static void load_wireguard(void)
{
	char *argv[] = { "/sbin/modprobe", "-q", "wireguard", NULL };
	int r = run(argv, NULL, 0);
	if (r)
		fprintf(stderr, "tantraos-settingsd: vpn: modprobe wireguard failed (%d)\n", r);
}

static int vpn_up(const char *id, const struct profile *p, char *err, size_t en)
{
	struct group *g = getgrnam("systemd-network");
	char *nd = NULL, *nw = NULL;
	size_t ndn = 0, nwn = 0;
	FILE *f;
	int r;

	/* .netdev: the interface, its key and its peers */
	if (!(f = open_memstream(&nd, &ndn)))
		return -ENOMEM;
	fprintf(f, "# TantraOS VPN %s (tantraos-settingsd)\n[NetDev]\nName=" IFNAME "\nKind=wireguard\n"
		   "Description=TantraOS VPN %s\n", id, id);
	if (p->mtu)
		fprintf(f, "MTUBytes=%d\n", p->mtu);
	fprintf(f, "\n[WireGuard]\nPrivateKey=%s\nFirewallMark=" FIREWALL_MARK "\nRouteTable=" ROUTE_TABLE "\n",
		p->private_key);
	if (p->listen_port)
		fprintf(f, "ListenPort=%d\n", p->listen_port);
	for (int i = 0; i < p->npeers; i++) {
		const struct peer *pe = &p->peers[i];
		fprintf(f, "\n[WireGuardPeer]\nPublicKey=%s\nAllowedIPs=%s\n", pe->public_key, pe->allowed_ips);
		if (*pe->preshared_key)
			fprintf(f, "PresharedKey=%s\n", pe->preshared_key);
		if (*pe->endpoint)
			fprintf(f, "Endpoint=%s\n", pe->endpoint);
		if (pe->keepalive)
			fprintf(f, "PersistentKeepalive=%d\n", pe->keepalive);
	}
	fclose(f);

	/* .network: addresses, DNS and wg-quick's two routing rules */
	bool all = all_traffic(p);
	if (!(f = open_memstream(&nw, &nwn))) {
		free(nd);
		return -ENOMEM;
	}
	fprintf(f, "# TantraOS VPN %s (tantraos-settingsd)\n[Match]\nName=" IFNAME "\n\n[Network]\n", id);
	char list[256], *save = NULL;
	snprintf(list, sizeof(list), "%s", p->address);
	for (char *a = strtok_r(list, ", ", &save); a; a = strtok_r(NULL, ", ", &save))
		fprintf(f, "Address=%s\n", a);
	snprintf(list, sizeof(list), "%s", p->dns);
	save = NULL;
	for (char *d = strtok_r(list, ", ", &save); d; d = strtok_r(NULL, ", ", &save)) {
		bool ip = strchr(d, ':') || strspn(d, "0123456789.") == strlen(d);
		fprintf(f, ip ? "DNS=%s\n" : "Domains=%s\n", d);
	}
	if (all && *p->dns) /* all names are looked up through the VPN */
		fprintf(f, "Domains=~.\nDNSDefaultRoute=yes\n");
	fprintf(f, "\n[RoutingPolicyRule]\nFamily=both\nTable=main\nSuppressPrefixLength=0\nPriority=" RULE_PRIO_MAIN "\n"
		   "\n[RoutingPolicyRule]\nFamily=both\nTable=" ROUTE_TABLE "\nFirewallMark=" FIREWALL_MARK "\n"
		   "InvertRule=yes\nPriority=" RULE_PRIO_VPN "\n");
	fclose(f);

	load_wireguard();
	mkdir("/run/systemd", 0755);
	mkdir(RUN_DIR, 0755);
	if (if_nametoindex(IFNAME)) { /* another VPN's interface: its peers would stay */
		char *argv[] = { "/sbin/ip", "link", "del", IFNAME, NULL };
		run(argv, NULL, 0);
	}
	if ((r = write_file(NETDEV, nd, 0640, g ? g->gr_gid : (gid_t)-1)) < 0 ||
	    (r = write_file(NETWORK, nw, 0644, (gid_t)-1)) < 0)
		snprintf(err, en, "Cannot write the network configuration: %s", strerror(-r));
	free(nd);
	free(nw);
	if (r < 0) {
		unlink(NETDEV);
		return r;
	}
	networkd_reload();
	return 0;
}

/* ---------- D-Bus ---------- */

static int get_profiles(sd_bus *b, const char *path, const char *iface, const char *prop,
			sd_bus_message *reply, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)userdata; (void)err;
	int r = sd_bus_message_open_container(reply, 'a', "(ss)");
	if (r < 0)
		return r;
	DIR *d = opendir(VPN_DIR);
	struct dirent *e;
	while (d && (e = readdir(d))) {
		char id[17];
		struct profile p;
		if (strlen(e->d_name) != 21 || strcmp(e->d_name + 16, ".conf"))
			continue;
		memcpy(id, e->d_name, 16);
		id[16] = 0;
		if (load_profile(id, &p) == 0 && (r = sd_bus_message_append(reply, "(ss)", id, p.name)) < 0)
			break;
	}
	if (d)
		closedir(d);
	return r < 0 ? r : sd_bus_message_close_container(reply);
}

static int get_str(sd_bus *b, const char *path, const char *iface, const char *prop,
		   sd_bus_message *reply, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)userdata; (void)err;
	return sd_bus_message_append(reply, "s", !strcmp(prop, "Active") ? V.active
					       : !strcmp(prop, "State") ? V.state : V.error);
}

static int get_handshake(sd_bus *b, const char *path, const char *iface, const char *prop,
			 sd_bus_message *reply, void *userdata, sd_bus_error *err)
{
	(void)b; (void)path; (void)iface; (void)prop; (void)userdata; (void)err;
	return sd_bus_message_append(reply, "t", V.handshake);
}

static int method_import(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *name, *config;
	char msg[160], id[17], path[128];
	uint8_t rnd[8];
	struct profile p;
	int r;
	if ((r = sd_bus_message_read(m, "ss", &name, &config)) < 0)
		return r;
	if (strlen(config) > 16384)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "The configuration is too long");
	if (parse(config, &p, msg, sizeof(msg)) < 0)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, msg);
	if (!*name)
		name = *p.name ? p.name : "VPN";
	if (strlen(name) > 60 || strpbrk(name, "\n\r"))
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "The name is too long");
	DIR *d = opendir(VPN_DIR);
	int n = 0;
	struct dirent *e;
	while (d && (e = readdir(d)))
		n += e->d_name[0] != '.';
	if (d)
		closedir(d);
	if (n >= MAX_PROFILES)
		return sd_bus_error_setf(err, SD_BUS_ERROR_LIMITS_EXCEEDED, "At most %d VPNs", MAX_PROFILES);
	if (getrandom(rnd, sizeof(rnd), 0) != sizeof(rnd))
		return -errno;
	for (int i = 0; i < 8; i++)
		sprintf(id + 2 * i, "%02x", rnd[i]);
	/* the file is the user's text without its own name line, under ours */
	char *body = NULL;
	size_t bn = 0;
	FILE *f = open_memstream(&body, &bn);
	if (!f)
		return -ENOMEM;
	fprintf(f, "# Name = %s\n", name);
	char *copy = strdup(config), *save = NULL;
	for (char *l = copy ? strtok_r(copy, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
		char *t = trim(l);
		if (*t == '#' && !strncasecmp(trim(t + 1), "Name", 4))
			continue;
		fprintf(f, "%s\n", t);
	}
	free(copy);
	fclose(f);
	mkdir("/data/system", 0755);
	mkdir(VPN_DIR, 0700);
	snprintf(path, sizeof(path), VPN_DIR "/%s.conf", id);
	r = write_file(path, body, 0600, (gid_t)-1);
	free(body);
	if (r < 0)
		return sd_bus_error_set_errnof(err, -r, "Cannot save the VPN: %s", strerror(-r));
	fprintf(stderr, "tantraos-settingsd: vpn %s added\n", id);
	vpn_changed("Profiles", NULL, NULL);
	return sd_bus_reply_method_return(m, "s", id);
}

static int method_remove(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *id;
	char path[128];
	int r;
	if ((r = sd_bus_message_read(m, "s", &id)) < 0)
		return r;
	if (!valid_id(id))
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "No such VPN");
	if (!strcmp(id, V.active)) {
		vpn_down();
		V.active[0] = 0;
		V.handshake = 0;
		set_state("off");
		vpn_changed("Active", "Handshake", NULL);
	}
	snprintf(path, sizeof(path), VPN_DIR "/%s.conf", id);
	if (unlink(path) < 0)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "No such VPN");
	fprintf(stderr, "tantraos-settingsd: vpn %s removed\n", id);
	vpn_changed("Profiles", NULL, NULL);
	return sd_bus_reply_method_return(m, "");
}

static int method_details(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *id;
	struct profile p;
	int r;
	if ((r = sd_bus_message_read(m, "s", &id)) < 0)
		return r;
	if (load_profile(id, &p) < 0)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "No such VPN");
	return sd_bus_reply_method_return(m, "ssssb", p.name, p.address, p.dns, p.peers[0].endpoint,
					  (int)all_traffic(&p));
}

static int method_connect(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata;
	const char *id;
	struct profile p;
	int r;
	if ((r = sd_bus_message_read(m, "s", &id)) < 0)
		return r;
	if (load_profile(id, &p) < 0)
		return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "No such VPN");
	V.error[0] = 0;
	if ((r = vpn_up(id, &p, V.error, sizeof(V.error))) < 0) {
		snprintf(V.active, sizeof(V.active), "%s", id);
		set_state("failed");
		vpn_changed("Active", "Error", NULL);
		return sd_bus_error_set(err, SD_BUS_ERROR_FAILED, V.error);
	}
	snprintf(V.active, sizeof(V.active), "%s", id);
	V.handshake = 0;
	sd_event_now(event, CLOCK_MONOTONIC, &V.connect_started);
	V.state = "";
	set_state("connecting");
	vpn_changed("Active", "Handshake", "Error");
	sd_event_source_set_time(poll_timer, V.connect_started + 1000000);
	sd_event_source_set_enabled(poll_timer, SD_EVENT_ON);
	return sd_bus_reply_method_return(m, "");
}

static int method_disconnect(sd_bus_message *m, void *userdata, sd_bus_error *err)
{
	(void)userdata; (void)err;
	if (*V.active) {
		vpn_down();
		fprintf(stderr, "tantraos-settingsd: vpn %s turned off\n", V.active);
		V.active[0] = 0;
		V.handshake = 0;
		set_state("off");
		vpn_changed("Active", "Handshake", NULL);
	}
	sd_event_source_set_enabled(poll_timer, SD_EVENT_OFF);
	return sd_bus_reply_method_return(m, "");
}

#define RO(name, sig, get) \
	SD_BUS_PROPERTY(name, sig, get, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)

static const sd_bus_vtable vpn_vtable[] = {
	SD_BUS_VTABLE_START(0),
	RO("Profiles", "a(ss)", get_profiles),
	RO("Active", "s", get_str),
	RO("State", "s", get_str),
	RO("Handshake", "t", get_handshake),
	RO("Error", "s", get_str),
	SD_BUS_METHOD("Import", "ss", "s", method_import, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Remove", "s", "", method_remove, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Details", "s", "ssssb", method_details, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Connect", "s", "", method_connect, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Disconnect", "", "", method_disconnect, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END,
};

bool vpn_active(void)
{
	return strcmp(V.state, "off") != 0;
}

int vpn_init(sd_bus *b, sd_event *e)
{
	bus = b;
	event = e;
	/* a VPN left on by an earlier run of this service (a restart): turn it
	 * off, so what is on always matches Active */
	if (access(NETDEV, F_OK) == 0 || if_nametoindex(IFNAME))
		vpn_down();
	int r = sd_event_add_time(event, &poll_timer, CLOCK_MONOTONIC, 0, 0, poll_cb, NULL);
	if (r < 0)
		return r;
	sd_event_source_set_enabled(poll_timer, SD_EVENT_OFF);
	return sd_bus_add_object_vtable(bus, NULL, VPN_PATH, VPN_IFACE, vpn_vtable, NULL);
}

void vpn_stop(void)
{
	if (*V.active)
		vpn_down();
}
