/*
 * tantraos-pin: set and check the lock-screen PIN.
 *
 *   tantraos-pin status          prints "none" or "set", plus "wait N" during a lockout
 *   tantraos-pin set             stdin: new PIN (if a PIN is set: current PIN, then new PIN)
 *   tantraos-pin check           stdin: PIN. Prints "ok", "wrong" or "wait N" (seconds)
 *   tantraos-pin clear           stdin: current PIN. Removes the PIN
 *
 * PINs are 4-16 digits and are read from stdin, never from the command line
 * (other processes can read command lines). The PIN is stored as an argon2id
 * hash (memory-hard, so guessing is slow even with the file) in
 * /data/system/lock/pin, mode 0600, directory 0700.
 *
 * Wrong guesses are counted in /data/system/lock/attempts. After every 5th
 * wrong guess in a row, checks are refused for 30 s, doubling each time, up to
 * one hour. A correct PIN resets the count. During a lockout even the correct
 * PIN is refused.
 *
 * Exit status: 0 ok, 1 wrong PIN or bad input, 2 locked out, 3 internal error.
 *
 * TANTRAOS_LOCK_DIR overrides the directory (for tests on a host).
 */
#define _GNU_SOURCE
#include <argon2.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_DIR "/data/system/lock"
#define PIN_MIN 4
#define PIN_MAX 16

/* argon2id cost: 32 MiB of memory, 3 passes. Fits a 2 GB phone and takes
 * well under a second on a phone CPU. The parameters are stored in the hash
 * string, so changing them later keeps old hashes valid. */
#define T_COST 3
#define M_COST_KIB (32 * 1024)
#define PARALLELISM 1
#define SALT_LEN 16
#define HASH_LEN 32

#define LOCKOUT_EVERY 5
#define LOCKOUT_BASE_S 30
#define LOCKOUT_MAX_S 3600

enum { EXIT_OK = 0, EXIT_WRONG = 1, EXIT_LOCKED = 2, EXIT_ERROR = 3 };

static char dir[256], pin_path[300], attempts_path[300], lock_path[300];

static void die(const char *what)
{
	fprintf(stderr, "tantraos-pin: %s: %s\n", what, strerror(errno));
	exit(EXIT_ERROR);
}

/* Read one line of digits from stdin into buf. Returns 0 if it is a valid PIN. */
static int read_pin(char *buf, size_t size)
{
	if (!fgets(buf, size, stdin))
		return -1;
	buf[strcspn(buf, "\r\n")] = 0;
	size_t n = strlen(buf);
	if (n < PIN_MIN || n > PIN_MAX)
		return -1;
	for (size_t i = 0; i < n; i++)
		if (buf[i] < '0' || buf[i] > '9')
			return -1;
	return 0;
}

/* Write data to path atomically (temp file, fsync, rename). */
static void write_file(const char *path, const char *data)
{
	char tmp[320];
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		die(tmp);
	size_t len = strlen(data);
	if (write(fd, data, len) != (ssize_t)len || fsync(fd) < 0)
		die(tmp);
	close(fd);
	if (rename(tmp, path) < 0)
		die(path);
	int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd >= 0) {
		fsync(dfd);
		close(dfd);
	}
}

