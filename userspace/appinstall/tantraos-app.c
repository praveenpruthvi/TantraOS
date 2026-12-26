/*
 * tantraos-app: installs, updates and removes app packages (.tapp).
 *
 *   tantraos-app install FILE.tapp     install, or update an installed app
 *   tantraos-app remove [--keep-data] APP_ID
 *   tantraos-app list                  installed apps: id, version, origin
 *   tantraos-app info FILE.tapp        a package's manifest and signature
 *   tantraos-app preinstall            install or update the apps that came
 *                                      with the system (at every boot)
 *
 * Root only. The package format is described in tools/tapp.py and
 * apps/README.md: a tar archive of manifest, payload.tar.gz and signature,
 * signed with the developer's Ed25519 key, which the manifest carries.
 *
 * Like Linux and Android, any developer key may sign a new app. An update
 * must be signed with the same key as the installed app, so only its
 * developer can replace it, and must have a higher (or the same) version.
 * The id of a system app (/usr/share/applications) cannot be taken.
 *
 * On /data:
 *   /data/apps/<id>/                   the app's files (the payload), owned by
 *                                      root; its sandbox sees them read-only at /app
 *   /data/apps/share/applications/     its .desktop file (the home screen reads it)
 *   /data/apps/db/<id>                 what was installed: Version, Key, Origin, ...
 *   /data/apps/db/<id>.removed         a preinstalled app the user removed;
 *                                      preinstall leaves it out from then on
 *   /data/appdata/<id>/                its data (made by tantraos-app-run),
 *                                      deleted with the app unless --keep-data
 *
 * Packages that come with the system are in /usr/share/tantraos/preinstall;
 * apps installed from there have Origin=preinstall, and the home screen
 * allows their permissions until the user revokes them, as for system apps.
 *
 * The payload is unpacked here, not by tar: only files, folders and links
 * that stay inside the app, every path checked, nothing opened through a link.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <nettle/eddsa.h>
#include <nettle/sha2.h>
#include <zlib.h>

/* ROOT_PREFIX: for tests on a PC (make test-host); empty on the phone */
#ifndef ROOT_PREFIX
#define ROOT_PREFIX ""
#endif
#define APPS_DIR ROOT_PREFIX "/data/apps"
#define DESKTOP_DIR APPS_DIR "/share/applications"
#define DB_DIR APPS_DIR "/db"
#define DATA_DIR ROOT_PREFIX "/data/appdata"
#define SYSTEM_DESKTOP_DIR ROOT_PREFIX "/usr/share/applications"
#define PREINSTALL_DIR ROOT_PREFIX "/usr/share/tantraos/preinstall"
#define MAGIC "TantraOS app package 1"
/* The TantraOS platform level: the libraries apps may link against (apps/README.md) */
#define PLATFORM 1
#define MAX_MANIFEST 4096
/* long long: a 32-bit phone's long cannot hold 2 GB */
#define MAX_PAYLOAD (512LL << 20)
#define MAX_UNPACKED (2048LL << 20)

#if defined(__aarch64__)
#define ARCH "aarch64"
#elif defined(__arm__)
#define ARCH "arm"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#else
#error "unknown CPU"
#endif

struct manifest {
	char id[101], name[101], version[32], arch[16], key[65];
	int format, platform;
};

static const char *prog = "tantraos-app";

static int fail(const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, "%s: ", prog);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	return -1;
}

/* ---------- checks ---------- */

/* reverse DNS: letters, digits, _ and - in two or more dot-separated parts */
static int valid_id(const char *s)
{
	size_t n = strlen(s);
	int dots = 0;
	if (n < 3 || n > 100 || !isalpha((unsigned char)s[0]))
		return 0;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (c == '.') {
			if (s[i + 1] == '.' || s[i + 1] == 0)
				return 0;
			dots++;
		} else if (!isalnum((unsigned char)c) && c != '_' && c != '-')
			return 0;
	}
	return dots > 0;
}

static int valid_version(const char *s)
{
	int parts = 0;
	while (*s) {
		if (!isdigit((unsigned char)*s))
			return 0;
		while (isdigit((unsigned char)*s))
			s++;
		parts++;
		if (*s == '.' && s[1])
			s++;
		else if (*s)
			return 0;
	}
	return parts >= 1 && parts <= 4;
}

