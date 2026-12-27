/*
 * tantraos-dev-shell: the shell Terminal starts (M10).
 *
 * With developer mode on, it opens a login shell in Debian: tantraos-devd
 * returns the shell's terminal (a pty) and this program passes keys, output
 * and window size between it and the terminal it runs in. With developer mode
 * off, or if that fails, it becomes the phone's own /bin/sh.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>

#define NAME "org.tantraos.Developer"
#define PATH_ "/org/tantraos/Developer"
#define IFACE "org.tantraos.Developer1"
#define START_WAIT_S 180

static volatile sig_atomic_t resized = 1;

static void on_winch(int sig)
{
	(void)sig;
	resized = 1;
}

static void phone_shell(void)
{
	execl("/bin/sh", "sh", (char *)NULL);
	perror("/bin/sh");
	exit(127);
}

static bool put(int fd, const char *b, size_t n)
{
	while (n) {
		ssize_t w = write(fd, b, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0 && errno == EAGAIN) {
			struct pollfd p = { .fd = fd, .events = POLLOUT };
			poll(&p, 1, 1000);
			continue;
		}
		if (w <= 0)
			return false;
		b += w;
		n -= w;
	}
	return true;
}

/* The pty of a new shell in Debian, or -1. */
static int open_shell(void)
{
	sd_bus *bus = NULL;
	if (sd_bus_open_system(&bus) < 0)
		return -1;
	const char *term = getenv("TERM");
	int fd = -1;
	bool said = false;
	time_t end = time(NULL) + START_WAIT_S;
	for (;;) {
		sd_bus_error e = SD_BUS_ERROR_NULL;
		sd_bus_message *m = NULL;
		int r = sd_bus_call_method(bus, NAME, PATH_, IFACE, "OpenShell", &e, &m, "s", term ? term : "xterm");
		if (r >= 0 && sd_bus_message_read(m, "h", &fd) >= 0)
			fd = fcntl(fd, F_DUPFD_CLOEXEC, 3); /* the message owns the one it carries */
		sd_bus_message_unref(m);
		bool starting = r < 0 && sd_bus_error_has_name(&e, IFACE ".Starting");
		bool off = r < 0 && sd_bus_error_has_name(&e, IFACE ".Off");
		if (r < 0 && !starting && !off)
			fprintf(stderr, "Could not open Debian: %s\n", e.message ? e.message : strerror(-r));
		sd_bus_error_free(&e);
		if (!starting)
			break;
		if (time(NULL) > end) {
			fprintf(stderr, "\nDebian did not start in time.\n");
			break;
		}
		if (!said)
			fprintf(stderr, "Starting Debian...\n");
		said = true;
		usleep(500 * 1000);
	}
	sd_bus_unref(bus);
	return fd;
}

int main(void)
{
	if (!isatty(0) || !isatty(1))
		phone_shell();
	int fd = open_shell();
	if (fd < 0)
		phone_shell();

	struct termios old, raw;
	tcgetattr(0, &old);
	raw = old;
	cfmakeraw(&raw);
	tcsetattr(0, TCSANOW, &raw);
	struct sigaction sa = { .sa_handler = on_winch }; /* no SA_RESTART: wakes poll */
	sigaction(SIGWINCH, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	char buf[16384];
	struct pollfd p[2] = { { .fd = 0, .events = POLLIN }, { .fd = fd, .events = POLLIN } };
	for (;;) {
		if (resized) {
			struct winsize ws;
			resized = 0;
			if (ioctl(0, TIOCGWINSZ, &ws) == 0)
				ioctl(fd, TIOCSWINSZ, &ws);
		}
		/* a second at most, for a resize just before poll */
		if (poll(p, 2, 1000) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (p[1].revents) {
			ssize_t n = read(fd, buf, sizeof(buf));
			if (n > 0 ? !put(1, buf, n) : (n == 0 || (errno != EINTR && errno != EAGAIN)))
				break; /* the shell has ended (EIO), or the terminal is gone */
		}
		if (p[0].revents) {
			ssize_t n = read(0, buf, sizeof(buf));
			if (n > 0 ? !put(fd, buf, n) : (n == 0 || (errno != EINTR && errno != EAGAIN)))
				break; /* the window was closed: closing the pty ends the shell */
		}
	}
	tcsetattr(0, TCSANOW, &old);
	return 0;
}
