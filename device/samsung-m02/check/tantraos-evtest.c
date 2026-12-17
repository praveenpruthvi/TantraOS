/*
 * tantraos-evtest: input devices for tantraos-check.
 *
 *   tantraos-evtest caps NAME
 *       For the first input device called NAME: "keys=116,114 mt=1 direct=1"
 *       (keys: those of KEY_POWER, KEY_VOLUMEDOWN, KEY_VOLUMEUP it has; mt:
 *       multitouch positions; direct: a touchscreen). Exit 1 if there is none.
 *   tantraos-evtest watch SECONDS NAME...
 *       Prints events from the devices called NAME for SECONDS:
 *       "key CODE VALUE" (1 press, 0 release) and "touch X Y" (a finger down).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define BITS_PER_LONG (8 * sizeof(long))
#define NLONGS(n) ((n) / BITS_PER_LONG + 1)
#define TEST(bit, arr) (((arr)[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1)
#define MAXDEV 16

static int open_named(const char *name, int *fds, int max)
{
	int n = 0;
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	while (d && (e = readdir(d)) && n < max) {
		char p[300], nm[256] = "";
		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (ioctl(fd, EVIOCGNAME(sizeof(nm)), nm) >= 0 && !strcmp(nm, name))
			fds[n++] = fd;
		else
			close(fd);
	}
	if (d)
		closedir(d);
	return n;
}

static int caps(const char *name)
{
	int fd;
	if (open_named(name, &fd, 1) < 1)
		return 1;
	unsigned long keys[NLONGS(KEY_MAX)] = { 0 }, abs[NLONGS(ABS_MAX)] = { 0 },
		      props[NLONGS(INPUT_PROP_MAX)] = { 0 };
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs);
	ioctl(fd, EVIOCGPROP(sizeof(props)), props);
	static const int want[] = { KEY_POWER, KEY_VOLUMEDOWN, KEY_VOLUMEUP };
	printf("keys=");
	const char *sep = "";
	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++)
		if (TEST(want[i], keys)) {
			printf("%s%d", sep, want[i]);
			sep = ",";
		}
	printf(" mt=%d direct=%d\n", (int)(TEST(ABS_MT_POSITION_X, abs) && TEST(ABS_MT_POSITION_Y, abs)),
	       (int)TEST(INPUT_PROP_DIRECT, props));
	close(fd);
	return 0;
}

static int watch(int secs, char **names, int nnames)
{
	int fds[MAXDEV], n = 0;
	for (int i = 0; i < nnames && n < MAXDEV; i++)
		n += open_named(names[i], fds + n, MAXDEV - n);
	if (!n)
		return 1;
	struct pollfd pfd[MAXDEV];
	int x[MAXDEV] = { 0 }, y[MAXDEV] = { 0 }, down[MAXDEV] = { 0 };
	for (int i = 0; i < n; i++)
		pfd[i] = (struct pollfd){ .fd = fds[i], .events = POLLIN };
	struct timespec t0, t;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &t);
		long left = secs * 1000L - ((t.tv_sec - t0.tv_sec) * 1000L + (t.tv_nsec - t0.tv_nsec) / 1000000);
		if (left <= 0 || poll(pfd, n, (int)left) < 0)
			break;
		for (int i = 0; i < n; i++) {
			struct input_event ev[32];
			ssize_t r;
			if (!(pfd[i].revents & POLLIN))
				continue;
			while ((r = read(fds[i], ev, sizeof(ev))) > 0)
				for (size_t k = 0; k < (size_t)r / sizeof(ev[0]); k++) {
					struct input_event *e = &ev[k];
					if (e->type == EV_KEY && e->code == BTN_TOUCH)
						down[i] = e->value ? 2 : 0; /* report at the next SYN */
					else if (e->type == EV_KEY && e->value != 2)
						printf("key %d %d\n", e->code, e->value);
					else if (e->type == EV_ABS && e->code == ABS_MT_POSITION_X)
						x[i] = e->value;
					else if (e->type == EV_ABS && e->code == ABS_MT_POSITION_Y)
						y[i] = e->value;
					else if (e->type == EV_SYN && e->code == SYN_REPORT && down[i] == 2) {
						printf("touch %d %d\n", x[i], y[i]);
						down[i] = 1;
					}
				}
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "caps"))
		return caps(argv[2]);
	if (argc >= 4 && !strcmp(argv[1], "watch"))
		return watch(atoi(argv[2]), argv + 3, argc - 3);
	fprintf(stderr, "usage: tantraos-evtest caps NAME | watch SECONDS NAME...\n");
	return 2;
}