/* <0, 0, >0 like strcmp, numerically by part: 1.10 > 1.9, 1.0 == 1 */
static int version_cmp(const char *a, const char *b)
{
	while (*a || *b) {
		unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
		if (x != y)
			return x < y ? -1 : 1;
		if (*a == '.')
			a++;
		if (*b == '.')
			b++;
	}
	return 0;
}

static int hex_decode(const char *hex, uint8_t *out, size_t n)
{
	if (strlen(hex) != 2 * n)
		return -1;
	for (size_t i = 0; i < n; i++) {
		unsigned v;
		if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]) ||
		    sscanf(hex + 2 * i, "%2x", &v) != 1)
			return -1;
		out[i] = v;
	}
	return 0;
}

static void hex_encode(const uint8_t *in, size_t n, char *out)
{
	for (size_t i = 0; i < n; i++)
		sprintf(out + 2 * i, "%02x", in[i]);
}

static int parse_manifest(const char *text, struct manifest *m)
{
	char buf[MAX_MANIFEST + 1];
	memset(m, 0, sizeof(*m));
	snprintf(buf, sizeof(buf), "%s", text);
	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
		char *eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq = 0;
		const char *k = line, *v = eq + 1;
#define STR(key, field) else if (!strcmp(k, key)) snprintf(m->field, sizeof(m->field), "%s", v)
		if (!strcmp(k, "Format"))
			m->format = atoi(v);
		else if (!strcmp(k, "Platform"))
			m->platform = atoi(v);
		STR("Id", id); STR("Name", name); STR("Version", version); STR("Arch", arch); STR("Key", key);
#undef STR
	}
	uint8_t key[ED25519_KEY_SIZE];
	if (m->format != 1)
		return fail("unknown package format %d", m->format);
	if (!valid_id(m->id))
		return fail("bad app id '%s'", m->id);
	if (!m->name[0])
		return fail("%s: no name", m->id);
	if (!valid_version(m->version))
		return fail("%s: bad version '%s'", m->id, m->version);
	if (hex_decode(m->key, key, sizeof(key)))
		return fail("%s: bad key", m->id);
	return 0;
}

/* ---------- reading a package ---------- */

struct package {
	char manifest[MAX_MANIFEST + 1];
	uint8_t signature[ED25519_SIGNATURE_SIZE];
	FILE *f;           /* the package file */
	long payload_at;   /* where payload.tar.gz starts in it */
	long payload_size;
	struct manifest m;
};

/* A ustar header's octal number field */
static long long octal(const char *p, int n)
{
	long long v = 0;
	for (int i = 0; i < n && p[i] && p[i] != ' '; i++) {
		if (p[i] < '0' || p[i] > '7')
			return -1;
		v = v * 8 + (p[i] - '0');
	}
	return v;
}

static int header_ok(const unsigned char *h)
{
	long long sum = octal((const char *)h + 148, 8), s = 0;
	for (int i = 0; i < 512; i++)
		s += (i >= 148 && i < 156) ? ' ' : h[i];
	return sum == s;
}

static int all_zero(const unsigned char *h)
{
	for (int i = 0; i < 512; i++)
		if (h[i])
			return 0;
	return 1;
}

/* Reads a .tapp: exactly manifest, payload.tar.gz, signature, all plain files. */
static int open_package(const char *path, struct package *p)
{
	static const char *const names[] = { "manifest", "payload.tar.gz", "signature" };
	unsigned char h[512];
	memset(p, 0, sizeof(*p));
	p->f = fopen(path, "rb");
	if (!p->f)
		return fail("%s: %s", path, strerror(errno));
	for (int i = 0; i < 3; i++) {
		if (fread(h, 1, 512, p->f) != 512 || all_zero(h) || !header_ok(h))
			return fail("%s: not a TantraOS app package", path);
		long long size = octal((const char *)h + 124, 12);
		if ((h[156] != '0' && h[156] != 0) || h[345] || strncmp((const char *)h, names[i], 100))
			return fail("%s: not a TantraOS app package (member %d)", path, i + 1);
		long at = ftell(p->f);
		if (i == 0) {
			if (size <= 0 || size > MAX_MANIFEST || fread(p->manifest, 1, size, p->f) != (size_t)size)
				return fail("%s: bad manifest", path);
			p->manifest[size] = 0;
			if (strlen(p->manifest) != (size_t)size)
				return fail("%s: bad manifest", path);
		} else if (i == 1) {
			if (size <= 0 || size > MAX_PAYLOAD)
				return fail("%s: bad payload size", path);
			p->payload_at = at;
			p->payload_size = size;
		} else if (size != ED25519_SIGNATURE_SIZE || fread(p->signature, 1, size, p->f) != (size_t)size)
			return fail("%s: bad signature", path);
		if (fseek(p->f, at + (size + 511) / 512 * 512, SEEK_SET))
			return fail("%s: truncated", path);
	}
	return parse_manifest(p->manifest, &p->m);
}

