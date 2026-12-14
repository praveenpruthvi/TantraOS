/*
 * Encrypted user storage for tantraos-pin (PLAN.md M3.3).
 *
 * /data/user (documents) and /data/appdata (apps' private data) are fscrypt
 * v2 directories (AES-256-XTS contents, AES-256-CTS names) under one 64-byte
 * storage key. The key is never stored as is: storage.key holds it XORed
 * with argon2id(PIN + device secret, salt), plus the key's identifier, which
 * the kernel recomputes when the key is added, so a wrong unwrap is caught.
 * Without a PIN the PIN is empty: the key then depends on the device secret
 * only, but it still stays out of the kernel until the first unlock.
 *
 * After boot the key is not in the kernel: the folders cannot be read, and
 * names show as random text. The first unlock (tantraos-pin check, or unlock
 * when there is no PIN) adds it until the next boot.
 *
 * The device secret (device.key, 32 random bytes) stands in for a
 * hardware-bound key: on a phone it must come from the TEE or keystore
 * (PLAN.md M7.6), so that the wrapped key cannot be attacked off the device.
 */
#define _GNU_SOURCE
#include <argon2.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fscrypt.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "storage.h"

#define KEY_LEN 64
#define SECRET_LEN 32
#define SALT_LEN 16
#define T_COST 3
#define M_COST_KIB (32 * 1024)
#define DATA "/data"
#define OWNER "user"

static const char *const roots[] = { "/data/user", "/data/appdata", NULL };
static const char *const user_dirs[] = { "Documents", "Downloads", "Music", "Pictures", "Videos", NULL };

struct wrapped {
	unsigned char salt[SALT_LEN], key[KEY_LEN], id[FSCRYPT_KEY_IDENTIFIER_SIZE];
	int with_pin; /* 0: wrapped with the empty PIN */
};

static char key_path[300], secret_path[300];

static void paths(const char *lockdir)
{
	snprintf(key_path, sizeof(key_path), "%s/storage.key", lockdir);
	snprintf(secret_path, sizeof(secret_path), "%s/device.key", lockdir);
}

static void warn(const char *what)
{
	fprintf(stderr, "tantraos-pin: storage: %s: %s\n", what, strerror(errno));
}

static void hex(char *out, const unsigned char *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		sprintf(out + 2 * i, "%02x", b[i]);
}

static int unhex(unsigned char *b, const char *s, size_t n)
{
	if (strlen(s) != 2 * n)
		return -1;
	for (size_t i = 0; i < n; i++)
		if (sscanf(s + 2 * i, "%2hhx", &b[i]) != 1)
			return -1;
	return 0;
}