static int read_file(const char *path, char *buf, size_t size)
{
	FILE *f = fopen(path, "re");
	if (!f)
		return -1;
	size_t n = fread(buf, 1, size - 1, f);
	fclose(f);
	buf[n] = 0;
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

static int pin_is_set(void)
{
	return access(pin_path, F_OK) == 0;
}

/* attempts file: "<wrong guesses in a row> <locked until, unix seconds>" */
static void load_attempts(long *failures, long *until)
{
	char buf[64];
	*failures = 0;
	*until = 0;
	if (read_file(attempts_path, buf, sizeof(buf)) == 0)
		sscanf(buf, "%ld %ld", failures, until);
}

static long lockout_left(void)
{
	long failures, until;
	load_attempts(&failures, &until);
	long left = until - (long)time(NULL);
	return left > 0 ? left : 0;
}

static int verify(const char *pin)
{
	char encoded[256];
	if (read_file(pin_path, encoded, sizeof(encoded)) < 0)
		return 0;
	return argon2id_verify(encoded, pin, strlen(pin)) == ARGON2_OK;
}

/* Check a PIN with lockout accounting. Prints the result; returns exit status. */
static int check_pin(const char *pin)
{
	long left = lockout_left();
	if (left > 0) {
		printf("wait %ld\n", left);
		return EXIT_LOCKED;
	}
	if (verify(pin)) {
		unlink(attempts_path);
		printf("ok\n");
		return EXIT_OK;
	}
	long failures, until;
	load_attempts(&failures, &until);
	failures++;
	until = 0;
	if (failures % LOCKOUT_EVERY == 0) {
		long secs = LOCKOUT_BASE_S;
		for (long i = failures / LOCKOUT_EVERY; i > 1 && secs < LOCKOUT_MAX_S; i--)
			secs *= 2;
		if (secs > LOCKOUT_MAX_S)
			secs = LOCKOUT_MAX_S;
		until = (long)time(NULL) + secs;
	}
	char buf[64];
	snprintf(buf, sizeof(buf), "%ld %ld\n", failures, until);
	write_file(attempts_path, buf);
	if (until)
		printf("wait %ld\n", until - (long)time(NULL));
	else
		printf("wrong\n");
	return until ? EXIT_LOCKED : EXIT_WRONG;
}

static void store_pin(const char *pin)
{
	unsigned char salt[SALT_LEN];
	if (getrandom(salt, sizeof(salt), 0) != sizeof(salt))
		die("getrandom");
	size_t len = argon2_encodedlen(T_COST, M_COST_KIB, PARALLELISM, SALT_LEN, HASH_LEN, Argon2_id);
	char *encoded = malloc(len + 2);
	if (!encoded)
		die("malloc");
	int rc = argon2id_hash_encoded(T_COST, M_COST_KIB, PARALLELISM, pin, strlen(pin),
				       salt, sizeof(salt), HASH_LEN, encoded, len);
	if (rc != ARGON2_OK) {
		fprintf(stderr, "tantraos-pin: argon2: %s\n", argon2_error_message(rc));
		exit(EXIT_ERROR);
	}
	strcat(encoded, "\n");
	write_file(pin_path, encoded);
	free(encoded);
	unlink(attempts_path);
}

static void usage(void)
{
	fprintf(stderr, "usage: tantraos-pin status|set|check|clear   (PINs are read from stdin)\n");
	exit(EXIT_ERROR);
}

int main(int argc, char **argv)
{
	if (argc != 2)
		usage();
	const char *d = getenv("TANTRAOS_LOCK_DIR");
	snprintf(dir, sizeof(dir), "%s", d && *d ? d : DEFAULT_DIR);
	snprintf(pin_path, sizeof(pin_path), "%s/pin", dir);
	snprintf(attempts_path, sizeof(attempts_path), "%s/attempts", dir);
	snprintf(lock_path, sizeof(lock_path), "%s/.lock", dir);

	umask(077);
	if (mkdir(dir, 0700) < 0 && errno != EEXIST)
		die(dir);
	/* one tantraos-pin at a time, so attempt counting cannot be raced */
	int lfd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lfd < 0 || flock(lfd, LOCK_EX) < 0)
		die(lock_path);

	char pin[64] = "", pin2[64] = "";
	int rc = EXIT_OK;
	const char *cmd = argv[1];

	if (!strcmp(cmd, "status")) {
		long left = lockout_left();
		printf("%s\n", pin_is_set() ? "set" : "none");
		if (left)
			printf("wait %ld\n", left);
	} else if (!strcmp(cmd, "check")) {
		if (!pin_is_set()) {
			printf("none\n");
			rc = EXIT_OK;
		} else if (read_pin(pin, sizeof(pin)) < 0) {
			printf("wrong\n");
			rc = EXIT_WRONG;
		} else {
			rc = check_pin(pin);
		}
	} else if (!strcmp(cmd, "set")) {
		if (pin_is_set()) {
			if (read_pin(pin, sizeof(pin)) < 0) {
				fprintf(stderr, "tantraos-pin: current PIN needed first\n");
				rc = EXIT_WRONG;
				goto out;
			}
			rc = check_pin(pin);
			if (rc != EXIT_OK)
				goto out;
		}
		if (read_pin(pin2, sizeof(pin2)) < 0) {
			fprintf(stderr, "tantraos-pin: a PIN is %d to %d digits\n", PIN_MIN, PIN_MAX);
			rc = EXIT_WRONG;
			goto out;
		}
		store_pin(pin2);
		printf("set\n");
		rc = EXIT_OK;
	} else if (!strcmp(cmd, "clear")) {
		if (!pin_is_set()) {
			printf("none\n");
		} else if (read_pin(pin, sizeof(pin)) < 0) {
			printf("wrong\n");
			rc = EXIT_WRONG;
		} else if ((rc = check_pin(pin)) == EXIT_OK) {
			if (unlink(pin_path) < 0)
				die(pin_path);
			printf("none\n");
		}
	} else {
		usage();
	}
out:
	explicit_bzero(pin, sizeof(pin));
	explicit_bzero(pin2, sizeof(pin2));
	fflush(stdout);
	return rc;
}
