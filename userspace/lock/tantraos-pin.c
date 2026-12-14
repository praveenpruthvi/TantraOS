/*
 * tantraos-pin: set and check the lock-screen PIN.
 *
 *   tantraos-pin status          prints "none" or "set", plus "wait N" during a lockout,
 *                                then "storage locked|unlocked|none"
 *   tantraos-pin set             stdin: new PIN (if a PIN is set: current PIN, then new PIN)
 *   tantraos-pin check           stdin: PIN. Prints "ok", "wrong" or "wait N" (seconds);
 *                                without a PIN prints "none". Either way a right answer
 *                                also unlocks the encrypted storage (M3.3, storage.c)
 *   tantraos-pin clear           stdin: current PIN. Removes the PIN
 *   tantraos-pin storage-setup   (root, at boot) makes the storage key and encrypted folders
 *   tantraos-pin storage-lock    (root) takes the storage key out of the kernel again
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
 *
 * Who runs it (M3.1): the PIN files are root's. Run by anyone else (the home
 * screen and Settings run as "user"), tantraos-pin is only a client: it passes
 * the command, stdin, stdout and exit status through /run/tantraos-pin.sock to
 * "tantraos-pin --serve", which systemd starts as root for each connection
 * (tantraos-pin.socket). So the hash cannot be read and the lockout cannot be
 * skipped by the user's own processes.
 */
#define _GNU_SOURCE
#include <argon2.h>
#include "storage.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_DIR "/data/system/lock"
#define SOCKET_PATH "/run/tantraos-pin.sock"
#define STATUS_MARK "\036status " /* last line from the server: exit status */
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

static int run(const char *cmd);

static void usage(void)
{
	fprintf(stderr, "usage: tantraos-pin status|set|check|clear   (PINs are read from stdin)\n");
	exit(EXIT_ERROR);
}

static int valid_cmd(const char *cmd)
{
	return !strcmp(cmd, "status") || !strcmp(cmd, "check") || !strcmp(cmd, "set") || !strcmp(cmd, "clear");
}

/* Client: relay cmd, stdin and stdout through the socket; exit with the server's status. */
static int client(const char *cmd)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", SOCKET_PATH);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
		die(SOCKET_PATH);
	char line[32];
	int n = snprintf(line, sizeof(line), "%s\n", cmd);
	if (write(fd, line, n) != n)
		die("write");
	static char out[4096];
	size_t olen = 0;
	int in_open = 1;
	for (;;) {
		struct pollfd p[2] = { { .fd = fd, .events = POLLIN }, { .fd = 0, .events = POLLIN } };
		if (poll(p, in_open ? 2 : 1, -1) < 0) {
			if (errno == EINTR)
				continue;
			die("poll");
		}
		if (in_open && p[1].revents) {
			char buf[256];
			ssize_t r = read(0, buf, sizeof(buf));
			if (r <= 0) {
				shutdown(fd, SHUT_WR);
				in_open = 0;
			} else if (write(fd, buf, r) != r) {
				die("write");
			}
		}
		if (p[0].revents) {
			ssize_t r = read(fd, out + olen, sizeof(out) - 1 - olen);
			if (r < 0)
				die("read");
			if (r == 0 || (olen += r) >= sizeof(out) - 1)
				break;
		}
	}
	out[olen] = 0;
	char *mark = strstr(out, STATUS_MARK);
	if (!mark) {
		fprintf(stderr, "tantraos-pin: no answer from the PIN service\n");
		return EXIT_ERROR;
	}
	fwrite(out, 1, mark - out, stdout);
	return atoi(mark + strlen(STATUS_MARK));
}

/* Server (stdin and stdout are the client's connection): read the command
 * line, run it in a child, then send its exit status. */
