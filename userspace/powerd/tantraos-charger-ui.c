/*
 * tantraos-charger-ui: what the screen shows in charger mode.
 *
 * Charger mode (tantraos-charger.target) is the boot a phone's bootloader
 * makes when a charger is plugged into a phone that is off. No compositor
 * runs then, so this draws straight to the display with DRM (a dumb buffer
 * and cairo): a battery that fills with the charge level, with an animation
 * while charging, the percentage, and how to start the phone. After a few
 * seconds the screen turns off; a press of the power key shows it again.
 * tantraos-powerd --charger does the rest (hold power to start the phone,
 * unplug to turn it off).
 *
 * Without a DRM display it blanks the framebuffer, as charger mode did
 * before, and exits.
 *
 * Environment (for tests): TANTRAOS_CHARGER_SHOW_S, seconds the screen
 * stays on (default 10).
 */
#define _GNU_SOURCE
#include <cairo.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define PS "/sys/class/power_supply"
#define FONT "DejaVu Sans"
#define FPS 15
#define CYCLE_S 1.6          /* one sweep of the charging animation */
#define MAX_KEYS 8

static struct {
	int fd;
	uint32_t conn, crtc, fb, handle, pitch, dpms_prop;
	drmModeModeInfo mode;
	uint8_t *map;
	size_t size;
	int w, h;
	bool on;
} D = { .fd = -1 };

static struct {
	int level;           /* -1: no battery */
	char status[64];     /* "Charging", "Full", "Discharging", "Not charging" */
	bool plugged;
} B;

