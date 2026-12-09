// SPDX-License-Identifier: GPL-2.0
/*
 * PID 1 of the SM-T515 first-boot test (initramfs, built into the kernel).
 *
 * It reports what the mainline kernel found, on the screen (the console is
 * the framebuffer), and never writes to the eMMC except for one case:
 *
 *   - Memory, CPUs, device tree model and command line.
 *   - The eMMC partitions, by name.
 *   - misc: if the bootloader control block says "boot-recovery", that
 *     command is cleared, so the next boot goes to Android rather than back
 *     into this kernel (the volume keys cannot be relied on to escape).
 *   - Input devices, then every key press as it happens.
 *
 * Power key, or 10 minutes without one: reboot, which starts Android again.
 *
 * Built static (no libraries in the initramfs).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define REBOOT_AFTER_S	600
#define MAX_INPUTS	16

static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
}

static int read_file(const char *path, char *buf, size_t len)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = 0;
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == 0))
		buf[--n] = 0;
	return (int)n;
}

static long meminfo_kb(const char *key)
{
	char line[256];
	FILE *f = fopen("/proc/meminfo", "re");
	long v = -1;
	if (!f)
		return -1;
	size_t kl = strlen(key);
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, key, kl) && line[kl] == ':') {
			v = strtol(line + kl + 1, NULL, 10);
			break;
		}
	fclose(f);
	return v;
}

static double uptime_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void system_info(void)
{
	struct utsname u;
	char buf[1024];

	uname(&u);
	say("\n==== TantraOS first boot test, SM-T515 (gta3xl) ====\n");
	say("kernel   %s %s\n", u.release, u.machine);
	if (read_file("/proc/device-tree/model", buf, sizeof buf) >= 0)
		say("model    %s\n", buf);
	say("memory   %ld MB total, %ld MB available\n",
	    meminfo_kb("MemTotal") / 1024, meminfo_kb("MemAvailable") / 1024);
	say("cpus     %ld online\n", sysconf(_SC_NPROCESSORS_ONLN));
	if (read_file("/proc/cmdline", buf, sizeof buf) >= 0)
		say("cmdline  %s\n", buf);
}

/* PARTNAME of a block device, from its uevent file */
static int partname(const char *dev, char *out, size_t len)
{
	char path[300], buf[1024];
	snprintf(path, sizeof path, "/sys/class/block/%s/uevent", dev);
	if (read_file(path, buf, sizeof buf) < 0)
		return -1;
	char *p = strstr(buf, "PARTNAME=");
	if (!p)
		return -1;
	p += 9;
	size_t n = strcspn(p, "\n");
	if (n >= len)
		n = len - 1;
	memcpy(out, p, n);
	out[n] = 0;
	return 0;
}

static int by_name(const struct dirent **a, const struct dirent **b)
{
	return strverscmp((*a)->d_name, (*b)->d_name);
}

static int skip_dots(const struct dirent *d)
{
	return d->d_name[0] != '.';
}

/* Lists the partitions; returns 1 and fills misc_dev if one is named "misc". */
static int partitions(char *misc_dev, size_t len)
{
	struct dirent **ents;
	int found = 0;

	/* The eMMC is probed asynchronously: give it up to 15 s. */
	for (int i = 0; i < 150 && access("/sys/class/block/mmcblk0", F_OK); i++)
		usleep(100 * 1000);
	int n = scandir("/sys/class/block", &ents, skip_dots, by_name);
	if (n < 0) {
		say("block    cannot list /sys/class/block: %s\n", strerror(errno));
		return 0;
	}
	say("block    %d devices\n", n);
	for (int i = 0; i < n; i++) {
		char path[300], size[32] = "?", name[64] = "";
		snprintf(path, sizeof path, "/sys/class/block/%s/size", ents[i]->d_name);
		read_file(path, size, sizeof size);
		partname(ents[i]->d_name, name, sizeof name);
		say("  %-12s %8lld MB  %s\n", ents[i]->d_name, atoll(size) / 2048, name);
		if (!found && !strcasecmp(name, "misc")) {
			snprintf(misc_dev, len, "/dev/%s", ents[i]->d_name);
			found = 1;
		}
		free(ents[i]);
	}
	free(ents);
	return found;
}