static void close_package(struct package *p)
{
	if (p->f)
		fclose(p->f);
	p->f = NULL;
}

/* Checks the signature over the manifest's and the payload's SHA-256. */
static int verify_package(const char *path, struct package *p)
{
	struct sha256_ctx c;
	uint8_t dm[SHA256_DIGEST_SIZE], dp[SHA256_DIGEST_SIZE], key[ED25519_KEY_SIZE];
	char text[256], hm[65], hp[65];
	unsigned char buf[65536];

	sha256_init(&c);
	sha256_update(&c, strlen(p->manifest), (const uint8_t *)p->manifest);
	sha256_digest(&c, sizeof(dm), dm);
	sha256_init(&c);
	if (fseek(p->f, p->payload_at, SEEK_SET))
		return fail("%s: %s", path, strerror(errno));
	for (long left = p->payload_size; left > 0;) {
		size_t n = fread(buf, 1, left < (long)sizeof(buf) ? (size_t)left : sizeof(buf), p->f);
		if (!n)
			return fail("%s: truncated payload", path);
		sha256_update(&c, n, buf);
		left -= n;
	}
	sha256_digest(&c, sizeof(dp), dp);
	hex_encode(dm, sizeof(dm), hm);
	hex_encode(dp, sizeof(dp), hp);
	snprintf(text, sizeof(text), "%s\n%s\n%s\n", MAGIC, hm, hp);
	hex_decode(p->m.key, key, sizeof(key));
	if (!ed25519_sha512_verify(key, strlen(text), (const uint8_t *)text, p->signature))
		return fail("%s: the signature does not match its key", path);
	return 0;
}

/* ---------- unpacking the payload ---------- */

/* path is relative, has no empty, "." or ".." parts and no odd characters */
static int safe_path(const char *s)
{
	if (!*s || *s == '/' || strlen(s) > 255)
		return 0;
	for (const char *p = s; *p; p++)
		if ((unsigned char)*p < 0x20 || *p == '\\')
			return 0;
	const char *part = s;
	for (;;) {
		const char *end = strchrnul(part, '/');
		size_t n = end - part;
		if (n == 0 || (n == 1 && part[0] == '.') || (n == 2 && part[0] == '.' && part[1] == '.'))
			return 0;
		if (!*end || !end[1])
			return 1; /* a trailing / (directories) is fine */
		part = end + 1;
	}
}

/* A link target: relative and never going up */
static int safe_link(const char *t)
{
	if (!*t || *t == '/')
		return 0;
	const char *part = t;
	for (;;) {
		const char *end = strchrnul(part, '/');
		if (end - part == 2 && part[0] == '.' && part[1] == '.')
			return 0;
		if (!*end)
			return 1;
		part = end + 1;
	}
}

/* Opens the directory that holds path's last part, under root, without
 * following any link. Returns its fd and points *last at the last part. */