static volatile sig_atomic_t quit;

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int read_line(const char *path, char *buf, size_t n)
{
	FILE *f = fopen(path, "re");
	if (!f)
		return -1;
	if (!fgets(buf, (int)n, f)) {
		fclose(f);
		return -1;
	}
	fclose(f);
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

/* The battery's level and status, and whether a charger is online. */
static void read_battery(void)
{
	DIR *d = opendir(PS);
	struct dirent *e;
	char p[PATH_MAX], v[64];

	B.level = -1;
	B.status[0] = 0;
	B.plugged = false;
	while (d && (e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		snprintf(p, sizeof(p), PS "/%s/type", e->d_name);
		if (read_line(p, v, sizeof(v)) < 0)
			continue;
		if (!strcmp(v, "Battery")) {
			if (B.level >= 0)
				continue; /* the first battery */
			snprintf(p, sizeof(p), PS "/%s/capacity", e->d_name);
			if (read_line(p, v, sizeof(v)) == 0)
				B.level = atoi(v) < 0 ? 0 : atoi(v) > 100 ? 100 : atoi(v);
			snprintf(p, sizeof(p), PS "/%s/status", e->d_name);
			if (read_line(p, v, sizeof(v)) == 0)
				snprintf(B.status, sizeof(B.status), "%s", v);
		} else {
			snprintf(p, sizeof(p), PS "/%s/online", e->d_name);
			if (read_line(p, v, sizeof(v)) == 0 && atoi(v) > 0)
				B.plugged = true;
		}
	}
	if (d)
		closedir(d);
	if (!strcmp(B.status, "Charging") || !strcmp(B.status, "Full"))
		B.plugged = true;
}

/* ---------- display ---------- */

static void fb_blank(int value)
{
	DIR *d = opendir("/sys/class/graphics");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (strncmp(e->d_name, "fb", 2))
			continue;
		char p[PATH_MAX];
		snprintf(p, sizeof(p), "/sys/class/graphics/%s/blank", e->d_name);
		FILE *f = fopen(p, "we");
		if (f) {
			fprintf(f, "%d\n", value);
			fclose(f);
		}
	}
	if (d)
		closedir(d);
}

static int drm_open(void)
{
	drmModeRes *res = NULL;
	drmModeConnector *conn = NULL;
	char path[32];

	for (int i = 0; i < 4 && D.fd < 0; i++) {
		snprintf(path, sizeof(path), "/dev/dri/card%d", i);
		int fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		res = drmModeGetResources(fd);
		if (res && res->count_connectors > 0 && res->count_crtcs > 0) {
			D.fd = fd;
			break;
		}
		drmModeFreeResources(res);
		res = NULL;
		close(fd);
	}
	if (D.fd < 0)
		return -1;

	for (int i = 0; i < res->count_connectors && !D.conn; i++) {
		conn = drmModeGetConnector(D.fd, res->connectors[i]);
		if (conn && conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0) {
			D.conn = conn->connector_id;
			D.mode = conn->modes[0];
			for (int m = 0; m < conn->count_modes; m++)
				if (conn->modes[m].type & DRM_MODE_TYPE_PREFERRED) {
					D.mode = conn->modes[m];
					break;
				}
			/* a CRTC the connector's encoders can drive */
			for (int k = 0; k < conn->count_encoders && !D.crtc; k++) {
				drmModeEncoder *enc = drmModeGetEncoder(D.fd, conn->encoders[k]);
				if (!enc)
					continue;
				for (int c = 0; c < res->count_crtcs; c++)
					if (enc->possible_crtcs & (1u << c)) {
						D.crtc = res->crtcs[c];
						break;
					}
				drmModeFreeEncoder(enc);
			}
			drmModeObjectProperties *props =
				drmModeObjectGetProperties(D.fd, D.conn, DRM_MODE_OBJECT_CONNECTOR);
			for (uint32_t p = 0; props && p < props->count_props; p++) {
				drmModePropertyRes *pr = drmModeGetProperty(D.fd, props->props[p]);
				if (pr && !strcmp(pr->name, "DPMS"))
					D.dpms_prop = pr->prop_id;
				drmModeFreeProperty(pr);
			}
			drmModeFreeObjectProperties(props);
		}
		drmModeFreeConnector(conn);
	}
	drmModeFreeResources(res);
	if (!D.conn || !D.crtc)
		return -1;

	D.w = D.mode.hdisplay;
	D.h = D.mode.vdisplay;
	struct drm_mode_create_dumb create = { .width = D.w, .height = D.h, .bpp = 32 };
	if (drmIoctl(D.fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) < 0)
		return -1;
	D.handle = create.handle;
	D.pitch = create.pitch;
	D.size = create.size;
	if (drmModeAddFB(D.fd, D.w, D.h, 24, 32, D.pitch, D.handle, &D.fb) < 0)
		return -1;
	struct drm_mode_map_dumb map = { .handle = D.handle };
	if (drmIoctl(D.fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0)
		return -1;
	D.map = mmap(NULL, D.size, PROT_READ | PROT_WRITE, MAP_SHARED, D.fd, map.offset);
	if (D.map == MAP_FAILED) {
		D.map = NULL;
		return -1;
	}
	memset(D.map, 0, D.size);
	return 0;
}

static void screen(bool on)
{
	if (D.on == on)
		return;
	D.on = on;
	if (on) {
		fb_blank(0);
		if (D.dpms_prop)
			drmModeConnectorSetProperty(D.fd, D.conn, D.dpms_prop, DRM_MODE_DPMS_ON);
		if (drmModeSetCrtc(D.fd, D.crtc, D.fb, 0, 0, &D.conn, 1, &D.mode) < 0)
			fprintf(stderr, "tantraos-charger-ui: cannot set the mode: %s\n", strerror(errno));
	} else {
		memset(D.map, 0, D.size);
		if (D.dpms_prop)
			drmModeConnectorSetProperty(D.fd, D.conn, D.dpms_prop, DRM_MODE_DPMS_OFF);
		/* FB_BLANK_POWERDOWN: on phones whose touch follows the panel, the
		 * touch chip sleeps too */
		fb_blank(4);
	}
	fprintf(stderr, "tantraos-charger-ui: screen %s\n", on ? "on" : "off"); /* read by tests */
}

/* ---------- drawing ---------- */

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
}

static void text_centered(cairo_t *cr, const char *s, double cx, double baseline)
{
	cairo_text_extents_t te;
	cairo_text_extents(cr, s, &te);
	cairo_move_to(cr, cx - te.x_advance / 2, baseline);
	cairo_show_text(cr, s);
}

static bool charging(void)
{
	return B.plugged && strcmp(B.status, "Full") && B.level < 100;
}

static void draw(cairo_t *cr, double t)
{
	double u = D.w / 360.0, cx = D.w / 2.0;
	double bw = 112 * u, bh = 200 * u, bx = cx - bw / 2, by = D.h * 0.40 - bh / 2;
	double inset = 9 * u, lw = 4 * u;
	int level = B.level < 0 ? 0 : B.level;
	char buf[64];

	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);

	/* body and cap */
	cairo_set_line_width(cr, lw);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
	rrect(cr, bx, by, bw, bh, 16 * u);
	cairo_stroke(cr);
	rrect(cr, cx - 22 * u, by - 14 * u, 44 * u, 12 * u, 4 * u);
	cairo_fill(cr);

	/* the charge, from the bottom */
	double fx = bx + inset, fw = bw - 2 * inset, fh_max = bh - 2 * inset;
	double fy_bottom = by + bh - inset;
	double r = level < 15 ? 0.93 : 0.20, g = level < 15 ? 0.33 : 0.80, b = level < 15 ? 0.25 : 0.42;
	double fh = fh_max * level / 100.0;
	if (fh > 0) {
		rrect(cr, fx, fy_bottom - fh, fw, fh, fh < 16 * u ? fh / 2 : 8 * u);
		cairo_set_source_rgb(cr, r, g, b);
		cairo_fill(cr);
	}
	/* charging: a lighter band sweeps from the level to the top */
	if (charging()) {
		double phase = fmod(t, CYCLE_S) / CYCLE_S;
		double sweep = (fh_max - fh) * phase;
		if (sweep > 2 * u) {
			rrect(cr, fx, fy_bottom - fh - sweep, fw, sweep, sweep < 16 * u ? sweep / 2 : 8 * u);
			cairo_set_source_rgba(cr, r, g, b, 0.35 * (1 - phase) + 0.1);
			cairo_fill(cr);
		}
		/* a bolt in the middle */
		double my = by + bh / 2, s = 1.6 * u;
		cairo_move_to(cr, cx + 4 * s, my - 26 * s);
		cairo_line_to(cr, cx - 12 * s, my + 3 * s);
		cairo_line_to(cr, cx - 1 * s, my + 3 * s);
		cairo_line_to(cr, cx - 5 * s, my + 26 * s);
		cairo_line_to(cr, cx + 12 * s, my - 4 * s);
		cairo_line_to(cr, cx + 1 * s, my - 4 * s);
		cairo_close_path(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.5);
		cairo_set_line_width(cr, 1.5 * u);
		cairo_stroke(cr);
	}

	/* the numbers and the words */
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 44 * u);
	if (B.level >= 0)
		snprintf(buf, sizeof(buf), "%d %%", B.level);
	else
		snprintf(buf, sizeof(buf), "\u2013");
	text_centered(cr, buf, cx, by + bh + 70 * u);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 18 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.8);
	text_centered(cr, !B.plugged ? "Not charging" : charging() ? "Charging" : "Charged",
		      cx, by + bh + 104 * u);
	cairo_set_font_size(cr, 14 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.55);
	text_centered(cr, "Hold the power key to start the phone", cx, D.h - 48 * u);
}

