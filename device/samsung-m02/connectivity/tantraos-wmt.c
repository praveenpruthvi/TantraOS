// SPDX-License-Identifier: GPL-2.0
/*
 * tantraos-wmt: start MediaTek's connectivity system (WMT) on the MT6739
 * without Android's wmt_loader and wmt_launcher, then switch Wi-Fi on/off.
 *
 *   tantraos-wmt daemon     loader + launcher: registers the connectivity
 *                           drivers, then answers the kernel's requests
 *                           (patch search) until stopped
 *   tantraos-wmt wifi-on    calibration data (NVRAM) and MAC address to the
 *                           Wi-Fi driver, then power on: wlan0 appears
 *   tantraos-wmt wifi-off
 *   tantraos-wmt list-patches  what "srh_patch" would send (no device needed)
 *
 * Written from the kernel side of the interface in Samsung's 4.14 source
 * (drivers/misc/mediatek/connectivity: wmt_detect.c, wmt_dev.c, wmt_ctrl.c,
 * wmt_cdev_wifi.c). Kernel interface, as used here:
 *   /dev/wmtdetect  GET_SOC_CHIP_ID, SET_CHIP_ID, DO_MODULE_INIT(chip id)
 *   /dev/stpwmt     TELL_CHIPID, WMT_CFG_NAME, SET_STP_MODE, then text
 *                   commands from the kernel (read) answered "ok" (write);
 *                   "srh_patch" is answered with SET_PATCH_NUM and one
 *                   SET_PATCH_INFO per patch file
 *   /dev/wmtWifi    "WR-BUF:NVRAM" + data, then "1" (on) or "0" (off)
 * Patch files carry their order and load address in the 4 bytes at offset
 * 24: high nibble of byte 0 = number of patches, low nibble = order, bytes
 * 1-3 = address (byte 0 of the address is 0).
 *
 * The phone's calibration lives on its nvdata partition and its MAC address
 * on efs; both are mounted read-only without journal replay ("noload") and
 * never written.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define DETECT_MAGIC 'w'
#define COMBO_IOCTL_SET_CHIP_ID _IOW(DETECT_MAGIC, 1, int)
#define COMBO_IOCTL_GET_SOC_CHIP_ID _IOR(DETECT_MAGIC, 3, int)
#define COMBO_IOCTL_DO_MODULE_INIT _IOR(DETECT_MAGIC, 4, int)
#define COMBO_IOCTL_MODULE_CLEANUP _IOR(DETECT_MAGIC, 5, int)

#define WMT_MAGIC 0xa0
#define WMT_IOCTL_SET_STP_MODE _IOW(WMT_MAGIC, 5, int)
#define WMT_IOCTL_SET_LAUNCHER_KILL _IOW(WMT_MAGIC, 13, int)
#define WMT_IOCTL_SET_PATCH_NUM _IOW(WMT_MAGIC, 14, int)
#define WMT_IOCTL_SET_PATCH_INFO _IOW(WMT_MAGIC, 15, char *)
#define WMT_IOCTL_WMT_CFG_NAME _IOWR(WMT_MAGIC, 21, char *)
#define WMT_IOCTL_WMT_TELL_CHIPID _IOW(WMT_MAGIC, 23, int)

#define STP_BTIF_FULL 0x3	/* SoC: the common interface is BTIF */
#define WMT_FM_COMM 0x2
#define NAME_MAX_K 255		/* the kernel copies NAME_MAX bytes */
#define MAX_PATCHES 8

struct wmt_patch_info {		/* WMT_PATCH_INFO in wmt_lib.h */
	uint32_t seq;
	uint8_t addr[4];
	char name[256];
};

static const char *fw_dir = "/lib/firmware";
static const char *patch_prefix = "ROMv2_lm_patch_";
static const char *cfg_name = "WMT_SOC.cfg";
static volatile sig_atomic_t stopping;

static void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static int open_wait(const char *path, int flags, int tries)
{
	int fd;

	while ((fd = open(path, flags | O_CLOEXEC)) < 0 && tries-- > 0)
		usleep(100000);
	if (fd < 0)
		say("cannot open %s: %s", path, strerror(errno));
	return fd;
}

/* Tell systemd (Type=notify) that the launcher is ready. */
static void notify_ready(void)
{
	const char *path = getenv("NOTIFY_SOCKET");
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	socklen_t len;
	int fd;

	if (!path || (path[0] != '/' && path[0] != '@') || strlen(path) >= sizeof(sa.sun_path))
		return;
	strcpy(sa.sun_path, path);
	if (path[0] == '@')
		sa.sun_path[0] = '\0';		/* abstract socket */
	len = offsetof(struct sockaddr_un, sun_path) + strlen(path);
	fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return;
	sendto(fd, "READY=1", 7, 0, (struct sockaddr *)&sa, len);
	close(fd);
}

/* ---- wmt_loader's part ---- */