/*
 * The bootloader control block starts misc: a 32-byte command, then status
 * and recovery fields. Only "boot-recovery" is cleared, and only the command.
 */
static void check_misc(const char *dev)
{
	char cmd[32], shown[33];
	int fd = open(dev, O_RDWR | O_CLOEXEC | O_SYNC);
	if (fd < 0) {
		say("misc     %s: %s\n", dev, strerror(errno));
		return;
	}
	if (pread(fd, cmd, sizeof cmd, 0) != sizeof cmd) {
		say("misc     %s: cannot read\n", dev);
		close(fd);
		return;
	}
	for (int i = 0; i < 32; i++)
		shown[i] = isprint((unsigned char)cmd[i]) ? cmd[i] : (cmd[i] ? '.' : 0);
	shown[32] = 0;
	say("misc     %s command \"%s\"\n", dev, shown);
	if (!strncmp(cmd, "boot-recovery", 13)) {
		memset(cmd, 0, sizeof cmd);
		if (pwrite(fd, cmd, sizeof cmd, 0) == sizeof cmd && fsync(fd) == 0)
			say("misc     cleared: the next boot starts Android\n");
		else
			say("misc     could not clear it: %s\n", strerror(errno));
	}
	close(fd);
}

static void do_reboot(const char *why)
{
	say("\n%s: rebooting to Android in 3 s\n", why);
	sync();
	sleep(3);
	reboot(RB_AUTOBOOT);
	say("reboot failed: %s. Hold Power + Volume Down to restart.\n", strerror(errno));
	for (;;)
		pause();
}

static const char *key_name(int code)
{
	switch (code) {
	case KEY_POWER:		return "Power";
	case KEY_VOLUMEUP:	return "Volume Up";
	case KEY_VOLUMEDOWN:	return "Volume Down";
	default:		return "key";
	}
}

static void input_loop(void)
{
	struct pollfd pfd[MAX_INPUTS];
	int n = 0;

	usleep(500 * 1000);	/* let gpio-keys register */
	for (int i = 0; i < 32 && n < MAX_INPUTS; i++) {
		char path[32], name[128] = "?";
		snprintf(path, sizeof path, "/dev/input/event%d", i);
		int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGNAME(sizeof name), name);
		say("input    %s: %s\n", path, name);
		pfd[n].fd = fd;
		pfd[n].events = POLLIN;
		n++;
	}
	if (!n)
		say("input    no input devices\n");
	say("\nPress Power to reboot to Android (automatic after %d min).\n"
	    "Volume keys are only reported.\n\n", REBOOT_AFTER_S / 60);

	double deadline = uptime_s() + REBOOT_AFTER_S, next_beat = uptime_s() + 60;
	for (;;) {
		double now = uptime_s();
		if (now >= deadline)
			do_reboot("10 minutes");
		if (now >= next_beat) {
			say("[%6.0f s] alive, %ld MB available\n", now,
			    meminfo_kb("MemAvailable") / 1024);
			next_beat += 60;
		}
		if (poll(pfd, n, 1000) <= 0)
			continue;
		for (int i = 0; i < n; i++) {
			struct input_event ev;
			if (!(pfd[i].revents & POLLIN))
				continue;
			while (read(pfd[i].fd, &ev, sizeof ev) == sizeof ev) {
				if (ev.type != EV_KEY || ev.value == 2)
					continue;
				say("[%6.1f s] %s (%d) %s\n", uptime_s(), key_name(ev.code), ev.code,
				    ev.value ? "down" : "up");
				if (ev.code == KEY_POWER && ev.value == 1)
					do_reboot("Power pressed");
			}
		}
	}
}

int main(void)
{
	char misc[300];

	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);

	system_info();
	if (partitions(misc, sizeof misc))
		check_misc(misc);
	else
		say("misc     no partition named misc\n");
	input_loop();
	return 0;
}