static void frame(double t)
{
	cairo_surface_t *cs = cairo_image_surface_create_for_data(D.map, CAIRO_FORMAT_RGB24, D.w, D.h,
								  (int)D.pitch);
	cairo_t *cr = cairo_create(cs);
	draw(cr, t);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
	drmModeDirtyFB(D.fd, D.fb, NULL, 0); /* for displays that need it (virtio-gpu) */
}

/* ---------- power key ---------- */

static int open_power_keys(struct pollfd *pfd, int max)
{
	int n = 0;
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	while (d && (e = readdir(d)) && n < max) {
		if (strncmp(e->d_name, "event", 5))
			continue;
		char p[PATH_MAX];
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		unsigned long keys[KEY_MAX / (8 * sizeof(long)) + 1] = { 0 };
		if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0 &&
		    (keys[KEY_POWER / (8 * sizeof(long))] >> (KEY_POWER % (8 * sizeof(long)))) & 1) {
			pfd[n].fd = fd;
			pfd[n].events = POLLIN;
			n++;
			continue;
		}
		close(fd);
	}
	if (d)
		closedir(d);
	return n;
}

/* Whether the power key went down. */
static bool power_pressed(int fd)
{
	struct input_event ev[16];
	ssize_t n;
	bool pressed = false;
	while ((n = read(fd, ev, sizeof(ev))) > 0)
		for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++)
			if (ev[i].type == EV_KEY && ev[i].code == KEY_POWER && ev[i].value == 1)
				pressed = true;
	return pressed;
}

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

int main(void)
{
	const char *env = getenv("TANTRAOS_CHARGER_SHOW_S");
	double show_s = env && atof(env) > 0 ? atof(env) : 10;
	struct pollfd pfd[MAX_KEYS];

	setvbuf(stderr, NULL, _IOLBF, 0);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);

	if (drm_open() < 0) {
		fprintf(stderr, "tantraos-charger-ui: no DRM display, blanking the screen\n");
		fb_blank(4);
		return 0;
	}
	int nkeys = open_power_keys(pfd, MAX_KEYS);
	read_battery();
	fprintf(stderr, "tantraos-charger-ui: %dx%d, %d power key(s), battery %d %% %s, charger %s\n",
		D.w, D.h, nkeys, B.level, B.status, B.plugged ? "connected" : "not connected");

	double start = now_s(), until = start + show_s, last_read = start;
	frame(0);
	screen(true);
	while (!quit) {
		double now = now_s();
		int timeout = -1;
		if (D.on) {
			if (now >= until) {
				screen(false);
				continue;
			}
			if (now - last_read >= 1) {
				read_battery();
				last_read = now;
			}
			frame(now - start);
			timeout = 1000 / FPS;
		}
		int r = poll(pfd, nkeys, timeout);
		if (r < 0 && errno != EINTR)
			break;
		bool pressed = false;
		for (int i = 0; r > 0 && i < nkeys; i++)
			if ((pfd[i].revents & POLLIN) && power_pressed(pfd[i].fd))
				pressed = true;
		if (pressed) {
			/* the press shows the screen; holding the key starts the
			 * phone (tantraos-powerd) */
			now = now_s();
			until = now + show_s;
			if (!D.on) {
				read_battery();
				last_read = now;
				start = now;
				frame(0);
				screen(true);
			}
		}
	}
	return 0;
}