static int open_parent(int root, char *path, char **last)
{
	int fd = dup(root);
	char *p = path, *slash;
	while (fd >= 0 && (slash = strchr(p, '/')) && slash[1]) {
		*slash = 0;
		int next = openat(fd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		*slash = '/';
		close(fd);
		fd = next;
		p = slash + 1;
	}
	*last = p;
	return fd;
}

static int gz_read_all(gzFile gz, void *buf, size_t n)
{
	char *b = buf;
	while (n) {
		int r = gzread(gz, b, n > (1u << 30) ? (1u << 30) : (unsigned)n);
		if (r <= 0)
			return -1;
		b += r;
		n -= r;
	}
	return 0;
}

static int gz_skip(gzFile gz, long long n)
{
	char buf[8192];
	while (n > 0) {
		int r = gzread(gz, buf, n > (long)sizeof(buf) ? (int)sizeof(buf) : (int)n);
		if (r <= 0)
			return -1;
		n -= r;
	}
	return 0;
}

/* Unpacks payload.tar.gz (from the package) into the directory root. */
static int unpack(struct package *p, int root, const char *what)
{
	int pfd = dup(fileno(p->f));
	if (pfd < 0 || lseek(pfd, p->payload_at, SEEK_SET) < 0)
		return fail("%s: %s", what, strerror(errno));
	/* gzdopen reads past the payload into the signature member: harmless,
	 * gzip stops at the end of its stream */
	gzFile gz = gzdopen(pfd, "rb");
	if (!gz)
		return fail("%s: cannot read the payload", what);
	unsigned char h[512];
	long long total = 0;
	int ret = -1, files = 0;
	for (;;) {
		if (gz_read_all(gz, h, 512)) {
			fail("%s: payload truncated", what);
			break;
		}
		if (all_zero(h)) {
			ret = 0;
			break;
		}
		if (!header_ok(h)) {
			fail("%s: payload damaged", what);
			break;
		}
		char path[512], target[101];
		char type = h[156];
		long long size = octal((const char *)h + 124, 12), mode = octal((const char *)h + 100, 8);
		if (h[345])
			snprintf(path, sizeof(path), "%.155s/%.100s", (const char *)h + 345, (const char *)h);
		else
			snprintf(path, sizeof(path), "%.100s", (const char *)h);
		snprintf(target, sizeof(target), "%.100s", (const char *)h + 157);
		size_t n = strlen(path);
		while (n > 1 && path[n - 1] == '/')
			path[--n] = 0;
		if (size < 0 || mode < 0 || !safe_path(path)) {
			fail("%s: bad path in payload: %s", what, path);
			break;
		}
		total += size;
		if (total > MAX_UNPACKED || ++files > 100000) {
			fail("%s: payload too large", what);
			break;
		}
		char *last;
		int dir = open_parent(root, path, &last);
		if (dir < 0) {
			fail("%s: %s: no folder for it in the payload", what, path);
			break;
		}
		int ok = 0;
		if (type == '5') {
			struct stat st;
			ok = !mkdirat(dir, last, 0755) ||
			     (errno == EEXIST && !fstatat(dir, last, &st, AT_SYMLINK_NOFOLLOW) && S_ISDIR(st.st_mode));
		} else if (type == '2') {
			ok = safe_link(target) && !symlinkat(target, dir, last);
		} else if (type == '0' || type == 0) {
			int fd = openat(dir, last, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
					(mode & 0111) ? 0755 : 0644);
			if (fd >= 0) {
				char buf[65536];
				long long left = size;
				ok = 1;
				while (ok && left > 0) {
					int r = gzread(gz, buf, left > (long)sizeof(buf) ? (int)sizeof(buf) : (int)left);
					ok = r > 0 && write(fd, buf, r) == r;
					left -= r;
				}
				ok = close(fd) == 0 && ok && gz_skip(gz, (512 - size % 512) % 512) == 0;
				size = 0; /* read already */
			}
		} else {
			fail("%s: %s: only files, folders and links may be in an app", what, path);
			close(dir);
			break;
		}
		if (!ok) {
			fail("%s: cannot unpack %s: %s", what, path, errno ? strerror(errno) : "bad entry");
			close(dir);
			break;
		}
		close(dir);
		if (size > 0 && gz_skip(gz, (size + 511) / 512 * 512)) {
			fail("%s: payload truncated", what);
			break;
		}
	}
	gzclose(gz);
	return ret;
}

/* ---------- files on /data ---------- */

static int rm_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)st; (void)ftw;
	return (flag == FTW_DP ? rmdir(path) : unlink(path)) && errno != ENOENT ? -1 : 0;
}