static int load_drivers(void)
{
	int fd = open_wait("/dev/wmtdetect", O_RDWR, 100), chip, ret;

	if (fd < 0)
		return -1;
	chip = ioctl(fd, COMBO_IOCTL_GET_SOC_CHIP_ID, 0);
	if (chip <= 0) {
		say("no SoC chip id (%d)", chip);
		close(fd);
		return -1;
	}
	say("chip 0x%04x", chip);
	ioctl(fd, COMBO_IOCTL_SET_CHIP_ID, chip);
	/*
	 * As wmt_loader does: first take down the detect driver, which holds
	 * the SDIO driver name "mtk_sdio_client". Without this the common
	 * driver's own registration fails (EBUSY), the init stops before Wi-Fi,
	 * Bluetooth, GPS and FM, and it cannot be retried until a reboot.
	 */
	ret = ioctl(fd, COMBO_IOCTL_MODULE_CLEANUP, chip);
	if (ret) {
		say("detect driver cleanup failed (%d)", ret);
		close(fd);
		return -1;
	}
	ret = ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, chip);
	close(fd);
	/*
	 * The kernel adds up the drivers' results: on this phone the GPS driver
	 * returns -EBUSY (its device is already registered) while Wi-Fi and
	 * Bluetooth come up. wmt_loader logs it and goes on; so do we. If the
	 * common driver itself failed, opening /dev/stpwmt fails next.
	 */
	if (ret)
		say("connectivity driver init returned %d (some drivers did not start)", ret);
	return chip;
}

/* ---- wmt_launcher's part ---- */

static int read_patch(const char *dir, const char *name, struct wmt_patch_info *p,
		      int *count)
{
	char path[512];
	uint8_t hdr[28];
	int fd, n;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	n = read(fd, hdr, sizeof(hdr));
	close(fd);
	if (n != sizeof(hdr))
		return -1;
	memset(p, 0, sizeof(*p));
	p->seq = hdr[24] & 0x0f;
	p->addr[0] = 0;
	p->addr[1] = hdr[25];
	p->addr[2] = hdr[26];
	p->addr[3] = hdr[27];
	snprintf(p->name, sizeof(p->name), "%s", name);
	*count = hdr[24] >> 4;
	return 0;
}

static int search_patches(int wmt, int dry_run)
{
	static int num_sent;
	struct wmt_patch_info info[MAX_PATCHES];
	int found = 0, num = 0, i;
	size_t plen = strlen(patch_prefix);
	struct dirent *de;
	DIR *d = opendir(fw_dir);

	if (!d) {
		say("cannot read %s: %s", fw_dir, strerror(errno));
		return -1;
	}
	while ((de = readdir(d)) && found < MAX_PATCHES) {
		size_t len = strlen(de->d_name);
		int n;

		if (strncmp(de->d_name, patch_prefix, plen) || len < 8 ||
		    strcmp(de->d_name + len - 8, "_hdr.bin"))
			continue;
		if (read_patch(fw_dir, de->d_name, &info[found], &n))
			continue;
		if (num && n != num)
			say("%s: says %d patches, others say %d", de->d_name, n, num);
		num = n;
		found++;
	}
	closedir(d);
	if (!found || found != num) {
		say("found %d patch file(s) %s*_hdr.bin in %s, expected %d", found,
		    patch_prefix, fw_dir, num);
		return -1;
	}
	if (!num_sent && !dry_run) {
		if (ioctl(wmt, WMT_IOCTL_SET_PATCH_NUM, num)) {
			say("SET_PATCH_NUM %d: %s", num, strerror(errno));
			return -1;
		}
		num_sent = 1;
	}
	for (i = 0; i < found; i++) {
		say("patch %u: %s at %02x%02x%02x%02x", info[i].seq, info[i].name,
		    info[i].addr[0], info[i].addr[1], info[i].addr[2], info[i].addr[3]);
		if (dry_run)
			continue;
		if (ioctl(wmt, WMT_IOCTL_SET_PATCH_INFO, &info[i])) {
			say("SET_PATCH_INFO %s: %s", info[i].name, strerror(errno));
			return -1;
		}
	}
	return 0;
}

static void on_signal(int sig)
{
	(void)sig;
	stopping = 1;
}