static int serve(void)
{
	char cmd[16];
	size_t n = 0;
	for (;;) { /* byte by byte, so the PIN lines stay unread for the command */
		char c;
		if (read(0, &c, 1) != 1 || c == '\n')
			break;
		if (n < sizeof(cmd) - 1)
			cmd[n++] = c;
	}
	cmd[n] = 0;
	int rc = EXIT_ERROR;
	if (valid_cmd(cmd)) {
		fflush(stdout);
		pid_t pid = fork();
		if (pid == 0)
			_exit(run(cmd));
		int st;
		if (pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st))
			rc = WEXITSTATUS(st);
	} else {
		fprintf(stderr, "tantraos-pin: bad command from client\n");
	}
	printf(STATUS_MARK "%d\n", rc);
	fflush(stdout);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc != 2)
		usage();
	if (!strcmp(argv[1], "--serve"))
		return serve();
	if (!strcmp(argv[1], "storage-lock") && geteuid() == 0) {
		const char *d = getenv("TANTRAOS_LOCK_DIR");
		snprintf(dir, sizeof(dir), "%s", d && *d ? d : DEFAULT_DIR);
		return storage_lock(dir) < 0 ? EXIT_ERROR : EXIT_OK;
	}
	if (!strcmp(argv[1], "storage-setup") && geteuid() == 0) { /* local only, never through the socket */
		const char *d = getenv("TANTRAOS_LOCK_DIR");
		snprintf(dir, sizeof(dir), "%s", d && *d ? d : DEFAULT_DIR);
		umask(077);
		mkdir("/data/system", 0755); /* made by tmpfiles later on the very first boot */
		if (mkdir(dir, 0700) < 0 && errno != EEXIST)
			die(dir);
		return storage_setup(dir) < 0 ? EXIT_ERROR : EXIT_OK;
	}
	if (!valid_cmd(argv[1]))
		usage();
	if (geteuid() != 0 && !getenv("TANTRAOS_LOCK_DIR"))
		return client(argv[1]);
	return run(argv[1]);
}

static int run(const char *cmd)
{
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

	if (!strcmp(cmd, "status")) {
		long left = lockout_left();
		printf("%s\n", pin_is_set() ? "set" : "none");
		if (left)
			printf("wait %ld\n", left);
		printf("storage %s\n", storage_state(dir));
	} else if (!strcmp(cmd, "check")) {
		if (!pin_is_set()) {
			/* read what the client sent anyway: unread input would reset the socket */
			(void)read_pin(pin, sizeof(pin));
			explicit_bzero(pin, sizeof(pin));
			if (storage_unlock(dir, "") < 0)
				fprintf(stderr, "tantraos-pin: could not unlock the storage\n");
			printf("none\n");
			rc = EXIT_OK;
		} else if (read_pin(pin, sizeof(pin)) < 0) {
			printf("wrong\n");
			rc = EXIT_WRONG;
		} else if ((rc = check_pin(pin)) == EXIT_OK && storage_unlock(dir, pin) < 0) {
			fprintf(stderr, "tantraos-pin: could not unlock the storage\n");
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
		/* the storage key follows the PIN: wrap it again first, so the two never disagree */
		if (storage_rewrap(dir, pin, pin2) < 0) {
			fprintf(stderr, "tantraos-pin: could not wrap the storage key with the new PIN\n");
			rc = EXIT_ERROR;
			goto out;
		}
		store_pin(pin2);
		printf("set\n");
		rc = EXIT_OK;
	} else if (!strcmp(cmd, "clear")) {
		if (!pin_is_set()) {
			(void)read_pin(pin, sizeof(pin));
			explicit_bzero(pin, sizeof(pin));
			printf("none\n");
		} else if (read_pin(pin, sizeof(pin)) < 0) {
			printf("wrong\n");
			rc = EXIT_WRONG;
		} else if ((rc = check_pin(pin)) == EXIT_OK) {
			if (storage_rewrap(dir, pin, "") < 0) {
				fprintf(stderr, "tantraos-pin: could not rewrap the storage key\n");
				rc = EXIT_ERROR;
				goto out;
			}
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