static int rm_rf(const char *path)
{
	struct stat st;
	if (lstat(path, &st))
		return errno == ENOENT ? 0 : -1;
	return nftw(path, rm_entry, 32, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
}

static int write_file(const char *path, const char *text, mode_t mode)
{
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
	if (fd < 0)
		return -1;
	size_t n = strlen(text);
	int ok = write(fd, text, n) == (ssize_t)n && fsync(fd) == 0;
	ok = close(fd) == 0 && ok;
	if (!ok || rename(tmp, path)) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

/* The installed record of an app, or -1 if it is not installed. */
static int read_db(const char *id, struct manifest *m, char *origin, size_t on)
{
	char path[256], buf[MAX_MANIFEST + 1];
	snprintf(path, sizeof(path), DB_DIR "/%s", id);
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	size_t n = fread(buf, 1, MAX_MANIFEST, f);
	fclose(f);
	buf[n] = 0;
	if (origin) {
		char *o = strstr(buf, "\nOrigin=");
		snprintf(origin, on, "%.*s", o ? (int)strcspn(o + 8, "\n") : 0, o ? o + 8 : "");
	}
	return parse_manifest(buf, m);
}

static int is_system_app(const char *id)
{
	char path[256];
	snprintf(path, sizeof(path), SYSTEM_DESKTOP_DIR "/%s.desktop", id);
	return access(path, F_OK) == 0;
}

/* Reads the app's .desktop file, without the keys only system apps may use
 * (the home screen ignores them anyway). NULL if it has none. */
static char *read_desktop(int root, const char *id)
{
	char rel[256], *text = NULL, *last;
	snprintf(rel, sizeof(rel), "share/applications/%s.desktop", id);
	int dir = open_parent(root, rel, &last);
	int fd = dir >= 0 ? openat(dir, last, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
	if (dir >= 0)
		close(dir);
	FILE *f = fd >= 0 ? fdopen(fd, "r") : NULL;
	if (!f) {
		if (fd >= 0)
			close(fd);
		fail("%s: the app has no share/applications/%s.desktop", id, id);
		return NULL;
	}
	size_t cap = 0, len = 0;
	char line[4096];
	while (len <= 65536 && fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "X-TantraOS-Sandbox", 18) || !strncmp(line, "X-TantraOS-Access", 17) ||
		    !strncmp(line, "TryExec", 7))
			continue;
		size_t n = strlen(line);
		if (len + n + 1 > cap) {
			cap = (len + n + 1) * 2;
			char *t = realloc(text, cap);
			if (!t)
				break;
			text = t;
		}
		memcpy(text + len, line, n + 1);
		len += n;
	}
	fclose(f);
	if (!text)
		fail("%s: empty .desktop file", id);
	return text;
}

/* Fixes owners and modes: everything root's, readable, no set-id bits. */
static int fix_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)ftw;
	if (lchown(path, 0, 0))
		return -1;
	if (flag == FTW_SL)
		return 0;
	return chmod(path, (S_ISDIR(st->st_mode) || (st->st_mode & 0111)) ? 0755 : 0644);
}