static int daemon_main(void)
{
	char name[NAME_MAX_K + 1] = { 0 }, cmd[NAME_MAX_K + 1];
	struct sigaction sa = { .sa_handler = on_signal };
	int chip = load_drivers(), wmt;

	if (chip < 0)
		return 1;
	wmt = open_wait("/dev/stpwmt", O_RDWR | O_NOCTTY, 100);
	if (wmt < 0)
		return 1;
	ioctl(wmt, WMT_IOCTL_WMT_TELL_CHIPID, chip);
	snprintf(name, sizeof(name), "%s", cfg_name);
	if (ioctl(wmt, WMT_IOCTL_WMT_CFG_NAME, name))
		say("WMT_CFG_NAME: %s", strerror(errno));
	if (ioctl(wmt, WMT_IOCTL_SET_STP_MODE, (WMT_FM_COMM << 4) | STP_BTIF_FULL)) {
		say("SET_STP_MODE: %s", strerror(errno));
		return 1;
	}
	ioctl(wmt, WMT_IOCTL_SET_LAUNCHER_KILL, 0);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	say("ready");
	notify_ready();

	while (!stopping) {
		struct pollfd p = { .fd = wmt, .events = POLLIN };
		const char *resp = "ok";
		ssize_t n;

		if (poll(&p, 1, -1) < 0) {
			if (errno == EINTR)
				continue;
			say("poll: %s", strerror(errno));
			break;
		}
		n = read(wmt, cmd, sizeof(cmd) - 1);
		if (n <= 0)
			continue;
		cmd[n] = '\0';
		say("kernel asks: %s", cmd);
		if (!strcmp(cmd, "srh_patch")) {
			if (search_patches(wmt, 0))
				resp = "fail";
		} else if (strcmp(cmd, "update_patch_version")) {
			/* srh_rom_patch, open_stp/close_stp, baud_*: not used on the MT6739 */
			resp = "fail";
		}
		if (write(wmt, resp, strlen(resp)) < 0)
			say("answer: %s", strerror(errno));
	}
	/* as Android's launcher on exit: block STP traffic from a dead launcher */
	ioctl(wmt, WMT_IOCTL_SET_LAUNCHER_KILL, 1);
	close(wmt);
	return 0;
}

/* ---- Wi-Fi power ---- */

/* Read a file from a partition mounted read-only for the moment. */
static ssize_t read_from_part(const char *label, const char *file, char *buf, size_t size)
{
	const char *mnt = "/run/tantraos-wmt/part";
	char dev[128], path[256];
	ssize_t n = -1;
	int fd;

	snprintf(dev, sizeof(dev), "/dev/disk/by-partlabel/%s", label);
	if (access(dev, F_OK))
		return -1;
	mkdir("/run/tantraos-wmt", 0700);
	mkdir(mnt, 0700);
	if (mount(dev, mnt, "ext4", MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC,
		  "noload")) {
		say("mount %s read-only: %s", label, strerror(errno));
		return -1;
	}
	snprintf(path, sizeof(path), "%s/%s", mnt, file);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		n = read(fd, buf, size);
		close(fd);
	}
	umount(mnt);
	return n;
}

static ssize_t read_file(const char *path, char *buf, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, size);
	close(fd);
	return n;
}

static int write_str(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC), ok;

	if (fd < 0)
		return -1;
	ok = write(fd, s, strlen(s)) == (ssize_t)strlen(s);
	close(fd);
	return ok ? 0 : -1;
}

static int wifi_on(void)
{
	char buf[12 + 4096], mac[32] = { 0 }, path[256];
	ssize_t n;
	int fd = open_wait("/dev/wmtWifi", O_RDWR, 100), i;

	if (fd < 0)
		return 1;

	/* calibration: the phone's own copy, else the factory default */
	memcpy(buf, "WR-BUF:NVRAM", 12);
	n = read_from_part("nvdata", "APCFG/APRDEB/WIFI", buf + 12, sizeof(buf) - 12);
	if (n > 0) {
		say("calibration from nvdata (%zd bytes)", n);
	} else {
		snprintf(path, sizeof(path), "%s/WIFI", fw_dir);
		n = read_file(path, buf + 12, sizeof(buf) - 12);
		if (n > 0)
			say("calibration: factory default %s (%zd bytes)", path, n);
	}
	if (n > 0 && write(fd, buf, n + 12) != n + 12)
		say("NVRAM to driver: %s", strerror(errno));

	/* Samsung keeps the MAC address on efs, as text */
	n = read_from_part("efs", "wifi/.mac.info", mac, sizeof(mac) - 1);
	if (n >= 17) {
		mac[17] = '\0';
		if (write_str("/sys/wifi/mac_addr", mac))
			say("MAC address to driver: %s", strerror(errno));
	}

	if (write(fd, "1", 1) != 1) {
		say("Wi-Fi power on: %s", strerror(errno));
		close(fd);
		return 1;
	}
	close(fd);
	for (i = 0; i < 100; i++) {
		if (!access("/sys/class/net/wlan0", F_OK)) {
			say("wlan0 up");
			return 0;
		}
		usleep(100000);
	}
	say("Wi-Fi powered on, but no wlan0 after 10 s");
	return 1;
}

static int wifi_off(void)
{
	return write_str("/dev/wmtWifi", "0") ? 1 : 0;
}

int main(int argc, char **argv)
{
	const char *env;

	if ((env = getenv("TANTRAOS_WMT_FW_DIR")))
		fw_dir = env;
	if ((env = getenv("TANTRAOS_WMT_PATCH_PREFIX")))
		patch_prefix = env;
	setvbuf(stderr, NULL, _IOLBF, 0);
	if (argc == 2 && !strcmp(argv[1], "daemon"))
		return daemon_main();
	if (argc == 2 && !strcmp(argv[1], "wifi-on"))
		return wifi_on();
	if (argc == 2 && !strcmp(argv[1], "wifi-off"))
		return wifi_off();
	if (argc == 2 && !strcmp(argv[1], "list-patches"))
		return search_patches(-1, 1) ? 1 : 0;
	fprintf(stderr, "usage: tantraos-wmt daemon|wifi-on|wifi-off|list-patches\n");
	return 2;
}