static int save_file(const char *path, const void *data, size_t len)
{
	char tmp[320];
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	int ok = write(fd, data, len) == (ssize_t)len && fsync(fd) == 0;
	close(fd);
	if (!ok || rename(tmp, path) < 0) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

/* The device secret; made on first use. */
static int device_secret(unsigned char s[SECRET_LEN])
{
	int fd = open(secret_path, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		int ok = read(fd, s, SECRET_LEN) == SECRET_LEN;
		close(fd);
		return ok ? 0 : -1;
	}
	if (getrandom(s, SECRET_LEN, 0) != SECRET_LEN || save_file(secret_path, s, SECRET_LEN) < 0) {
		warn(secret_path);
		return -1;
	}
	return 0;
}

/* pad = argon2id(pin || device secret, salt), KEY_LEN bytes */
static int derive_pad(const char *pin, const unsigned char salt[SALT_LEN], unsigned char pad[KEY_LEN])
{
	unsigned char secret[SECRET_LEN], pwd[64 + SECRET_LEN];
	size_t pl = strlen(pin);
	if (pl > 64 || device_secret(secret) < 0)
		return -1;
	memcpy(pwd, pin, pl);
	memcpy(pwd + pl, secret, SECRET_LEN);
	int rc = argon2id_hash_raw(T_COST, M_COST_KIB, 1, pwd, pl + SECRET_LEN, salt, SALT_LEN, pad, KEY_LEN);
	explicit_bzero(secret, sizeof(secret));
	explicit_bzero(pwd, sizeof(pwd));
	if (rc != ARGON2_OK) {
		fprintf(stderr, "tantraos-pin: storage: argon2: %s\n", argon2_error_message(rc));
		return -1;
	}
	return 0;
}

static int load_wrapped(struct wrapped *w)
{
	char line[512], salt[64], key[160], id[64], mode[8];
	FILE *f = fopen(key_path, "re");
	if (!f)
		return -1;
	int ok = fgets(line, sizeof(line), f) && sscanf(line, "v1 %63s %159s %63s %7s", salt, key, id, mode) == 4 &&
		 unhex(w->salt, salt, SALT_LEN) == 0 && unhex(w->key, key, KEY_LEN) == 0 &&
		 unhex(w->id, id, sizeof(w->id)) == 0;
	fclose(f);
	w->with_pin = !strcmp(mode, "pin");
	explicit_bzero(line, sizeof(line));
	return ok ? 0 : -1;
}

/* Wraps key under pin (with a new salt) and stores it with its identifier. */
static int store_wrapped(const unsigned char key[KEY_LEN], const unsigned char *id, const char *pin)
{
	struct wrapped w;
	unsigned char pad[KEY_LEN];
	char line[512], s[2 * SALT_LEN + 1], k[2 * KEY_LEN + 1], i[2 * FSCRYPT_KEY_IDENTIFIER_SIZE + 1];
	if (getrandom(w.salt, SALT_LEN, 0) != SALT_LEN || derive_pad(pin, w.salt, pad) < 0)
		return -1;
	for (int j = 0; j < KEY_LEN; j++)
		w.key[j] = key[j] ^ pad[j];
	hex(s, w.salt, SALT_LEN);
	hex(k, w.key, KEY_LEN);
	hex(i, id, FSCRYPT_KEY_IDENTIFIER_SIZE);
	int n = snprintf(line, sizeof(line), "v1 %s %s %s %s\n", s, k, i, pin[0] ? "pin" : "none");
	int r = save_file(key_path, line, n);
	explicit_bzero(pad, sizeof(pad));
	if (r < 0)
		warn(key_path);
	return r;
}

/* Adds key to the /data file system. Fills id with the identifier the kernel computed. */
static int add_key(const unsigned char key[KEY_LEN], unsigned char id[FSCRYPT_KEY_IDENTIFIER_SIZE])
{
	unsigned char buf[sizeof(struct fscrypt_add_key_arg) + KEY_LEN];
	struct fscrypt_add_key_arg *a = (void *)buf;
	memset(buf, 0, sizeof(buf));
	a->key_spec.type = FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
	a->raw_size = KEY_LEN;
	memcpy(a->raw, key, KEY_LEN);
	int fd = open(DATA, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int r = fd >= 0 ? ioctl(fd, FS_IOC_ADD_ENCRYPTION_KEY, a) : -1;
	if (r < 0)
		warn("add key");
	else
		memcpy(id, a->key_spec.u.identifier, FSCRYPT_KEY_IDENTIFIER_SIZE);
	if (fd >= 0)
		close(fd);
	explicit_bzero(buf, sizeof(buf));
	return r;
}

static void remove_key(const unsigned char id[FSCRYPT_KEY_IDENTIFIER_SIZE])
{
	struct fscrypt_remove_key_arg a = { 0 };
	a.key_spec.type = FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
	memcpy(a.key_spec.u.identifier, id, FSCRYPT_KEY_IDENTIFIER_SIZE);
	int fd = open(DATA, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0 || ioctl(fd, FS_IOC_REMOVE_ENCRYPTION_KEY, &a) < 0)
		warn("remove key");
	if (fd >= 0)
		close(fd);
}

/* 1 if the key is in the kernel, 0 if not, -1 on error */
static int key_present(const unsigned char id[FSCRYPT_KEY_IDENTIFIER_SIZE])
{
	struct fscrypt_get_key_status_arg a = { 0 };
	a.key_spec.type = FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
	memcpy(a.key_spec.u.identifier, id, FSCRYPT_KEY_IDENTIFIER_SIZE);
	int fd = open(DATA, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int r = fd >= 0 ? ioctl(fd, FS_IOC_GET_ENCRYPTION_KEY_STATUS, &a) : -1;
	if (fd >= 0)
		close(fd);
	return r < 0 ? -1 : a.status == FSCRYPT_KEY_STATUS_PRESENT;
}

/* Unwraps the storage key with pin (ignored if it was wrapped without one) and
 * checks it against the stored identifier by adding it to the kernel. */
static int unwrap_and_add(const char *pin, unsigned char key[KEY_LEN], struct wrapped *w)
{
	unsigned char pad[KEY_LEN], id[FSCRYPT_KEY_IDENTIFIER_SIZE];
	if (load_wrapped(w) < 0 || derive_pad(w->with_pin ? pin : "", w->salt, pad) < 0)
		return -1;
	for (int j = 0; j < KEY_LEN; j++)
		key[j] = w->key[j] ^ pad[j];
	explicit_bzero(pad, sizeof(pad));
	if (add_key(key, id) < 0)
		return -1;
	if (memcmp(id, w->id, sizeof(id))) { /* not our key: take it out again */
		remove_key(id);
		fprintf(stderr, "tantraos-pin: storage: the key does not match\n");
		return -1;
	}
	return 0;
}

static int dir_empty(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	int empty = 1;
	while (d && (e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
			empty = 0;
	if (d)
		closedir(d);
	return empty;
}

static int set_policy(const char *path, const unsigned char id[FSCRYPT_KEY_IDENTIFIER_SIZE])
{
	struct fscrypt_policy_v2 p = {
		.version = FSCRYPT_POLICY_V2,
		.contents_encryption_mode = FSCRYPT_MODE_AES_256_XTS,
		.filenames_encryption_mode = FSCRYPT_MODE_AES_256_CTS,
		.flags = FSCRYPT_POLICY_FLAGS_PAD_32,
	};
	memcpy(p.master_key_identifier, id, FSCRYPT_KEY_IDENTIFIER_SIZE);
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int r = fd >= 0 ? ioctl(fd, FS_IOC_SET_ENCRYPTION_POLICY, &p) : -1;
	if (r < 0)
		warn(path);
	if (fd >= 0)
		close(fd);
	return r;
}

/* 1 if path is an fscrypt directory, 0 if not */
static int encrypted(const char *path)
{
	struct fscrypt_get_policy_ex_arg a = { .policy_size = sizeof(a.policy) };
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int r = fd >= 0 ? ioctl(fd, FS_IOC_GET_ENCRYPTION_POLICY_EX, &a) : -1;
	if (fd >= 0)
		close(fd);
	return r == 0;
}

/* Makes the encrypted folders that are missing (the key must be in the kernel). */
static void ensure_roots(const unsigned char id[FSCRYPT_KEY_IDENTIFIER_SIZE])
{
	struct passwd *pw = getpwnam(OWNER);
	uid_t uid = pw ? pw->pw_uid : 1000;
	gid_t gid = pw ? pw->pw_gid : 1000;
	for (int i = 0; roots[i]; i++) {
		const char *r = roots[i];
		if (encrypted(r))
			continue;
		if (access(r, F_OK) == 0 && !dir_empty(r)) { /* from an older build: keep it aside */
			char aside[300];
			snprintf(aside, sizeof(aside), "%s.unencrypted-%ld", r, (long)time(NULL));
			if (rename(r, aside) < 0) {
				warn(r);
				continue;
			}
			fprintf(stderr, "tantraos-pin: storage: unencrypted %s moved to %s\n", r, aside);
		}
		if (mkdir(r, 0700) < 0 && errno != EEXIST) {
			warn(r);
			continue;
		}
		if (set_policy(r, id) < 0)
			continue;
		if (chown(r, uid, gid) < 0 || chmod(r, !strcmp(r, "/data/appdata") ? 0711 : 0700) < 0)
			warn(r);
		if (!strcmp(r, "/data/user"))
			for (int j = 0; user_dirs[j]; j++) {
				char p[300];
				snprintf(p, sizeof(p), "%s/%s", r, user_dirs[j]);
				if (mkdir(p, 0755) == 0 && (chown(p, uid, gid) < 0 || chmod(p, 0755) < 0))
					warn(p); /* chmod: the umask is not 022 at boot */
			}
		fprintf(stderr, "tantraos-pin: storage: %s is encrypted\n", r);
	}
}

int storage_setup(const char *lockdir)
{
	unsigned char key[KEY_LEN], id[FSCRYPT_KEY_IDENTIFIER_SIZE];
	struct wrapped w;
	paths(lockdir);
	if (access(key_path, F_OK) == 0) {
		/* set up before: only folders added since (or an unfinished first boot) */
		int missing = 0;
		for (int i = 0; roots[i]; i++)
			missing |= !encrypted(roots[i]);
		if (!missing || load_wrapped(&w) < 0 || w.with_pin)
			return 0; /* with a PIN: made at the first unlock instead */
		if (unwrap_and_add("", key, &w) < 0)
			return -1;
		ensure_roots(w.id);
		remove_key(w.id);
		explicit_bzero(key, sizeof(key));
		return 0;
	}
	/* first boot: a new storage key, wrapped without a PIN until one is set */
	if (getrandom(key, KEY_LEN, 0) != KEY_LEN || add_key(key, id) < 0)
		return -1;
	ensure_roots(id);
	int r = store_wrapped(key, id, "");
	explicit_bzero(key, sizeof(key));
	remove_key(id); /* locked until the first unlock */
	if (r == 0)
		fprintf(stderr, "tantraos-pin: storage: key made; locked until the first unlock\n");
	return r;
}

int storage_unlock(const char *lockdir, const char *pin)
{
	unsigned char key[KEY_LEN];
	struct wrapped w;
	paths(lockdir);
	if (access(key_path, F_OK) < 0)
		return 0; /* no encrypted storage (yet) */
	if (load_wrapped(&w) == 0 && key_present(w.id) == 1)
		return 0;
	int r = unwrap_and_add(pin, key, &w);
	if (r == 0) {
		ensure_roots(w.id);
		/* set up before the PIN existed: wrap it with the PIN now that it is known */
		if (!w.with_pin && pin[0])
			store_wrapped(key, w.id, pin);
		fprintf(stderr, "tantraos-pin: storage: unlocked\n");
	}
	explicit_bzero(key, sizeof(key));
	return r;
}

int storage_rewrap(const char *lockdir, const char *old_pin, const char *new_pin)
{
	unsigned char key[KEY_LEN];
	struct wrapped w;
	paths(lockdir);
	if (access(key_path, F_OK) < 0)
		return 0;
	if (unwrap_and_add(old_pin, key, &w) < 0) /* also unlocks: the user just proved the PIN */
		return -1;
	ensure_roots(w.id);
	int r = store_wrapped(key, w.id, new_pin);
	explicit_bzero(key, sizeof(key));
	return r;
}

int storage_lock(const char *lockdir)
{
	struct wrapped w;
	paths(lockdir);
	if (load_wrapped(&w) < 0)
		return -1;
	remove_key(w.id); /* files still open stay readable until closed */
	return key_present(w.id) == 0 ? 0 : -1;
}

const char *storage_state(const char *lockdir)
{
	struct wrapped w;
	paths(lockdir);
	if (load_wrapped(&w) < 0)
		return "none";
	int p = key_present(w.id);
	return p == 1 ? "unlocked" : p == 0 ? "locked" : "unknown";
}