static int lock_apps(void)
{
	int fd = open(APPS_DIR "/.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0 || flock(fd, LOCK_EX))
		return fail("cannot lock " APPS_DIR ": %s", strerror(errno));
	return fd;
}

static int prepare_dirs(void)
{
	mkdir(APPS_DIR, 0755);
	mkdir(APPS_DIR "/share", 0755);
	mkdir(DESKTOP_DIR, 0755);
	mkdir(DB_DIR, 0755);
	struct stat st;
	if (stat(DB_DIR, &st) || !S_ISDIR(st.st_mode) || stat(DESKTOP_DIR, &st))
		return fail("cannot make " DB_DIR ": %s", strerror(errno));
	return 0;
}

/* ---------- commands ---------- */

/* Installs or updates. origin: "user" or "preinstall". */
static int install(const char *path, const char *origin)
{
	struct package p;
	struct manifest old;
	char old_origin[32] = "", dest[256], staging[256], prev[256], removed[256];
	int r = -1, installed;

	if (open_package(path, &p) || verify_package(path, &p))
		goto out;
	struct manifest *m = &p.m;
	if (strcmp(m->arch, ARCH)) {
		fail("%s: %s is for %s, this phone is %s", path, m->id, m->arch, ARCH);
		goto out;
	}
	if (m->platform > PLATFORM) {
		fail("%s: %s needs platform %d, this TantraOS has %d: update the system first",
		     path, m->id, m->platform, PLATFORM);
		goto out;
	}
	if (is_system_app(m->id)) {
		fail("%s: %s is a system app", path, m->id);
		goto out;
	}
	installed = read_db(m->id, &old, old_origin, sizeof(old_origin)) == 0;
	if (installed && strcmp(old.key, m->key)) {
		fail("%s: %s is installed with another developer's key; remove it first", path, m->id);
		goto out;
	}
	if (installed && version_cmp(m->version, old.version) < 0) {
		fail("%s: %s %s is older than the installed %s", path, m->id, m->version, old.version);
		goto out;
	}

	snprintf(dest, sizeof(dest), APPS_DIR "/%s", m->id);
	snprintf(staging, sizeof(staging), APPS_DIR "/.new-%s", m->id);
	snprintf(prev, sizeof(prev), APPS_DIR "/.old-%s", m->id);
	rm_rf(staging);
	rm_rf(prev);
	if (mkdir(staging, 0755)) {
		fail("cannot make %s: %s", staging, strerror(errno));
		goto out;
	}
	int root = open(staging, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	char *desktop = NULL;
	if (root < 0 || unpack(&p, root, path) || !(desktop = read_desktop(root, m->id))) {
		if (root >= 0)
			close(root);
		rm_rf(staging);
		goto out;
	}
	close(root);
	if (nftw(staging, fix_entry, 32, FTW_PHYS | FTW_MOUNT)) {
		fail("cannot set owners in %s: %s", staging, strerror(errno));
		rm_rf(staging);
		free(desktop);
		goto out;
	}
	/* swap in: a running copy keeps the old files open until it exits */
	if (rename(dest, prev) && errno != ENOENT) {
		fail("cannot move %s: %s", dest, strerror(errno));
		rm_rf(staging);
		free(desktop);
		goto out;
	}
	if (rename(staging, dest)) {
		fail("cannot install %s: %s", dest, strerror(errno));
		rename(prev, dest);
		rm_rf(staging);
		free(desktop);
		goto out;
	}
	rm_rf(prev);
	char desk_path[256];
	snprintf(desk_path, sizeof(desk_path), DESKTOP_DIR "/%s.desktop", m->id);
	int werr = write_file(desk_path, desktop, 0644);
	free(desktop);
	if (werr) {
		fail("%s: cannot write %s: %s", m->id, desk_path, strerror(errno));
		goto out;
	}

	char record[MAX_MANIFEST + 256], dbpath[256];
	time_t now = time(NULL);
	snprintf(record, sizeof(record), "%sOrigin=%s\nInstalled=%lld\n", p.manifest,
		 /* an app the user installed stays theirs when the system brings a newer copy */
		 installed && !strcmp(old_origin, "user") ? "user" : origin, (long long)now);
	snprintf(dbpath, sizeof(dbpath), DB_DIR "/%s", m->id);
	if (write_file(dbpath, record, 0644)) {
		fail("cannot write %s: %s", dbpath, strerror(errno));
		goto out;
	}
	snprintf(removed, sizeof(removed), DB_DIR "/%s.removed", m->id);
	unlink(removed);
	sync();
	printf("%s %s %s\n", installed ? (version_cmp(m->version, old.version) ? "updated" : "reinstalled")
					: "installed", m->id, m->version);
	r = 0;
out:
	close_package(&p);
	return r;
}

static int remove_app(const char *id, int keep_data)
{
	struct manifest m;
	char origin[32] = "", path[256];
	if (!valid_id(id))
		return fail("bad app id '%s'", id);
	if (read_db(id, &m, origin, sizeof(origin)))
		return fail("%s is not installed%s", id, is_system_app(id) ? " (it is a system app)" : "");
	snprintf(path, sizeof(path), DESKTOP_DIR "/%s.desktop", id);
	unlink(path); /* first, so the home screen drops it */
	snprintf(path, sizeof(path), APPS_DIR "/%s", id);
	if (rm_rf(path))
		return fail("cannot remove %s: %s", path, strerror(errno));
	if (!keep_data) {
		snprintf(path, sizeof(path), DATA_DIR "/%s", id);
		if (rm_rf(path))
			fail("cannot remove %s: %s (the app is removed)", path, strerror(errno));
	}
	if (!strcmp(origin, "preinstall")) {
		char text[40];
		snprintf(text, sizeof(text), "%s\n", m.version);
		snprintf(path, sizeof(path), DB_DIR "/%s.removed", id);
		write_file(path, text, 0644);
	}
	snprintf(path, sizeof(path), DB_DIR "/%s", id);
	unlink(path);
	sync();
	printf("removed %s\n", id);
	return 0;
}

static int db_entry(const struct dirent *d)
{
	return d->d_name[0] != '.' && !strchr(d->d_name, '~') && !strstr(d->d_name, ".removed") &&
	       !strstr(d->d_name, ".new");
}

static int list(void)
{
	struct dirent **ents;
	int n = scandir(DB_DIR, &ents, db_entry, alphasort);
	for (int i = 0; i < n; i++) {
		struct manifest m;
		char origin[32];
		if (!read_db(ents[i]->d_name, &m, origin, sizeof(origin)))
			printf("%-40s %-10s %s\n", m.id, m.version, origin);
		free(ents[i]);
	}
	if (n > 0)
		free(ents);
	return 0;
}

static int info(const char *path)
{
	struct package p;
	int r = open_package(path, &p);
	if (!r) {
		fputs(p.manifest, stdout);
		r = verify_package(path, &p);
		printf("signature: %s\n", r ? "BAD" : "good");
	}
	close_package(&p);
	return r;
}

static int tapp_file(const struct dirent *d)
{
	size_t n = strlen(d->d_name);
	return d->d_name[0] != '.' && n > 5 && !strcmp(d->d_name + n - 5, ".tapp");
}

/* Installs the system's packages that are new or newer than what is
 * installed, except those the user removed. Reads only manifests when there
 * is nothing to do, so it is quick at boot. */
static int preinstall(void)
{
	struct dirent **ents;
	int n = scandir(PREINSTALL_DIR, &ents, tapp_file, alphasort), bad = 0;
	for (int i = 0; i < n; i++) {
		char path[512], removed[256];
		struct package p;
		struct manifest old;
		snprintf(path, sizeof(path), PREINSTALL_DIR "/%s", ents[i]->d_name);
		free(ents[i]);
		if (open_package(path, &p)) {
			close_package(&p);
			bad = 1;
			continue;
		}
		snprintf(removed, sizeof(removed), DB_DIR "/%s.removed", p.m.id);
		int skip = access(removed, F_OK) == 0 ||
			   (read_db(p.m.id, &old, NULL, 0) == 0 && version_cmp(p.m.version, old.version) <= 0);
		close_package(&p);
		if (!skip && install(path, "preinstall"))
			bad = 1;
	}
	if (n > 0)
		free(ents);
	return bad ? -1 : 0;
}

/* A package from the system's own preinstall folder (the user installing
 * again a preinstalled app they removed): it is preinstalled again. */
static int from_system(const char *path)
{
	char real[PATH_MAX];
	size_t n = strlen(PREINSTALL_DIR);
	return realpath(path, real) && !strncmp(real, PREINSTALL_DIR "/", n + 1) && !strchr(real + n + 1, '/');
}

static int usage(void)
{
	fprintf(stderr, "usage: %s install FILE.tapp | remove [--keep-data] APP_ID | list | info FILE.tapp | preinstall\n",
		prog);
	return 2;
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return usage();
	const char *cmd = argv[1];
	if (!strcmp(cmd, "info") && argc == 3)
		return info(argv[2]) ? 1 : 0;
	if (!strcmp(cmd, "list") && argc == 2)
		return list();
	if (geteuid() != 0) {
		fprintf(stderr, "%s: only root installs or removes apps\n", prog);
		return 1;
	}
	umask(022);
	int r;
	if (strcmp(cmd, "install") && strcmp(cmd, "remove") && strcmp(cmd, "preinstall"))
		return usage();
	if (prepare_dirs())
		return 1;
	int lock = lock_apps();
	if (lock < 0)
		return 1;
	if (!strcmp(cmd, "install") && argc == 3)
		r = install(argv[2], from_system(argv[2]) ? "preinstall" : "user");
	else if (!strcmp(cmd, "remove") && argc == 3)
		r = remove_app(argv[2], 0);
	else if (!strcmp(cmd, "remove") && argc == 4 && !strcmp(argv[2], "--keep-data"))
		r = remove_app(argv[3], 1);
	else if (!strcmp(cmd, "preinstall") && argc == 2)
		r = preinstall();
	else
		r = usage();
	close(lock);
	return r ? 1 : 0;
}
