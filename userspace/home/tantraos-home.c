/*
 * tantraos-home: TantraOS phone home screen (launcher).
 *
 * A small Wayland client drawn with cairo into shared memory. No toolkit, so
 * it stays light on 2 GB devices. Runs fullscreen under weston's kiosk shell.
 *
 * Layout is designed on a 360 dp wide canvas and scaled to the output width.
 * Apps come from .desktop files, ordered by /etc/tantraos/home-layout.conf
 * (see load_apps() and home-layout.conf in this directory).
 *
 * It also draws the status bar, as a second surface that the compositor
 * shows above every app (M1.5), the app switcher ("Recent apps", M1.4) and
 * the lock screen (M1.6, a third surface the compositor shows while locked;
 * the PIN is checked by /usr/bin/tantraos-pin), and notifications (M1.7):
 * banners and the pull-down list on an overlay surface above apps, a bell in
 * the status bar and a short list on the lock screen. Notifications come
 * from tantraos-notifyd over the session bus (sd-bus). Quick settings (M1.8)
 * sit at the top of the pull-down panel; their values live in
 * tantraos-settingsd on the system bus. The compositor
 * (tantraos-shell) reports open windows over the private tantraos-shell-v1
 * protocol and asks for the switcher when the user swipes up and holds,
 * presses Alt+Tab or the Recent apps key.
 */
#define _GNU_SOURCE
#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <pango/pangocairo.h>
#include <systemd/sd-bus.h>
#include <wayland-client.h>

#include "tantraos-shell-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define LAYOUT_CONF "/etc/tantraos/home-layout.conf"
#define APPS_DIR_DATA "/data/apps/share/applications"
#define APPS_DIR_SYSTEM "/usr/share/applications"
/* Every app runs in a sandbox (M3.4): tantraos-app-run <app id> <access> <command> */
#define APP_RUN "/usr/libexec/tantraos/tantraos-app-run"
#define DESKTOP_NAME "TantraOS"	/* for OnlyShowIn / NotShowIn */
#define HOME_EXE "/usr/bin/tantraos-home"
#define PIN_TOOL "/usr/bin/tantraos-pin"
#define PIN_MIN 4
#define PIN_MAX 16
#define MAX_APPS 48
#define MAX_DOCK 5
#define MAX_WINS 32
#define SWITCHER_COLS 2
#define SWITCHER_ROWS 3
#define FONT "DejaVu Sans"
#define CLOCK_FILE "/run/tantraos-time/clock"	/* "24" or "12", from tantraos-settingsd */

/* ---------- text ---------- */

/* cairo's own text calls draw one glyph per character from one font: right
 * for Latin, Greek and Cyrillic, and cheap. Other scripts (names of songs,
 * networks and apps, notifications, keyboard keys) need shaping and other
 * fonts: Pango, which is only started when such text turns up. */
static int needs_shaping(const char *s)
{
	for (const unsigned char *p = (const unsigned char *)s; *p; p++)
		if (*p >= 0xD6 && !(p[0] == 0xE2 && p[1] >= 0x80 && p[1] <= 0xAF)) /* U+0580 on, but not symbols */
			return 1;
	return 0;
}

/* The layout of s in the current cairo font (family, weight, size). */
static PangoLayout *shaped(cairo_t *cr, const char *s, double *baseline)
{
	cairo_font_face_t *face = cairo_get_font_face(cr);
	int toy = cairo_font_face_get_type(face) == CAIRO_FONT_TYPE_TOY;
	cairo_matrix_t m;
	cairo_get_font_matrix(cr, &m);
	char *valid = g_utf8_make_valid(s, -1); /* names are cut to fixed sizes */
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_new();
	pango_font_description_set_family(d, toy ? cairo_toy_font_face_get_family(face) : FONT);
	if (toy && cairo_toy_font_face_get_weight(face) == CAIRO_FONT_WEIGHT_BOLD)
		pango_font_description_set_weight(d, PANGO_WEIGHT_BOLD);
	pango_font_description_set_absolute_size(d, m.yy * PANGO_SCALE);
	pango_layout_set_font_description(l, d);
	pango_layout_set_single_paragraph_mode(l, TRUE);
	pango_layout_set_text(l, valid, -1);
	pango_font_description_free(d);
	g_free(valid);
	*baseline = pango_layout_get_baseline(l) / (double)PANGO_SCALE;
	return l;
}

static void text_extents(cairo_t *cr, const char *s, cairo_text_extents_t *te)
{
	if (!needs_shaping(s)) {
		cairo_text_extents(cr, s, te);
		return;
	}
	double base;
	PangoRectangle ink, box;
	PangoLayout *l = shaped(cr, s, &base);
	pango_layout_get_pixel_extents(l, &ink, &box);
	te->x_bearing = ink.x;
	te->y_bearing = ink.y - base;
	te->width = ink.width;
	te->height = ink.height;
	te->x_advance = box.width;
	te->y_advance = 0;
	g_object_unref(l);
}

static void show_text(cairo_t *cr, const char *s)
{
	if (!needs_shaping(s)) {
		cairo_show_text(cr, s);
		return;
	}
	double x = 0, y = 0, base;
	int w, h;
	cairo_get_current_point(cr, &x, &y);
	PangoLayout *l = shaped(cr, s, &base);
	cairo_move_to(cr, x, y - base);
	pango_cairo_show_layout(cr, l);
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_move_to(cr, x + w, y);
	g_object_unref(l);
}
/* everything below draws through these */
#define cairo_text_extents text_extents
#define cairo_show_text show_text

struct rgb { double r, g, b; };

struct app {
	char id[128];        /* desktop file id; empty for placeholders */
	int nodisplay;       /* NoDisplay=true: can be launched (Apps1.Launch), not shown */
	char name[32];
	struct rgb c1, c2;   /* icon gradient: top-left -> bottom-right */
	char glyph[16];
	char cmd[256];
	char app_id[128];    /* Wayland app id of its window, for switching instead of relaunching */
	int unconfined;      /* X-TantraOS-Sandbox=none: no sandbox (system apps only) */
	char access[96];     /* X-TantraOS-Access: what the sandbox lets in (system apps only) */
	char perms[96];      /* X-TantraOS-Permissions: what it asks the user for (M3.5) */
	int system;          /* from the system image: its permissions are allowed until revoked */
	int preinstalled;    /* installed from the system's own packages: the same, without system access */
	int dock;
	int kbd;             /* Categories has TerminalEmulator: keeps the on-screen keyboard up */
	int nokbd;           /* X-TantraOS-Keyboard=no: has its own keys (a calculator), no pop-up keyboard */
	double x, y, s;      /* hit box in pixels, set while drawing */
};

/* An open app window, as reported by tantraos-shell. wins[0] is the most recent. */
struct win {
	uint32_t id;
	char app_id[128];
	char title[128];
	int closing;         /* close requested; hidden until the compositor removes it */
	double x, y, w, h;   /* card in the switcher, set while drawing; w = 0 if not shown */
};

enum mode { MODE_HOME, MODE_SWITCHER };
enum ov_mode { OV_NONE, OV_BANNER, OV_SHADE, OV_POWER };
/* banner card (dp), just under the status bar */
#define BN_Y 36.0
#define BN_H 76.0
enum sh_target { SH_NONE, SH_CARD, SH_CLEAR, SH_BACKGROUND, SH_BANNER, SH_TILE, SH_SLIDER };

/* A notification, as listed by tantraos-notifyd. notifs[0] is the newest. */
struct notif {
	uint32_t id;
	char app[64];
	char summary[200];
	char body[256];
	uint8_t urgency;
	int64_t time_usec;   /* realtime */
	double x, y, w, h;   /* card in the pull-down list, set while drawing */
};
#define MAX_NOTIFS 64
#define BANNER_S 5.0
#define BANNER_CRITICAL_S 10.0
enum sw_target { SW_NONE, SW_CARD, SW_CLOSE, SW_CLEAR, SW_BACKGROUND };

struct buffer {
	struct wl_buffer *wl;
	void *data;
	size_t size;
	int w, h, busy;
};

#define BAR_HEIGHT_DP 28

static struct app apps[MAX_APPS];
static int napps;
static struct win wins[MAX_WINS];
static int nwins;
static struct notif notifs[MAX_NOTIFS];
static int nnotifs;

static struct {
	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct xdg_wm_base *wm;
	struct wl_seat *seat;
	struct wl_pointer *ptr;
	struct wl_touch *touch;
	struct wl_keyboard *kbd;
	struct wl_surface *ptr_focus;   /* surface under the pointer */
	struct wl_surface *touch_focus; /* surface the first finger went down on */
	struct tantraos_shell_v1 *shell;   /* NULL if the compositor does not offer it */
	struct wl_surface *surf;
	struct wl_surface *bar;  /* status bar surface; NULL: drawn on the home screen */
	struct buffer barbuf[2];
	int bar_dirty;
	struct wl_surface *nav;  /* navigation bar (Back, Home, Recent apps); hidden in gesture navigation */
	struct buffer navbuf[2];
	int nav_dirty, nav_visible;
	int nav_key;             /* pressed button (enum nav_key) */
	double nav_x0, nav_y0;   /* where it was pressed */
	int home_front;          /* the home screen is the focused window */
	struct xdg_surface *xs;
	struct xdg_toplevel *top;
	struct buffer buf[2];
	int w, h, pend_w, pend_h; /* w, h: buffer pixels (the configured size times scale) */
	int lw, lh;              /* configured (logical) size, 0 until configured */
	int scale;               /* the output's integer scale (preferred_buffer_scale) */
	int configured, running, dirty;
	double px, py;           /* last pointer/touch position */
	int pressed;             /* app index under finger, -1 if none */
	int app_front;           /* an app window is in front (not home) */
	uint32_t focused_id;     /* last window_focused id, also if not added yet */
	char toast[96];
	double toast_until;      /* monotonic seconds */
	int last_min;
	long last_off;           /* seconds east of UTC, to notice a new time zone */
	enum mode mode;
	/* switcher touch state */
	enum sw_target sw_target;
	int sw_win;              /* index in wins[] of the pressed card */
	double sw_x0, sw_y0;     /* where the press started */
	double sw_dx;            /* sideways drag of the pressed card */
	double clear_x, clear_y, clear_w, clear_h; /* "Clear all" button */
	/* lock screen */
	struct wl_surface *lock;
	struct buffer lockbuf[2];
	int locked, lock_dirty;
	int lock_pad;            /* 0: clock, 1: PIN pad */
	int has_pin;
	int storage_locked;      /* the encrypted storage waits for the first unlock (M3.3) */
	char pin[PIN_MAX + 1];
	int pin_len;
	char lock_msg[96];
	double lockout_until;    /* monotonic seconds; checks refused until then */
	int check_fd;            /* stdout of a running "tantraos-pin check", or -1 */
	char check_out[64];
	size_t check_len;
	double lk_x0, lk_y0;     /* where the press on the lock screen started */
	int lk_key;              /* PIN pad key under the finger, -1 if none */
	int lk_pressing;
	/* notifications */
	sd_bus *nbus;            /* session bus, NULL if there is none */
	struct wl_surface *ov;   /* overlay: banner or pull-down list */
	struct buffer ovbuf[2];
	enum ov_mode ov_mode;
	int ov_dirty, ov_shown;
	struct notif banner;
	double banner_until;     /* monotonic */
	enum sh_target sh_target;
	int sh_card;             /* index in notifs[] of the pressed card */
	double sh_x0, sh_y0, sh_dx;
	double sh_clear_x, sh_clear_y, sh_clear_w, sh_clear_h;
	int bar_pressing;
	double bar_y0;
	/* quick settings */
	sd_bus *sbus;            /* system bus, NULL if there is none */
	int sh_tile;             /* pressed quick settings tile, -1 if none */
	double sh_press_at;      /* when the tile was pressed (long press opens its settings) */
	double sh_moved;         /* how far the finger has moved since */
	/* permission prompt (M3.5) */
	int prompt;              /* shown */
	struct app prompt_app;
	char prompt_perms[96];   /* the undecided permissions it asks for */
	double pr_no_x, pr_yes_x, pr_btn_y, pr_btn_w, pr_btn_h; /* button boxes, set while drawing */
} S = { .pressed = -1, .sw_win = -1, .check_fd = -1, .lk_key = -1, .sh_card = -1, .sh_tile = -1 };

/* ---------- helpers ---------- */

static double now_mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static struct rgb hex(const char *s)
{
	unsigned v = 0;
	if (*s == '#')
		s++;
	sscanf(s, "%6x", &v);
	return (struct rgb){ ((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0, (v & 255) / 255.0 };
}

static void add_app(int dock, const char *name, const char *c1, const char *c2,
		    const char *glyph, const char *cmd, const char *app_id)
{
	if (napps >= MAX_APPS)
		return;
	struct app *a = &apps[napps++];
	memset(a, 0, sizeof(*a));
	a->dock = dock;
	snprintf(a->name, sizeof(a->name), "%s", name);
	a->c1 = hex(c1);
	a->c2 = hex(c2);
	snprintf(a->glyph, sizeof(a->glyph), "%s", glyph);
	snprintf(a->cmd, sizeof(a->cmd), "%s", cmd ? cmd : "");
	snprintf(a->app_id, sizeof(a->app_id), "%s", app_id ? app_id : "");
}

static char *trim(char *s)
{
	while (*s == ' ' || *s == '\t')
		s++;
	char *e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'))
		*--e = 0;
	return s;
}

/* ---------- app registry (M1.11) ----------
 *
 * Apps are .desktop files (freedesktop Desktop Entry Specification) in
 *   /data/apps/share/applications   apps installed on the phone
 *   /usr/share/applications         apps that come with the system
 * A file id in the first directory hides the same id in the second
 * (Hidden=true there removes the app). Shown: Type=Application with Name
 * and Exec, not NoDisplay, Hidden or Terminal, OnlyShowIn/NotShowIn
 * allowing "TantraOS", and TryExec (if any) installed. Exec field codes
 * (%f, %U, ...) are dropped: the home screen opens apps without files.
 * The window's Wayland app id is StartupWMClass, or else the file id
 * (GTK and Qt apps use their application id for both).
 *
 * TantraOS keys, all optional:
 *   X-TantraOS-Colors=#top;#bottom   icon gradient
 *   X-TantraOS-Glyph=gear            drawn icon (see glyph(); otherwise the first letter)
 *   X-TantraOS-Place=dock            dock instead of the app grid
 *
 * /etc/tantraos/home-layout.conf orders the home screen and holds the
 * "coming soon" placeholders. Apps it does not list are added to the grid
 * in name order, before the first placeholder. Both directories are
 * watched, so an app appears or disappears as its file does.
 */
static int cmd_exists(const char *cmd, const char *app);

static const char *const app_dirs[] = { APPS_DIR_DATA, APPS_DIR_SYSTEM, NULL };

#define MAX_SEEN 256
static struct app found[MAX_APPS];
static int nfound;

static void copy_str(char *dst, size_t n, const char *src)
{
	snprintf(dst, n, "%.*s", (int)(n - 1), src);
}

/* Desktop Entry string escapes: \s \n \t \r \\, in place */
static void unescape(char *s)
{
	char *o = s;
	for (; *s; s++) {
		if (*s != '\\' || !s[1]) {
			*o++ = *s;
			continue;
		}
		s++;
		*o++ = *s == 's' ? ' ' : *s == 'n' ? '\n' : *s == 't' ? '\t' : *s == 'r' ? '\r' : *s;
	}
	*o = 0;
}

/* item in a ;-separated list */
static int list_has(const char *list, const char *item)
{
	size_t n = strlen(item);
	for (const char *p = list; *p;) {
		const char *e = strchr(p, ';');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		if (len == n && !strncmp(p, item, n))
			return 1;
		if (!e)
			break;
		p = e + 1;
	}
	return 0;
}

/* Drop Exec field codes (%f %F %u %U %i %c %k ...); %% is a literal %. */
static void strip_field_codes(char *s)
{
	char *o = s;
	for (; *s; s++) {
		if (*s != '%') {
			*o++ = *s;
			continue;
		}
		if (s[1] == '%')
			*o++ = '%';
		if (s[1])
			s++;
	}
	*o = 0;
}

static const struct { const char *c1, *c2; } palette[] = {
	{ "#60a5fa", "#1d4ed8" }, { "#34d399", "#047857" }, { "#f472b6", "#be185d" },
	{ "#fbbf24", "#d97706" }, { "#a78bfa", "#6d28d9" }, { "#22d3ee", "#0e7490" },
};

/* An app on /data that tantraos-app installed from the system's own packages
 * (its record in /data/apps/db says Origin=preinstall). The record is root's;
 * apps cannot write it. */
static int app_preinstalled(const char *id)
{
	char path[256], line[160];
	int yes = 0;
	if (snprintf(path, sizeof(path), "/data/apps/db/%s", id) >= (int)sizeof(path))
		return 0;
	FILE *f = fopen(path, "re");
	while (f && !yes && fgets(line, sizeof(line), f))
		yes = !strcmp(line, "Origin=preinstall\n");
	if (f)
		fclose(f);
	return yes;
}

/* Reads one .desktop file. Returns 1 if it is an app to show; *hidden = Hidden=true.
 * system: it comes from the read-only system image, so its sandbox keys count. */
static int read_desktop(const char *path, const char *id, struct app *a, int *hidden, int system)
{
	FILE *f = fopen(path, "re");
	char line[1024], type[32] = "", name[64] = "", exec[256] = "", tryexec[256] = "";
	char wmclass[128] = "", colors[64] = "", gl[16] = "", place[16] = "", only[256] = "", notin[256] = "";
	char sandbox[16] = "", access[96] = "", perms[96] = "", categories[256] = "", kbdkey[16] = "";
	int in_main = 0, nodisplay = 0, terminal = 0;

	*hidden = 0;
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		char *p = trim(line);
		if (*p == '[') {
			in_main = !strcmp(p, "[Desktop Entry]");
			continue;
		}
		char *eq = strchr(p, '=');
		if (!in_main || *p == '#' || !eq)
			continue;
		*eq = 0;
		char *k = trim(p), *v = trim(eq + 1);
		unescape(v);
#define KEY(key, buf) else if (!strcmp(k, key)) copy_str(buf, sizeof(buf), v)
		if (!strcmp(k, "NoDisplay"))
			nodisplay = !strcmp(v, "true");
		else if (!strcmp(k, "Hidden"))
			*hidden = !strcmp(v, "true");
		else if (!strcmp(k, "Terminal"))
			terminal = !strcmp(v, "true");
		KEY("Type", type); KEY("Name", name); KEY("Exec", exec); KEY("TryExec", tryexec);
		KEY("StartupWMClass", wmclass); KEY("OnlyShowIn", only); KEY("NotShowIn", notin);
		KEY("X-TantraOS-Colors", colors); KEY("X-TantraOS-Glyph", gl); KEY("X-TantraOS-Place", place);
		KEY("X-TantraOS-Sandbox", sandbox); KEY("X-TantraOS-Access", access);
		KEY("X-TantraOS-Permissions", perms); KEY("Categories", categories);
		KEY("X-TantraOS-Keyboard", kbdkey);
#undef KEY
	}
	fclose(f);
	strip_field_codes(exec);
	if (*hidden || strcmp(type, "Application") || !name[0] || !*trim(exec) || terminal)
		return 0;
	if ((only[0] && !list_has(only, DESKTOP_NAME)) || list_has(notin, DESKTOP_NAME))
		return 0;
	if (tryexec[0] && !cmd_exists(tryexec, system ? NULL : id))
		return 0;

	memset(a, 0, sizeof(*a));
	copy_str(a->id, sizeof(a->id), id);
	copy_str(a->name, sizeof(a->name), name);
	copy_str(a->cmd, sizeof(a->cmd), trim(exec));
	copy_str(a->app_id, sizeof(a->app_id), wmclass[0] ? wmclass : id);
	copy_str(a->glyph, sizeof(a->glyph), gl);
	a->dock = !strcmp(place, "dock");
	a->kbd = list_has(categories, "TerminalEmulator");
	a->nokbd = !strcmp(kbdkey, "no") || !strcmp(kbdkey, "false");
	a->nodisplay = nodisplay;
	copy_str(a->perms, sizeof(a->perms), perms);
	a->system = system;
	a->preinstalled = !system && app_preinstalled(id);
	if (system) { /* an app installed on /data gets the plain sandbox, whatever its file says */
		a->unconfined = !strcmp(sandbox, "none");
		copy_str(a->access, sizeof(a->access), access);
	}
	char *semi = strchr(colors, ';');
	if (colors[0] == '#' && semi) {
		*semi = 0;
		a->c1 = hex(colors);
		a->c2 = hex(semi + 1);
	} else {
		unsigned h = 5381;
		for (const char *c = id; *c; c++)
			h = h * 33 + (unsigned char)*c;
		int i = h % (sizeof(palette) / sizeof(palette[0]));
		a->c1 = hex(palette[i].c1);
		a->c2 = hex(palette[i].c2);
	}
	return 1;
}

static int desktop_file(const struct dirent *d)
{
	size_t n = strlen(d->d_name);
	return d->d_name[0] != '.' && n > 8 && !strcmp(d->d_name + n - 8, ".desktop");
}

/* Fills found[] from the app directories, earlier directories first. */
static void scan_apps(void)
{
	static char seen[MAX_SEEN][128];
	int nseen = 0;

	nfound = 0;
	for (int d = 0; app_dirs[d]; d++) {
		struct dirent **ents;
		int n = scandir(app_dirs[d], &ents, desktop_file, alphasort);
		for (int i = 0; i < n; i++) {
			char id[128], path[512];
			int dup = 0, hidden;
			copy_str(id, sizeof(id), ents[i]->d_name);
			id[strlen(id) > 8 ? strlen(id) - 8 : 0] = 0;
			for (int j = 0; j < nseen && !dup; j++)
				dup = !strcmp(seen[j], id);
			if (!dup && nseen < MAX_SEEN)
				copy_str(seen[nseen++], sizeof(seen[0]), id);
			snprintf(path, sizeof(path), "%s/%s", app_dirs[d], ents[i]->d_name);
			if (!dup && nfound < MAX_APPS && read_desktop(path, id, &found[nfound], &hidden,
							       !strcmp(app_dirs[d], APPS_DIR_SYSTEM)))
				nfound++;
			free(ents[i]);
		}
		if (n >= 0)
			free(ents);
	}
}

static void push_app(const struct app *src, int dock)
{
	if (napps >= MAX_APPS)
		return;
	apps[napps] = *src;
	apps[napps].dock = dock;
	napps++;
}

static int by_app_name(const void *a, const void *b)
{
	return strcasecmp(found[*(const int *)a].name, found[*(const int *)b].name);
}

/* Installed apps the layout does not list, in name order. */
/* Adds the apps home-layout.conf does not name anywhere, in name order. */
static void push_unlisted(const int *listed)
{
	int idx[MAX_APPS], n = 0;
	for (int i = 0; i < nfound; i++)
		if (!listed[i] && !found[i].nodisplay)
			idx[n++] = i;
	qsort(idx, n, sizeof(idx[0]), by_app_name);
	for (int i = 0; i < n; i++)
		push_app(&found[idx[i]], found[idx[i]].dock);
}

/*
 * home-layout.conf, one entry per line:
 *   grid|dock  <desktop file id>  [<Name> <#top> <#bottom> <glyph>]
 *   grid|dock  soon  <Name> <#top> <#bottom> <glyph>     ("coming soon" placeholder)
 * The optional part after an id is the placeholder shown when that app is not
 * in the image (Music on a phone without audio yet), so the others keep their places.
 */
static void load_apps(void)
{
	int used[MAX_APPS] = { 0 }, listed[MAX_APPS] = { 0 }, unlisted_done = 0;
	char line[512];
	FILE *f = fopen(LAYOUT_CONF, "re");

	napps = 0;
	scan_apps();
	/* first the ids the file names anywhere, so that an app listed after
	 * the first placeholder is not also added there as an unlisted one */
	while (f && fgets(line, sizeof(line), f)) {
		char *save, *place = strtok_r(line, " \t\r\n", &save);
		char *entry = place ? strtok_r(NULL, " \t\r\n", &save) : NULL;
		if (!entry || place[0] == '#' || !strcmp(entry, "soon"))
			continue;
		for (int i = 0; i < nfound; i++)
			if (!strcmp(found[i].id, entry))
				listed[i] = 1;
	}
	if (f)
		rewind(f);
	while (f && fgets(line, sizeof(line), f)) {
		char *save, *place = strtok_r(line, " \t\r\n", &save);
		char *entry = place ? strtok_r(NULL, " \t\r\n", &save) : NULL;
		if (!entry || place[0] == '#')
			continue;
		int dock = !strcmp(place, "dock");
		if (!strcmp(entry, "soon")) {
			char *name = strtok_r(NULL, " \t\r\n", &save), *c1 = strtok_r(NULL, " \t\r\n", &save);
			char *c2 = strtok_r(NULL, " \t\r\n", &save), *gl = strtok_r(NULL, " \t\r\n", &save);
			if (!dock && !unlisted_done) {
				push_unlisted(listed);
				unlisted_done = 1;
			}
			if (name)
				add_app(dock, name, c1 ? c1 : "#94a3b8", c2 ? c2 : "#475569", gl ? gl : "", "", "");
			continue;
		}
		int placed = 0;
		for (int i = 0; i < nfound; i++)
			if (!used[i] && !found[i].nodisplay && !strcmp(found[i].id, entry)) {
				push_app(&found[i], dock);
				used[i] = placed = 1;
				break;
			}
		char *name = placed ? NULL : strtok_r(NULL, " \t\r\n", &save);
		if (name) {
			char *c1 = strtok_r(NULL, " \t\r\n", &save), *c2 = strtok_r(NULL, " \t\r\n", &save);
			char *gl = strtok_r(NULL, " \t\r\n", &save);
			add_app(dock, name, c1 ? c1 : "#94a3b8", c2 ? c2 : "#475569", gl ? gl : "", "", "");
		}
	}
	if (f)
		fclose(f);
	if (!unlisted_done)
		push_unlisted(listed);
	S.pressed = -1;
	S.dirty = 1;
	if (napps)
		return;
	/* Nothing installed and no layout: a minimal home screen. */
	add_app(0, "Terminal", "#334155", "#0f172a", "terminal",
		"weston-terminal --shell=/usr/bin/tantraos-dev-shell",
		"org.freedesktop.weston.wayland-terminal");
	add_app(1, "Phone", "#22c55e", "#15803d", "phone", "", "");
	add_app(1, "Messages", "#3b82f6", "#1d4ed8", "message", "", "");
	add_app(1, "Browser", "#06b6d4", "#0e7490", "globe", "", "");
	add_app(1, "Camera", "#71717a", "#3f3f46", "camera", "", "");
}

/* Watches the app directories; returns an inotify fd or -1. */
static int apps_watch(void)
{
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0)
		return -1;
	mkdir("/data/apps/share", 0755); /* /data/apps is made on first boot */
	mkdir(APPS_DIR_DATA, 0755);
	for (int d = 0; app_dirs[d]; d++)
		inotify_add_watch(fd, app_dirs[d], IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM |
				  IN_CLOSE_WRITE | IN_ATTRIB);
	return fd;
}

static void apps_changed(int fd)
{
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	while (read(fd, buf, sizeof(buf)) > 0)
		;
	load_apps();
	fprintf(stderr, "tantraos-home: apps changed, %d on the home screen\n", napps);
}

/* Returns 1 if the first word of cmd is an executable on PATH (or absolute).
 * app: the id of an installed app (NULL for a system one), whose own bin/ is
 * first on PATH in its sandbox (/app/bin there, /data/apps/<id>/bin here). */
static int cmd_exists(const char *cmd, const char *app)
{
	char word[256];
	if (sscanf(cmd, "%255s", word) != 1)
		return 0;
	if (strchr(word, '/'))
		return access(word, X_OK) == 0;
	if (app) {
		char p[512];
		snprintf(p, sizeof(p), "/data/apps/%s/bin/%s", app, word);
		if (access(p, X_OK) == 0)
			return 1;
	}
	const char *dirs[] = { "/usr/bin", "/bin", "/usr/sbin", "/sbin", "/usr/libexec", NULL };
	for (int i = 0; dirs[i]; i++) {
		char p[512];
		snprintf(p, sizeof(p), "%s/%s", dirs[i], word);
		if (access(p, X_OK) == 0)
			return 1;
	}
	return 0;
}

static void toast(const char *msg)
{
	snprintf(S.toast, sizeof(S.toast), "%s", msg);
	S.toast_until = now_mono() + 2.0;
	S.dirty = 1;
}

/* ---------- open windows (from tantraos-shell) ---------- */

static int win_find(uint32_t id)
{
	for (int i = 0; i < nwins; i++)
		if (wins[i].id == id)
			return i;
	return -1;
}

static int win_find_app(const char *app_id)
{
	if (!app_id[0])
		return -1;
	for (int i = 0; i < nwins; i++)
		if (!wins[i].closing && !strcmp(wins[i].app_id, app_id))
			return i;
	return -1;
}

static void win_remove(int i)
{
	memmove(&wins[i], &wins[i + 1], (nwins - i - 1) * sizeof(wins[0]));
	nwins--;
}

static void win_to_front(int i)
{
	struct win w = wins[i];
	memmove(&wins[1], &wins[0], i * sizeof(wins[0]));
	wins[0] = w;
}

static int wins_open(void)
{
	int n = 0;
	for (int i = 0; i < nwins; i++)
		n += !wins[i].closing;
	return n;
}

static void apps_update(void);
static void kb_focus_changed(void);
static void kb_home_focused(int home);
static int nav_shown(void);
static double nav_home_dp(void);
static void nav_back(void);

static void sh_added(void *d, struct tantraos_shell_v1 *sh, uint32_t id, const char *app_id,
		     const char *title)
{
	(void)d; (void)sh;
	if (win_find(id) >= 0 || nwins >= MAX_WINS)
		return;
	struct win *w = &wins[nwins++];
	memset(w, 0, sizeof(*w));
	w->id = id;
	snprintf(w->app_id, sizeof(w->app_id), "%s", app_id);
	snprintf(w->title, sizeof(w->title), "%s", title);
	if (id == S.focused_id) /* focus reported before the window: apply it now */
		win_to_front(nwins - 1);
	S.dirty = 1;
	apps_update();
}

static void sh_changed(void *d, struct tantraos_shell_v1 *sh, uint32_t id, const char *app_id,
		       const char *title)
{
	(void)d; (void)sh;
	int i = win_find(id);
	if (i < 0)
		return;
	snprintf(wins[i].app_id, sizeof(wins[i].app_id), "%s", app_id);
	snprintf(wins[i].title, sizeof(wins[i].title), "%s", title);
	S.dirty = 1;
	apps_update();
}

static void sh_removed(void *d, struct tantraos_shell_v1 *sh, uint32_t id)
{
	(void)d; (void)sh;
	int i = win_find(id);
	if (i < 0)
		return;
	if (S.sw_win == i) {
		S.sw_target = SW_NONE;
		S.sw_win = -1;
	} else if (S.sw_win > i)
		S.sw_win--;
	win_remove(i);
	S.dirty = 1;
	apps_update();
}

static void sh_focused(void *d, struct tantraos_shell_v1 *sh, uint32_t id)
{
	(void)d; (void)sh;
	if (S.home_front != (id == 0)) {
		S.home_front = id == 0;
		S.nav_dirty = 1; /* see-through over home, solid over apps */
	}
	kb_home_focused(id == 0);
	if (id == 0)
		return;
	if (id != S.focused_id || !S.app_front)
		kb_focus_changed();
	S.focused_id = id;
	int i = win_find(id);
	if (i > 0) {
		if (S.sw_win >= 0 && S.sw_win < i)
			S.sw_win++;
		else if (S.sw_win == i)
			S.sw_win = 0;
		win_to_front(i);
	}
	/* an app is in front: next time home shows, it starts on the app grid */
	S.mode = MODE_HOME;
	S.sw_target = SW_NONE;
	S.dirty = 1;
	S.app_front = 1;
	apps_update();
}

static void sh_show_switcher(void *d, struct tantraos_shell_v1 *sh)
{
	(void)d; (void)sh;
	if (S.ov_mode == OV_SHADE) {
		S.ov_mode = OV_NONE;
		S.ov_dirty = 1;
	}
	S.mode = MODE_SWITCHER;
	S.sw_target = SW_NONE;
	S.pressed = -1;
	S.dirty = 1;
}

static void sh_home(void *d, struct tantraos_shell_v1 *sh)
{
	(void)d; (void)sh;
	if (S.ov_mode == OV_SHADE) {
		S.ov_mode = OV_NONE;
		S.ov_dirty = 1;
	}
	S.mode = MODE_HOME;
	S.sw_target = SW_NONE;
	S.dirty = 1;
	S.app_front = 0;
	kb_focus_changed();
	apps_update();
}

static void lock_on_locked(void);
static void lock_on_unlocked(void);
static void sh_keyboard_wanted(void *d, struct tantraos_shell_v1 *sh, uint32_t visible, uint32_t purpose);
static void sh_power_menu(void *d, struct tantraos_shell_v1 *sh);
static void sh_volume_key(void *d, struct tantraos_shell_v1 *sh, int32_t step);

/* The back gesture (gesture navigation): the same as the Back button. */
static void sh_back(void *d, struct tantraos_shell_v1 *sh)
{
	(void)d; (void)sh;
	nav_back();
}

static void sh_locked(void *d, struct tantraos_shell_v1 *sh)
{
	(void)d; (void)sh;
	lock_on_locked();
}

static void sh_unlocked(void *d, struct tantraos_shell_v1 *sh)
{
	(void)d; (void)sh;
	lock_on_unlocked();
}

static const struct tantraos_shell_v1_listener shell_listener = {
	.window_added = sh_added, .window_changed = sh_changed, .window_removed = sh_removed,
	.window_focused = sh_focused, .show_switcher = sh_show_switcher, .home = sh_home,
	.locked = sh_locked, .unlocked = sh_unlocked, .keyboard_wanted = sh_keyboard_wanted,
	.power_menu = sh_power_menu, .volume_key = sh_volume_key, .back = sh_back,
};

static void win_activate(int i)
{
	if (S.shell)
		tantraos_shell_v1_activate_window(S.shell, wins[i].id);
}

static void win_close(int i)
{
	if (!S.shell)
		return;
	tantraos_shell_v1_close_window(S.shell, wins[i].id);
	wins[i].closing = 1; /* hide now; the compositor ends the app if it does not close */
	S.dirty = 1;
}

/* ---------- launching ---------- */

/* ---------- running apps: cgroups, states, org.tantraos.Apps1 (M2.1, M2.2) ----------
 *
 * Every app the home screen starts runs in its own systemd scope,
 * apps.slice/app-<app id>-<pid>.scope, so its memory is measured and can be
 * limited or reclaimed as one unit. Its state follows what the user does:
 *
 *   foreground  its window is in front (also while the phone is locked over it),
 *               or it was just started and its window is not there yet
 *   background  one of the background_slots most recently used other apps
 *   cached      anything older, or an app with no window
 *
 * and is applied as oom_score_adj on its processes and memory.low on its
 * scope (only the foreground app is protected from reclaim). The list is
 * published on the system bus as org.tantraos.Apps1 (List, Launch, Changed)
 * for tantraos-lmkd, which kills cached apps first, then background ones.
 */
#define APPS_SLICE "apps.slice"
#define CGROUP_APPS "/sys/fs/cgroup/" APPS_SLICE
/* From the memory profile (tantraos-memory-generator sets it for the RAM the
 * device has; the foreground memory.low goes to tantraos-appd); the default
 * is the 2 GB value. */
static int background_slots = 2;
#define LAUNCH_GRACE_US (10 * 1000000ULL) /* a starting app counts as foreground */
#define MAX_PROCS 32
#define APPS_BUS_NAME "org.tantraos.Apps"
#define APPS_BUS_PATH "/org/tantraos/Apps"
#define APPS_BUS_IFACE "org.tantraos.Apps1"
#define APPD_NAME "org.tantraos.AppScopes"
#define APPD_PATH "/org/tantraos/AppScopes"
#define APPD_IFACE "org.tantraos.AppScopes1"

enum app_state { ST_FOREGROUND, ST_BACKGROUND, ST_CACHED, ST_NONE };
static const char *const state_name[] = { "foreground", "background", "cached", "none" };
static const int state_oom_adj[] = { 100, 600, 900, 0 };

struct proc {
	pid_t pid;
	char app_id[128];
	char unit[200];      /* scope name; empty if it could not be created */
	enum app_state state, applied;
	uint64_t last_used;  /* CLOCK_MONOTONIC usec */
	uint64_t launched;
	char access[192];    /* what its sandbox was given */
};
static struct proc procs[MAX_PROCS];
static int nprocs;

static uint64_t now_usec(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* A unit name from an app id: [A-Za-z0-9:_.] kept, anything else becomes '_'. */
static void scope_name(char *out, size_t n, const char *app_id, pid_t pid)
{
	char id[128];
	size_t i = 0;
	for (; app_id[i] && i < sizeof(id) - 1; i++) {
		char c = app_id[i];
		id[i] = (isalnum((unsigned char)c) || c == ':' || c == '_' || c == '.') ? c : '_';
	}
	id[i] = 0;
	snprintf(out, n, "app-%s-%d.scope", id[0] ? id : "unknown", (int)pid);
}

/* Moves pid (our child) into a new scope under apps.slice. The home screen
 * runs as "user", so tantraos-appd (root) does it on our behalf (M3.1).
 * 0 on success. */
static int scope_start(pid_t pid, const char *unit, const char *app_id)
{
	sd_bus_message *reply = NULL;
	sd_bus_error err = SD_BUS_ERROR_NULL;
	const char *made = NULL;
	int r;

	if (!S.sbus)
		return -ENOTCONN;
	r = sd_bus_call_method(S.sbus, APPD_NAME, APPD_PATH, APPD_IFACE, "Start", &err, &reply, "su", app_id,
			       (uint32_t)pid);
	if (r >= 0)
		r = sd_bus_message_read(reply, "s", &made);
	if (r >= 0 && strcmp(made, unit))
		r = -EPROTO; /* both sides name scopes the same way */
	if (r < 0)
		fprintf(stderr, "tantraos-home: cannot create %s: %s\n", unit, err.message ? err.message : strerror(-r));
	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	return r < 0 ? r : 0;
}

/* 1 while the app's scope (or, without one, its first process) has processes left. */
static int proc_alive(const struct proc *p)
{
	if (p->unit[0]) {
		char path[300], buf[128];
		snprintf(path, sizeof(path), CGROUP_APPS "/%s/cgroup.events", p->unit);
		FILE *f = fopen(path, "re");
		if (!f)
			return 0;
		int populated = 0;
		while (fgets(buf, sizeof(buf), f))
			if (!strncmp(buf, "populated ", 10))
				populated = atoi(buf + 10);
		fclose(f);
		return populated;
	}
	return kill(p->pid, 0) == 0 || errno == EPERM;
}

static void set_oom_adj(pid_t pid, int adj)
{
	char path[64], v[16];
	snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", (int)pid);
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	int n = snprintf(v, sizeof(v), "%d", adj);
	if (write(fd, v, n) < 0) {
		/* the process may just have exited */
	}
	close(fd);
}

static void apply_state(struct proc *p)
{
	int adj = state_oom_adj[p->state];
	fprintf(stderr, "tantraos-home: %s %s -> %s (window %s)\n", p->app_id, state_name[p->applied],
		state_name[p->state], win_find_app(p->app_id) >= 0 ? "open" : "none");
	if (p->unit[0]) {
		char path[300];
		snprintf(path, sizeof(path), CGROUP_APPS "/%s/cgroup.procs", p->unit);
		FILE *f = fopen(path, "re");
		int pid;
		while (f && fscanf(f, "%d", &pid) == 1)
			set_oom_adj(pid, adj);
		if (f)
			fclose(f);
		if (S.sbus) /* memory.low: the foreground value comes from tantraos-appd's memory profile */
			sd_bus_call_method_async(S.sbus, NULL, APPD_NAME, APPD_PATH, APPD_IFACE, "Protect", NULL, NULL,
						 "sb", p->unit, p->state == ST_FOREGROUND);
	} else {
		set_oom_adj(p->pid, adj);
	}
	p->applied = p->state;
}

static int by_last_used(const void *a, const void *b)
{
	const struct proc *x = *(struct proc *const *)a, *y = *(struct proc *const *)b;
	return x->last_used < y->last_used ? 1 : x->last_used > y->last_used ? -1 : 0;
}

/* Recomputes every app's state after a window, focus, home or launch change. */
static void apps_update(void)
{
	uint64_t now = now_usec();
	int changed = 0;

	for (int i = 0; i < nprocs;) {
		if (proc_alive(&procs[i])) {
			i++;
			continue;
		}
		memmove(&procs[i], &procs[i + 1], (nprocs - i - 1) * sizeof(procs[0]));
		nprocs--;
		changed = 1;
	}
	const char *front = (S.app_front && nwins > 0 && !wins[0].closing) ? wins[0].app_id : NULL;
	struct proc *order[MAX_PROCS];
	int n = 0;
	for (int i = 0; i < nprocs; i++) {
		struct proc *p = &procs[i];
		int starting = now - p->launched < LAUNCH_GRACE_US && win_find_app(p->app_id) < 0;
		if ((front && !strcmp(p->app_id, front)) || starting) {
			p->state = ST_FOREGROUND;
			p->last_used = now;
		} else {
			if (p->state == ST_FOREGROUND)
				p->last_used = now; /* it was in use until now */
			p->state = ST_CACHED;
			order[n++] = p;
		}
	}
	qsort(order, n, sizeof(order[0]), by_last_used);
	for (int i = 0, slots = background_slots; i < n && slots > 0; i++)
		if (win_find_app(order[i]->app_id) >= 0) {
			order[i]->state = ST_BACKGROUND;
			slots--;
		}
	for (int i = 0; i < nprocs; i++)
		if (procs[i].state != procs[i].applied) {
			apply_state(&procs[i]);
			changed = 1;
		}
	if (changed && S.sbus)
		sd_bus_emit_signal(S.sbus, APPS_BUS_PATH, APPS_BUS_IFACE, "Changed", NULL);
}

/* ---------- permissions (M3.5) ----------
 *
 * An app asks for permissions in its desktop file (X-TantraOS-Permissions).
 * tantraos-appd stores the user's decisions. Apps from the system image, and
 * the apps that came with it as packages (tantraos-app preinstall, Origin=
 * preinstall in /data/apps/db), have theirs until the user revokes them in
 * Settings; an app the user installed gets a prompt the first time it starts. Only granted permissions reach its
 * sandbox (tantraos-app-run), and revoking one ends the app if it is running.
 */
#define PERM_PATH "/org/tantraos/Permissions"
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r);
static void text_centered(cairo_t *cr, const char *s, double cx, double baseline);
static void draw_icon_at(cairo_t *cr, const struct app *a, double x, double y, double s, int pressed);
static void fit_text(cairo_t *cr, const char *s, double maxw, char *out, size_t outsz);
#define PERM_IFACE "org.tantraos.Permissions1"
static const struct { const char *id, *label, *what; } perm_info[] = {
	{ "network", "Internet", "Connect to the network" },
	{ "user-files", "Your files", "Read and change your documents" },
	{ "camera", "Camera", "Take pictures and video" },
	{ "microphone", "Microphone", "Record audio" },
	{ "location", "Location", "Know where the phone is" },
	{ "contacts", "Contacts", "Read your contacts" },
};
#define NPERMS (int)(sizeof(perm_info) / sizeof(perm_info[0]))

static int perm_index(const char *id)
{
	for (int i = 0; i < NPERMS; i++)
		if (!strcmp(perm_info[i].id, id))
			return i;
	return -1;
}

static void list_add(char *list, size_t n, const char *item)
{
	if (!item[0] || list_has(list, item))
		return;
	size_t l = strlen(list);
	snprintf(list + l, n - l, "%s%s", l ? ";" : "", item);
}

/* Fills access (system access + granted permissions) and undecided. -1 if
 * tantraos-appd cannot be asked: then only system apps get their permissions. */
static int perm_resolve(const struct app *a, char *access, size_t an, char *undecided, size_t un)
{
	int decided[NPERMS] = { 0 }, allowed[NPERMS] = { 0 }, ok = 0;
	char list[96], *save = NULL;

	access[0] = undecided[0] = 0;
	copy_str(list, sizeof(list), a->access);
	for (char *t = strtok_r(list, ";", &save); t; t = strtok_r(NULL, ";", &save))
		list_add(access, an, t);
	if (!a->perms[0])
		return 0;
	sd_bus_message *reply = NULL;
	if (S.sbus && sd_bus_call_method(S.sbus, APPD_NAME, PERM_PATH, PERM_IFACE, "Get", NULL, &reply, "s",
					 a->app_id) >= 0) {
		const char *perm, *what;
		ok = 1;
		if (sd_bus_message_enter_container(reply, 'a', "(ss)") >= 0)
			while (sd_bus_message_read(reply, "(ss)", &perm, &what) > 0) {
				int i = perm_index(perm);
				if (i >= 0) {
					decided[i] = 1;
					allowed[i] = !strcmp(what, "allow");
				}
			}
		sd_bus_message_unref(reply);
	}
	copy_str(list, sizeof(list), a->perms);
	for (char *t = strtok_r(list, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
		/* playing sound and drawing with the graphics chip: granted without asking, like Android */
		if (!strcmp(t, "audio") || !strcmp(t, "graphics")) {
			list_add(access, an, t);
			continue;
		}
		int i = perm_index(t);
		if (i < 0)
			continue; /* unknown: never granted */
		if (decided[i] ? allowed[i] : (a->system || a->preinstalled))
			list_add(access, an, t);
		else if (!decided[i] && ok)
			list_add(undecided, un, t);
	}
	return ok ? 0 : -1;
}

static void launch(struct app *a);
static void launch_args(struct app *a, const char *args);

static void prompt_open(const struct app *a, const char *undecided)
{
	S.prompt_app = *a;
	copy_str(S.prompt_perms, sizeof(S.prompt_perms), undecided);
	S.prompt = 1;
	S.mode = MODE_HOME;
	S.dirty = 1;
	fprintf(stderr, "tantraos-home: asking for %s: %s\n", a->app_id, undecided);
}

/* The user answered: store it for every permission asked, then start the app. */
static void prompt_answer(int allow)
{
	char list[96], *save = NULL;
	S.prompt = 0;
	S.dirty = 1;
	copy_str(list, sizeof(list), S.prompt_perms);
	for (char *t = strtok_r(list, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
		sd_bus_error err = SD_BUS_ERROR_NULL;
		if (sd_bus_call_method(S.sbus, APPD_NAME, PERM_PATH, PERM_IFACE, "Set", &err, NULL, "sss",
				       S.prompt_app.app_id, t, allow ? "allow" : "deny") < 0)
			fprintf(stderr, "tantraos-home: cannot store %s for %s: %s\n", t, S.prompt_app.app_id,
				err.message ? err.message : "?");
		sd_bus_error_free(&err);
	}
	struct app a = S.prompt_app;
	launch(&a);
}

static void draw_prompt(cairo_t *cr, double u, double w, double h)
{
	char list[96], *save = NULL;
	int n = 0;
	copy_str(list, sizeof(list), S.prompt_perms);
	for (char *t = strtok_r(list, ";", &save); t; t = strtok_r(NULL, ";", &save))
		n++;
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55); /* dim everything behind */
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	double cw = 312 * u, ch = (150 + 46 * n) * u, cx = (w - cw) / 2, cy = (h - ch) / 2;
	rrect(cr, cx, cy, cw, ch, 24 * u);
	cairo_set_source_rgb(cr, 0.98, 0.98, 0.99);
	cairo_fill(cr);
	draw_icon_at(cr, &S.prompt_app, cx + 20 * u, cy + 20 * u, 40 * u, 0);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 17 * u);
	cairo_set_source_rgb(cr, 0.08, 0.09, 0.12);
	char fitted[160];
	fit_text(cr, S.prompt_app.name, cw - 90 * u, fitted, sizeof(fitted));
	cairo_move_to(cr, cx + 72 * u, cy + 38 * u);
	cairo_show_text(cr, fitted);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 14 * u);
	cairo_set_source_rgb(cr, 0.38, 0.40, 0.46);
	cairo_move_to(cr, cx + 72 * u, cy + 57 * u);
	cairo_show_text(cr, "wants to use:");
	double y = cy + 92 * u;
	copy_str(list, sizeof(list), S.prompt_perms);
	for (char *t = strtok_r(list, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
		int i = perm_index(t);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
		cairo_set_font_size(cr, 15 * u);
		cairo_set_source_rgb(cr, 0.08, 0.09, 0.12);
		cairo_move_to(cr, cx + 24 * u, y);
		cairo_show_text(cr, i >= 0 ? perm_info[i].label : t);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 13 * u);
		cairo_set_source_rgb(cr, 0.38, 0.40, 0.46);
		cairo_move_to(cr, cx + 24 * u, y + 18 * u);
		cairo_show_text(cr, i >= 0 ? perm_info[i].what : "");
		y += 46 * u;
	}
	/* buttons: Don't allow (left), Allow (right) */
	S.pr_btn_w = (cw - 3 * 16 * u) / 2;
	S.pr_btn_h = 44 * u;
	S.pr_btn_y = cy + ch - 16 * u - S.pr_btn_h;
	S.pr_no_x = cx + 16 * u;
	S.pr_yes_x = S.pr_no_x + S.pr_btn_w + 16 * u;
	rrect(cr, S.pr_no_x, S.pr_btn_y, S.pr_btn_w, S.pr_btn_h, S.pr_btn_h / 2);
	cairo_set_source_rgb(cr, 0.90, 0.91, 0.94);
	cairo_fill(cr);
	rrect(cr, S.pr_yes_x, S.pr_btn_y, S.pr_btn_w, S.pr_btn_h, S.pr_btn_h / 2);
	cairo_set_source_rgb(cr, 0.15, 0.39, 0.92);
	cairo_fill(cr);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 15 * u);
	cairo_set_source_rgb(cr, 0.08, 0.09, 0.12);
	text_centered(cr, "Don't allow", S.pr_no_x + S.pr_btn_w / 2, S.pr_btn_y + 28 * u);
	cairo_set_source_rgb(cr, 1, 1, 1);
	text_centered(cr, "Allow", S.pr_yes_x + S.pr_btn_w / 2, S.pr_btn_y + 28 * u);
}

/* A decision changed (Settings): end the app if it lost something it was given. */
static int on_perm_changed(sd_bus_message *m, void *data, sd_bus_error *err)
{
	const char *app_id;
	(void)data; (void)err;
	if (sd_bus_message_read(m, "s", &app_id) < 0)
		return 0;
	for (int i = 0; i < nprocs; i++) {
		struct proc *p = &procs[i];
		if (strcmp(p->app_id, app_id))
			continue;
		const struct app *a = NULL;
		for (int j = 0; j < nfound && !a; j++)
			if (!strcmp(found[j].app_id, app_id))
				a = &found[j];
		if (!a || a->unconfined)
			continue;
		char now[192], undecided[96], list[192], *save = NULL;
		perm_resolve(a, now, sizeof(now), undecided, sizeof(undecided));
		int lost = 0;
		copy_str(list, sizeof(list), p->access);
		for (char *t = strtok_r(list, ";", &save); t; t = strtok_r(NULL, ";", &save))
			lost |= !list_has(now, t);
		if (!lost)
			continue;
		char path[300], msg[96];
		snprintf(path, sizeof(path), CGROUP_APPS "/%s/cgroup.procs", p->unit);
		FILE *f = p->unit[0] ? fopen(path, "re") : NULL;
		int pid;
		while (f && fscanf(f, "%d", &pid) == 1)
			kill(pid, SIGKILL);
		if (f)
			fclose(f);
		else
			kill(p->pid, SIGKILL);
		fprintf(stderr, "tantraos-home: %s ended: a permission was revoked\n", app_id);
		snprintf(msg, sizeof(msg), "%s closed: permission removed", a->name);
		toast(msg);
	}
	return 0;
}

static void launch(struct app *a)
{
	launch_args(a, NULL);
}

/* Starts the app with ARGS (a fixed string, never user input) after its command. */
static void launch_args(struct app *a, const char *args)
{
	char msg[96], access[192] = "", undecided[96] = "", cmd[sizeof(a->cmd) + 64];
	snprintf(cmd, sizeof(cmd), "%s%s%s", a->cmd, args ? " " : "", args ? args : "");
	int w = win_find_app(a->app_id);
	if (w >= 0) { /* already running: switch to it instead of starting a second copy */
		win_activate(w);
		return;
	}
	if (!a->cmd[0] || !cmd_exists(a->cmd, a->system ? NULL : a->id)) {
		snprintf(msg, sizeof(msg), "%s is coming soon", a->name);
		toast(msg);
		return;
	}
	if (!a->unconfined) {
		perm_resolve(a, access, sizeof(access), undecided, sizeof(undecided));
		if (undecided[0]) {
			prompt_open(a, undecided);
			return;
		}
	}
	int gate[2];
	if (pipe2(gate, O_CLOEXEC) < 0)
		gate[0] = gate[1] = -1;
	pid_t pid = fork();
	if (pid == 0) {
		char c;
		if (gate[1] >= 0) {
			close(gate[1]);
			while (read(gate[0], &c, 1) < 0 && errno == EINTR) /* until it is in its scope */
				;
		}
		setsid();
		signal(SIGCHLD, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		set_oom_adj(getpid(), state_oom_adj[ST_FOREGROUND]); /* not the shell's -900 */
		if (a->unconfined)
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		else
			execl(APP_RUN, "tantraos-app-run", a->app_id, access, cmd, (char *)NULL);
		_exit(127);
	}
	if (gate[0] >= 0)
		close(gate[0]);
	if (pid < 0) {
		if (gate[1] >= 0)
			close(gate[1]);
		snprintf(msg, sizeof(msg), "Could not start %s", a->name);
		toast(msg);
		return;
	}
	struct proc p = { .pid = pid, .state = ST_FOREGROUND, .applied = ST_NONE, .last_used = now_usec(),
			  .launched = now_usec() };
	copy_str(p.app_id, sizeof(p.app_id), a->app_id);
	copy_str(p.access, sizeof(p.access), access);
	scope_name(p.unit, sizeof(p.unit), a->app_id, pid);
	if (scope_start(pid, p.unit, a->app_id) < 0)
		p.unit[0] = 0; /* runs anyway, just without its own cgroup */
	if (gate[1] >= 0)
		close(gate[1]);
	if (nprocs == MAX_PROCS) /* forget the oldest entry; the app keeps running */
		memmove(&procs[0], &procs[1], (--nprocs) * sizeof(procs[0]));
	procs[nprocs++] = p;
	apps_update();
}

/* org.tantraos.Apps1.List: a(sssut) app id, scope unit, state, first pid, last used (monotonic usec) */
static int apps_list(sd_bus_message *m, void *data, sd_bus_error *err)
{
	sd_bus_message *reply = NULL;
	(void)data; (void)err;
	apps_update();
	int r = sd_bus_message_new_method_return(m, &reply);
	if (r >= 0)
		r = sd_bus_message_open_container(reply, 'a', "(sssut)");
	for (int i = 0; r >= 0 && i < nprocs; i++)
		r = sd_bus_message_append(reply, "(sssut)", procs[i].app_id, procs[i].unit,
					  state_name[procs[i].state], (uint32_t)procs[i].pid, procs[i].last_used);
	if (r >= 0)
		r = sd_bus_message_close_container(reply);
	if (r >= 0)
		r = sd_bus_send(NULL, reply, NULL);
	sd_bus_message_unref(reply);
	return r;
}

/* org.tantraos.Apps1.Launch(s desktop_file_id): as if its icon were tapped (NoDisplay apps too) */
static int apps_launch(sd_bus_message *m, void *data, sd_bus_error *err)
{
	const char *id;
	(void)data;
	int r = sd_bus_message_read(m, "s", &id);
	if (r < 0)
		return r;
	for (int i = 0; i < nfound; i++)
		if (!strcmp(found[i].id, id)) {
			launch(&found[i]);
			return sd_bus_reply_method_return(m, NULL);
		}
	return sd_bus_error_setf(err, "org.tantraos.Apps1.Error.UnknownApp", "no app with id %s", id);
}

static const sd_bus_vtable apps_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("List", "", "a(sssut)", apps_list, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Launch", "s", "", apps_launch, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("Changed", "", 0),
	SD_BUS_VTABLE_END
};

static void apps_bus_init(void)
{
	const char *v = getenv("TANTRAOS_BACKGROUND_SLOTS");
	if (v && atoi(v) >= 0)
		background_slots = atoi(v);
	fprintf(stderr, "tantraos-home: memory class %s: %d background apps\n",
		getenv("TANTRAOS_MEMORY_CLASS") ? getenv("TANTRAOS_MEMORY_CLASS") : "default", background_slots);
	if (!S.sbus)
		return;
	sd_bus_match_signal(S.sbus, NULL, APPD_NAME, PERM_PATH, PERM_IFACE, "Changed", on_perm_changed, NULL);
	int r = sd_bus_add_object_vtable(S.sbus, NULL, APPS_BUS_PATH, APPS_BUS_IFACE, apps_vtable, NULL);
	if (r >= 0)
		r = sd_bus_request_name(S.sbus, APPS_BUS_NAME, 0);
	if (r < 0)
		fprintf(stderr, "tantraos-home: cannot publish %s: %s\n", APPS_BUS_NAME, strerror(-r));
}

/* Battery and charger state from tantraos-powerd (system bus), when it runs. */
static struct {
	int valid;
	int level;               /* 0..100, -1: no battery */
	int plugged;
} PW = { .level = -1 };

/* Battery level 0-100 from tantraos-powerd or, without it, sysfs; -1 if the
 * device has no battery. */
static int battery_level(void)
{
	if (PW.valid)
		return PW.level;

	DIR *d = opendir("/sys/class/power_supply");
	struct dirent *e;
	int lvl = -1;
	if (!d)
		return -1;
	while ((e = readdir(d)) && lvl < 0) {
		char p[512], type[32] = "";
		if (e->d_name[0] == '.')
			continue;
		snprintf(p, sizeof(p), "/sys/class/power_supply/%s/type", e->d_name);
		FILE *f = fopen(p, "r");
		if (!f)
			continue;
		if (fgets(type, sizeof(type), f) && !strncmp(type, "Battery", 7)) {
			snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", e->d_name);
			FILE *c = fopen(p, "r");
			if (c) {
				if (fscanf(c, "%d", &lvl) != 1)
					lvl = -1;
				fclose(c);
			}
		}
		fclose(f);
	}
	closedir(d);
	return lvl;
}

/* ---------- drawing ---------- */

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
	cairo_close_path(cr);
}

static void text_centered(cairo_t *cr, const char *s, double cx, double baseline)
{
	cairo_text_extents_t te;
	cairo_text_extents(cr, s, &te);
	cairo_move_to(cr, cx - te.x_advance / 2, baseline);
	cairo_show_text(cr, s);
}

static int clock_12h; /* Settings > Date and time */

static void clock_format_read(void)
{
	int hours = 24;
	FILE *f = fopen(CLOCK_FILE, "re");
	if (f) {
		if (fscanf(f, "%d", &hours) != 1)
			hours = 24;
		fclose(f);
	}
	clock_12h = hours == 12;
}

/* "18:30" or "6:30 PM" */
static void format_time(char *out, size_t size, const struct tm *tm)
{
	strftime(out, size, clock_12h ? "%-I:%M %p" : "%H:%M", tm);
}

/* The big clocks: AM or PM smaller, after the time. */
static void draw_big_clock(cairo_t *cr, const struct tm *tm, double cx, double baseline, double size)
{
	char hm[16], ap[16] = "";
	cairo_text_extents_t te, ta = { 0 };
	strftime(hm, sizeof(hm), clock_12h ? "%-I:%M" : "%H:%M", tm);
	cairo_set_font_size(cr, size);
	cairo_text_extents(cr, hm, &te);
	if (clock_12h) {
		strftime(ap, sizeof(ap), " %p", tm);
		cairo_set_font_size(cr, size * 0.3);
		cairo_text_extents(cr, ap, &ta);
		cairo_set_font_size(cr, size);
	}
	cairo_move_to(cr, cx - (te.x_advance + ta.x_advance) / 2, baseline);
	cairo_show_text(cr, hm);
	if (clock_12h) {
		cairo_set_font_size(cr, size * 0.3);
		cairo_show_text(cr, ap);
	}
}

static void set_rgb(cairo_t *cr, struct rgb c, double a)
{
	cairo_set_source_rgba(cr, c.r, c.g, c.b, a);
}

/* Glyphs are drawn in a 100x100 box centred on the origin, in white. */
static void glyph(cairo_t *cr, const struct app *a)
{
	const char *g = a->glyph;
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, 6);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

	if (!strcmp(g, "phone")) {
		/* classic handset, drawn on a 24-unit grid (3..21) and scaled up */
		double x, y;
		cairo_save(cr);
		cairo_scale(cr, 2.9, 2.9);
		cairo_translate(cr, -12, -12);
		cairo_move_to(cr, 6.62, 10.79);
		cairo_rel_curve_to(cr, 1.44, 2.83, 3.76, 5.14, 6.59, 6.59);
		cairo_rel_line_to(cr, 2.2, -2.2);
		cairo_rel_curve_to(cr, 0.27, -0.27, 0.67, -0.36, 1.02, -0.24);
		cairo_rel_curve_to(cr, 1.12, 0.37, 2.33, 0.57, 3.57, 0.57);
		cairo_rel_curve_to(cr, 0.55, 0, 1, 0.45, 1, 1);
		cairo_get_current_point(cr, &x, &y);
		cairo_line_to(cr, x, 20);
		cairo_rel_curve_to(cr, 0, 0.55, -0.45, 1, -1, 1);
		cairo_rel_curve_to(cr, -9.39, 0, -17, -7.61, -17, -17);
		cairo_rel_curve_to(cr, 0, -0.55, 0.45, -1, 1, -1);
		cairo_rel_line_to(cr, 3.5, 0);
		cairo_rel_curve_to(cr, 0.55, 0, 1, 0.45, 1, 1);
		cairo_rel_curve_to(cr, 0, 1.25, 0.2, 2.45, 0.57, 3.57);
		cairo_rel_curve_to(cr, 0.11, 0.35, 0.03, 0.74, -0.25, 1.02);
		cairo_rel_line_to(cr, -2.2, 2.2);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_restore(cr);
	} else if (!strcmp(g, "message")) {
		rrect(cr, -27, -22, 54, 38, 11);
		cairo_fill(cr);
		cairo_move_to(cr, -14, 12);
		cairo_line_to(cr, -22, 28);
		cairo_line_to(cr, -2, 14);
		cairo_close_path(cr);
		cairo_fill(cr);
		set_rgb(cr, a->c2, 1);
		for (int i = -1; i <= 1; i++) {
			cairo_arc(cr, i * 13, -3, 4, 0, 2 * M_PI);
			cairo_fill(cr);
		}
	} else if (!strcmp(g, "globe")) {
		cairo_arc(cr, 0, 0, 26, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_scale(cr, 0.45, 1);
		cairo_arc(cr, 0, 0, 26, 0, 2 * M_PI);
		cairo_restore(cr);
		cairo_stroke(cr);
		cairo_move_to(cr, -26, 0);
		cairo_line_to(cr, 26, 0);
		cairo_move_to(cr, -21, -13);
		cairo_line_to(cr, 21, -13);
		cairo_move_to(cr, -21, 13);
		cairo_line_to(cr, 21, 13);
		cairo_set_line_width(cr, 4);
		cairo_stroke(cr);
	} else if (!strcmp(g, "camera")) {
		rrect(cr, -12, -27, 24, 12, 3);
		cairo_fill(cr);
		rrect(cr, -29, -18, 58, 40, 9);
		cairo_fill(cr);
		set_rgb(cr, a->c2, 1);
		cairo_arc(cr, 0, 2, 13, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, 4);
		cairo_arc(cr, 0, 2, 7, 0, 2 * M_PI);
		cairo_stroke(cr);
	} else if (!strcmp(g, "gear")) {
		for (int i = 0; i < 8; i++) {
			cairo_save(cr);
			cairo_rotate(cr, i * M_PI / 4);
			rrect(cr, -6, -30, 12, 16, 2);
			cairo_fill(cr);
			cairo_restore(cr);
		}
		cairo_arc(cr, 0, 0, 21, 0, 2 * M_PI);
		cairo_fill(cr);
		set_rgb(cr, a->c2, 1);
		cairo_arc(cr, 0, 0, 9, 0, 2 * M_PI);
		cairo_fill(cr);
	} else if (!strcmp(g, "folder")) {
		rrect(cr, -28, -23, 24, 12, 4);
		cairo_fill(cr);
		rrect(cr, -28, -16, 56, 40, 6);
		cairo_fill(cr);
	} else if (!strcmp(g, "terminal")) {
		rrect(cr, -29, -23, 58, 46, 7);
		cairo_stroke(cr);
		cairo_move_to(cr, -16, -9);
		cairo_line_to(cr, -5, 0);
		cairo_line_to(cr, -16, 9);
		cairo_move_to(cr, 1, 11);
		cairo_line_to(cr, 15, 11);
		cairo_stroke(cr);
	} else if (!strcmp(g, "clock")) {
		cairo_arc(cr, 0, 0, 27, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, 0, 0);
		cairo_line_to(cr, 0, -17);
		cairo_move_to(cr, 0, 0);
		cairo_line_to(cr, 12, 7);
		cairo_stroke(cr);
	} else if (!strcmp(g, "calendar")) {
		char day[4];
		time_t t = time(NULL);
		struct tm tm;
		localtime_r(&t, &tm);
		snprintf(day, sizeof(day), "%d", tm.tm_mday);
		rrect(cr, -26, -25, 52, 52, 8);
		cairo_fill(cr);
		set_rgb(cr, a->c2, 1);
		cairo_rectangle(cr, -26, -16, 52, 3);
		cairo_fill(cr);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
		cairo_set_font_size(cr, 30);
		text_centered(cr, day, 0, 20);
	} else if (!strcmp(g, "gallery")) {
		rrect(cr, -28, -22, 56, 44, 7);
		cairo_stroke(cr);
		cairo_move_to(cr, -21, 15);
		cairo_line_to(cr, -7, -2);
		cairo_line_to(cr, 3, 8);
		cairo_line_to(cr, 10, 1);
		cairo_line_to(cr, 21, 15);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_arc(cr, 12, -10, 5, 0, 2 * M_PI);
		cairo_fill(cr);
	} else if (!strcmp(g, "music")) {
		cairo_arc(cr, -12, 17, 8, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, 14, 11, 8, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_set_line_width(cr, 5);
		cairo_move_to(cr, -4, 17);
		cairo_line_to(cr, -4, -18);
		cairo_move_to(cr, 22, 11);
		cairo_line_to(cr, 22, -24);
		cairo_stroke(cr);
		cairo_move_to(cr, -6, -20);
		cairo_line_to(cr, 24, -27);
		cairo_line_to(cr, 24, -17);
		cairo_line_to(cr, -6, -10);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(g, "calc")) {
		rrect(cr, -23, -28, 46, 56, 7);
		cairo_stroke(cr);
		rrect(cr, -14, -19, 28, 11, 2);
		cairo_fill(cr);
		for (int r = 0; r < 2; r++)
			for (int c = 0; c < 3; c++) {
				cairo_arc(cr, -11 + c * 11, 4 + r * 12, 3.5, 0, 2 * M_PI);
				cairo_fill(cr);
			}
	} else if (!strcmp(g, "notes")) {
		rrect(cr, -23, -28, 46, 56, 6);
		cairo_fill(cr);
		set_rgb(cr, a->c2, 1);
		cairo_set_line_width(cr, 4);
		for (int i = 0; i < 4; i++) {
			cairo_move_to(cr, -13, -14 + i * 10);
			cairo_line_to(cr, i == 3 ? 3 : 13, -14 + i * 10);
		}
		cairo_stroke(cr);
	} else if (!strcmp(g, "weather")) {
		cairo_set_source_rgb(cr, 1.0, 0.86, 0.35);
		cairo_arc(cr, 9, -9, 14, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_arc(cr, -12, 10, 12, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, 3, 4, 15, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, 17, 12, 10, 0, 2 * M_PI);
		cairo_fill(cr);
		rrect(cr, -24, 10, 51, 12, 6);
		cairo_fill(cr);
	} else if (!strcmp(g, "bag")) {
		cairo_arc(cr, 0, -10, 11, M_PI, 2 * M_PI);
		cairo_stroke(cr);
		rrect(cr, -23, -11, 46, 38, 7);
		cairo_fill(cr);
	} else if (!strcmp(g, "pin")) {
		cairo_arc(cr, 0, -6, 19, M_PI * 5 / 6, M_PI / 6);
		cairo_line_to(cr, 0, 28);
		cairo_close_path(cr);
		cairo_fill(cr);
		set_rgb(cr, a->c2, 1);
		cairo_arc(cr, 0, -6, 7, 0, 2 * M_PI);
		cairo_fill(cr);
	} else {
		char l[2] = { a->name[0], 0 };
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
		cairo_set_font_size(cr, 44);
		text_centered(cr, l, 0, 16);
	}
}

static void draw_icon_at(cairo_t *cr, const struct app *a, double x, double y, double s, int pressed)
{
	cairo_save(cr);
	cairo_translate(cr, x + s / 2, y + s / 2);
	if (pressed)
		cairo_scale(cr, 0.9, 0.9);
	/* soft shadow */
	rrect(cr, -s / 2, -s / 2 + s * 0.04, s, s, s * 0.28);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
	cairo_fill(cr);
	/* body */
	rrect(cr, -s / 2, -s / 2, s, s, s * 0.28);
	cairo_pattern_t *p = cairo_pattern_create_linear(-s / 2, -s / 2, s / 2, s / 2);
	cairo_pattern_add_color_stop_rgb(p, 0, a->c1.r, a->c1.g, a->c1.b);
	cairo_pattern_add_color_stop_rgb(p, 1, a->c2.r, a->c2.g, a->c2.b);
	cairo_set_source(cr, p);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(p);
	/* top sheen */
	p = cairo_pattern_create_linear(0, -s / 2, 0, 0);
	cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, 0.22);
	cairo_pattern_add_color_stop_rgba(p, 1, 1, 1, 1, 0);
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	/* glyph */
	cairo_scale(cr, s / 100.0, s / 100.0);
	glyph(cr, a);
	if (pressed) {
		cairo_identity_matrix(cr);
		cairo_translate(cr, x + s / 2, y + s / 2);
		cairo_scale(cr, 0.9, 0.9);
		rrect(cr, -s / 2, -s / 2, s, s, s * 0.28);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
		cairo_fill(cr);
	}
	cairo_restore(cr);
}

/* Draw an app's icon and remember where it is for tapping. */
static void draw_icon(cairo_t *cr, struct app *a, double x, double y, double s, int pressed)
{
	a->x = x;
	a->y = y;
	a->s = s;
	draw_icon_at(cr, a, x, y, s, pressed);
}

/* Quick settings, as tantraos-settingsd reports them (valid = 0 until it answers). */
enum qs_tile { QS_WIFI, QS_DATA, QS_BT, QS_FLIGHT, QS_ROTATION, QS_DND, QS_NTILES };
static const char *const qs_prop[QS_NTILES] = { "WiFi", "MobileData", "Bluetooth", "FlightMode",
						"RotationLock", "DoNotDisturb" };
static const char *const qs_label[QS_NTILES] = { "Wi-Fi", "Mobile data", "Bluetooth", "Flight mode",
						 "Rotation lock", "Do not disturb" };
static struct {
	int valid;
	int on[QS_NTILES];
	unsigned brightness;     /* 1..100 */
	unsigned volume;         /* 0..100 */
	int vpn;                 /* org.tantraos.Vpn1 State: 0 off, 1 connecting or failed, 2 connected */
	int gestures;            /* GestureNavigation: no navigation bar, swipe from the edges */
} QS = { .brightness = 70, .volume = 100 };

/* Line icons for the quick settings tiles and the status bar, centred on
 * (cx, cy), about 2*r wide. Uses the current source colour. */
static void draw_qs_icon(cairo_t *cr, int kind, double cx, double cy, double r)
{
	cairo_save(cr);
	cairo_new_path(cr);
	cairo_set_line_width(cr, r * 0.18);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	switch (kind) {
	case QS_WIFI:
		for (int i = 1; i <= 3; i++) {
			cairo_new_path(cr);
			cairo_arc(cr, cx, cy + r * 0.6, i * r * 0.45, -M_PI * 3 / 4, -M_PI / 4);
			cairo_stroke(cr);
		}
		cairo_arc(cr, cx, cy + r * 0.55, r * 0.14, 0, 2 * M_PI);
		cairo_fill(cr);
		break;
	case QS_DATA: /* up and down arrows */
		cairo_move_to(cr, cx - r * 0.35, cy + r * 0.8);
		cairo_line_to(cr, cx - r * 0.35, cy - r * 0.8);
		cairo_move_to(cr, cx - r * 0.75, cy - r * 0.4);
		cairo_line_to(cr, cx - r * 0.35, cy - r * 0.8);
		cairo_line_to(cr, cx + r * 0.05, cy - r * 0.4);
		cairo_move_to(cr, cx + r * 0.35, cy - r * 0.8);
		cairo_line_to(cr, cx + r * 0.35, cy + r * 0.8);
		cairo_move_to(cr, cx - r * 0.05, cy + r * 0.4);
		cairo_line_to(cr, cx + r * 0.35, cy + r * 0.8);
		cairo_line_to(cr, cx + r * 0.75, cy + r * 0.4);
		cairo_stroke(cr);
		break;
	case QS_BT: /* the Bluetooth rune */
		cairo_move_to(cr, cx - r * 0.5, cy - r * 0.45);
		cairo_line_to(cr, cx + r * 0.45, cy + r * 0.4);
		cairo_line_to(cr, cx, cy + r * 0.85);
		cairo_line_to(cr, cx, cy - r * 0.85);
		cairo_line_to(cr, cx + r * 0.45, cy - r * 0.4);
		cairo_line_to(cr, cx - r * 0.5, cy + r * 0.45);
		cairo_stroke(cr);
		break;
	case QS_FLIGHT: /* plane seen from above, nose up */
		cairo_move_to(cr, cx, cy - r);
		cairo_curve_to(cr, cx + r * 0.14, cy - r, cx + r * 0.14, cy - r * 0.8, cx + r * 0.14, cy - r * 0.6);
		cairo_line_to(cr, cx + r * 0.14, cy - r * 0.2);
		cairo_line_to(cr, cx + r, cy + r * 0.3);
		cairo_line_to(cr, cx + r, cy + r * 0.48);
		cairo_line_to(cr, cx + r * 0.14, cy + r * 0.2);
		cairo_line_to(cr, cx + r * 0.14, cy + r * 0.62);
		cairo_line_to(cr, cx + r * 0.42, cy + r * 0.85);
		cairo_line_to(cr, cx + r * 0.42, cy + r);
		cairo_line_to(cr, cx, cy + r * 0.88);
		cairo_line_to(cr, cx - r * 0.42, cy + r);
		cairo_line_to(cr, cx - r * 0.42, cy + r * 0.85);
		cairo_line_to(cr, cx - r * 0.14, cy + r * 0.62);
		cairo_line_to(cr, cx - r * 0.14, cy + r * 0.2);
		cairo_line_to(cr, cx - r, cy + r * 0.48);
		cairo_line_to(cr, cx - r, cy + r * 0.3);
		cairo_line_to(cr, cx - r * 0.14, cy - r * 0.2);
		cairo_line_to(cr, cx - r * 0.14, cy - r * 0.6);
		cairo_curve_to(cr, cx - r * 0.14, cy - r * 0.8, cx - r * 0.14, cy - r, cx, cy - r);
		cairo_close_path(cr);
		cairo_fill(cr);
		break;
	case QS_ROTATION: /* phone outline inside a turning arrow */
		rrect(cr, cx - r * 0.32, cy - r * 0.5, r * 0.64, r, r * 0.12);
		cairo_stroke(cr);
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, r * 0.9, -M_PI * 0.15, M_PI * 0.6);
		cairo_stroke(cr);
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, r * 0.9, M_PI * 0.85, M_PI * 1.6);
		cairo_stroke(cr);
		cairo_move_to(cr, cx + r * 0.9 * cos(M_PI * 1.6) - r * 0.3, cy + r * 0.9 * sin(M_PI * 1.6) - r * 0.05);
		cairo_line_to(cr, cx + r * 0.9 * cos(M_PI * 1.6), cy + r * 0.9 * sin(M_PI * 1.6));
		cairo_line_to(cr, cx + r * 0.9 * cos(M_PI * 1.6) - r * 0.05, cy + r * 0.9 * sin(M_PI * 1.6) + r * 0.3);
		cairo_stroke(cr);
		break;
	case QS_DND: /* circle with a bar */
		cairo_arc(cr, cx, cy, r * 0.85, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - r * 0.45, cy);
		cairo_line_to(cr, cx + r * 0.45, cy);
		cairo_stroke(cr);
		break;
	default: /* brightness: a sun */
		cairo_arc(cr, cx, cy, r * 0.35, 0, 2 * M_PI);
		cairo_fill(cr);
		for (int i = 0; i < 8; i++) {
			double a = i * M_PI / 4;
			cairo_move_to(cr, cx + cos(a) * r * 0.6, cy + sin(a) * r * 0.6);
			cairo_line_to(cr, cx + cos(a) * r * 0.85, cy + sin(a) * r * 0.85);
		}
		cairo_stroke(cr);
		break;
	}
	cairo_restore(cr);
}
#define QS_BRIGHTNESS QS_NTILES /* icon kind for the slider */

static void draw_status_bar(cairo_t *cr, double u, const struct tm *tm)
{
	char buf[32];
	double w = S.w;
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 13 * u);
	format_time(buf, sizeof(buf), tm);
	cairo_text_extents_t te;
	cairo_text_extents(cr, buf, &te);
	cairo_move_to(cr, 18 * u, 20 * u);
	cairo_show_text(cr, buf);

	/* notification bell and count, after the time */
	if (nnotifs > 0) {
		double bx = 18 * u + te.x_advance + 12 * u, by = 14 * u;
		cairo_new_path(cr);
		cairo_move_to(cr, bx - 5 * u, by + 3 * u);
		cairo_curve_to(cr, bx - 4 * u, by + 1 * u, bx - 5 * u, by - 6 * u, bx, by - 6.5 * u);
		cairo_curve_to(cr, bx + 5 * u, by - 6 * u, bx + 4 * u, by + 1 * u, bx + 5 * u, by + 3 * u);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_arc(cr, bx, by + 4.5 * u, 1.6 * u, 0, 2 * M_PI);
		cairo_fill(cr);
		snprintf(buf, sizeof(buf), "%d", nnotifs);
		cairo_set_font_size(cr, 12 * u);
		cairo_move_to(cr, bx + 8 * u, 20 * u);
		cairo_show_text(cr, buf);
		cairo_set_font_size(cr, 13 * u);
	}

	/* battery (right) */
	int lvl = battery_level();
	double bx = w - 18 * u - 24 * u, by = 9 * u, bw = 22 * u, bh = 12 * u;
	cairo_set_line_width(cr, 1.3 * u);
	rrect(cr, bx, by, bw, bh, 3 * u);
	cairo_stroke(cr);
	rrect(cr, bx + bw + 1 * u, by + 3.5 * u, 2 * u, 5 * u, 1 * u);
	cairo_fill(cr);
	double frac = lvl < 0 ? 1.0 : lvl / 100.0;
	rrect(cr, bx + 2 * u, by + 2 * u, (bw - 4 * u) * frac, bh - 4 * u, 1.5 * u);
	cairo_fill(cr);
	if (PW.valid && PW.plugged) { /* charging: a bolt beside the battery, in the bar's colour */
		double cx = bx - 7 * u, cy = by + bh / 2;
		cairo_move_to(cr, cx + 1.5 * u, cy - 7 * u);
		cairo_line_to(cr, cx - 3.5 * u, cy + 1 * u);
		cairo_line_to(cr, cx - 0.2 * u, cy + 1 * u);
		cairo_line_to(cr, cx - 1.5 * u, cy + 7 * u);
		cairo_line_to(cr, cx + 3.5 * u, cy - 1 * u);
		cairo_line_to(cr, cx + 0.2 * u, cy - 1 * u);
		cairo_close_path(cr);
		cairo_fill(cr);
		bx -= 12 * u; /* the percentage goes left of the bolt */
	}
	double right = bx - 6 * u;
	if (lvl >= 0) {
		snprintf(buf, sizeof(buf), "%d%%", lvl);
		cairo_text_extents_t te;
		cairo_set_font_size(cr, 12 * u);
		cairo_text_extents(cr, buf, &te);
		cairo_move_to(cr, right - te.x_advance, 20 * u);
		cairo_show_text(cr, buf);
		right -= te.x_advance + 8 * u;
	}

	/* wifi: shown while the radio is on (signal strength is a placeholder
	 * until NetworkManager reports it, M5.1) */
	double wx = right - 9 * u, wy = 20 * u;
	if (!QS.valid || QS.on[QS_WIFI]) {
		cairo_set_line_width(cr, 1.8 * u);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		for (int i = 1; i <= 2; i++) {
			cairo_new_path(cr);
			cairo_arc(cr, wx, wy, i * 5 * u, -M_PI * 3 / 4, -M_PI / 4);
			cairo_stroke(cr);
		}
		cairo_arc(cr, wx, wy - 0.5 * u, 1.6 * u, 0, 2 * M_PI);
		cairo_fill(cr);
		right = wx - 14 * u;
	}

	if (QS.valid && QS.on[QS_FLIGHT]) {
		draw_qs_icon(cr, QS_FLIGHT, right - 7 * u, 15 * u, 7 * u);
		right -= 22 * u;
	} else {
		/* signal bars (placeholder until ModemManager reports real state) */
		double sx = right - 16 * u;
		for (int i = 0; i < 4; i++) {
			double hgt = (4 + i * 2.6) * u;
			rrect(cr, sx + i * 4.5 * u, 20 * u - hgt, 3 * u, hgt, 0.8 * u);
			cairo_set_source_rgba(cr, 1, 1, 1, i < 3 ? 1 : 0.4);
			cairo_fill(cr);
		}
		right = sx - 8 * u;
	}
	cairo_set_source_rgb(cr, 1, 1, 1);
	if (QS.valid && QS.on[QS_DND]) {
		draw_qs_icon(cr, QS_DND, right - 7 * u, 15 * u, 7 * u);
		right -= 22 * u;
	}
	if (QS.vpn) { /* a key: solid while connected, faint while connecting or failing */
		double kx = right - 12 * u, ky = 15 * u;
		cairo_set_source_rgba(cr, 1, 1, 1, QS.vpn == 2 ? 1 : 0.45);
		cairo_set_line_width(cr, 1.8 * u);
		cairo_new_path(cr);
		cairo_arc(cr, kx, ky, 3.6 * u, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, kx + 3.6 * u, ky);
		cairo_line_to(cr, kx + 11 * u, ky);
		cairo_move_to(cr, kx + 8 * u, ky);
		cairo_line_to(cr, kx + 8 * u, ky + 3.5 * u);
		cairo_move_to(cr, kx + 10.6 * u, ky);
		cairo_line_to(cr, kx + 10.6 * u, ky + 2.5 * u);
		cairo_stroke(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
	}
}

/* Background shared by the home screen and the lock screen. */
static void draw_wallpaper(cairo_t *cr, double w, double h)
{
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgb(p, 0.0, 0.10, 0.09, 0.28);
	cairo_pattern_add_color_stop_rgb(p, 0.55, 0.19, 0.17, 0.48);
	cairo_pattern_add_color_stop_rgb(p, 1.0, 0.04, 0.38, 0.40);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);
	struct { double x, y, r, cr, cg, cb, a; } blobs[] = {
		{ 0.90, 0.22, 0.70, 0.93, 0.28, 0.60, 0.30 },
		{ 0.05, 0.70, 0.75, 0.22, 0.74, 0.97, 0.22 },
	};
	for (unsigned i = 0; i < sizeof(blobs) / sizeof(blobs[0]); i++) {
		double bx = blobs[i].x * w, by = blobs[i].y * h, br = blobs[i].r * w;
		p = cairo_pattern_create_radial(bx, by, 0, bx, by, br);
		cairo_pattern_add_color_stop_rgba(p, 0, blobs[i].cr, blobs[i].cg, blobs[i].cb, blobs[i].a);
		cairo_pattern_add_color_stop_rgba(p, 1, blobs[i].cr, blobs[i].cg, blobs[i].cb, 0);
		cairo_set_source(cr, p);
		cairo_paint(cr);
		cairo_pattern_destroy(p);
	}
}

/* ---------- app switcher ---------- */

/* Card geometry in dp (360 dp wide canvas). */
#define CARD_W 158.0
#define CARD_H 168.0
#define CARD_GAP 14.0
#define CARD_X0 15.0
#define CARD_Y0 88.0
#define CLOSE_R 13.0

/* The home screen entry for a window, or a plain letter icon built from its title. */
static struct app app_for_win(const struct win *w)
{
	struct app a;
	for (int i = 0; i < napps; i++)
		if (apps[i].app_id[0] && !strcmp(apps[i].app_id, w->app_id))
			return apps[i];
	memset(&a, 0, sizeof(a));
	const char *base = strrchr(w->app_id, '.');
	base = base ? base + 1 : w->app_id;
	/* shortened to fit the card; %.31s keeps the compiler's truncation check quiet */
	snprintf(a.name, sizeof(a.name), "%.31s", base[0] ? base : (w->title[0] ? w->title : "App"));
	a.c1 = hex("#94a3b8");
	a.c2 = hex("#475569");
	return a;
}

/* Copy s into out, shortened with an ellipsis to fit maxw at the current font. */
static void fit_text(cairo_t *cr, const char *s, double maxw, char *out, size_t outsz)
{
	cairo_text_extents_t te;
	snprintf(out, outsz, "%s", s);
	cairo_text_extents(cr, out, &te);
	if (te.x_advance <= maxw)
		return;
	size_t n = strlen(out);
	while (n > 0) {
		n--;
		while (n > 0 && (out[n] & 0xC0) == 0x80) /* keep UTF-8 sequences whole */
			n--;
		snprintf(out + n, outsz - n, "\xe2\x80\xa6" /* ellipsis */);
		cairo_text_extents(cr, out, &te);
		if (te.x_advance <= maxw)
			return;
	}
}

static void draw_card(cairo_t *cr, double u, struct win *w, double x, double y, int pressed)
{
	double cw = CARD_W * u, ch = CARD_H * u, dx = 0, alpha = 1;
	char buf[128];
	struct app a = app_for_win(w);

	w->x = x;
	w->y = y;
	w->w = cw;
	w->h = ch;
	if (pressed && S.sw_target == SW_CARD) {
		dx = S.sw_dx;
		alpha = fmax(0.25, 1 - fabs(dx) / cw);
	}

	cairo_save(cr);
	cairo_translate(cr, x + dx, y);
	cairo_push_group(cr);
	rrect(cr, 0, 0, cw, ch, 18 * u);
	cairo_set_source_rgba(cr, 0.97, 0.97, 0.99, 1);
	cairo_fill(cr);
	/* coloured band in the app's colours behind the icon */
	cairo_save(cr);
	rrect(cr, 0, 0, cw, ch, 18 * u);
	cairo_clip(cr);
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, cw, 0);
	cairo_pattern_add_color_stop_rgba(p, 0, a.c1.r, a.c1.g, a.c1.b, 0.30);
	cairo_pattern_add_color_stop_rgba(p, 1, a.c2.r, a.c2.g, a.c2.b, 0.30);
	cairo_set_source(cr, p);
	cairo_rectangle(cr, 0, 0, cw, 86 * u);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	cairo_restore(cr);

	draw_icon_at(cr, &a, 16 * u, 18 * u, 52 * u, 0);

	/* close button */
	cairo_arc(cr, cw - 22 * u, 22 * u, CLOSE_R * u, 0, 2 * M_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, pressed && S.sw_target == SW_CLOSE ? 0.35 : 0.18);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, 2.2 * u);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	double k = 5 * u, cx = cw - 22 * u, cy = 22 * u;
	cairo_move_to(cr, cx - k, cy - k);
	cairo_line_to(cr, cx + k, cy + k);
	cairo_move_to(cr, cx + k, cy - k);
	cairo_line_to(cr, cx - k, cy + k);
	cairo_stroke(cr);

	/* title and app name */
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 14 * u);
	cairo_set_source_rgb(cr, 0.07, 0.08, 0.12);
	fit_text(cr, a.name, cw - 32 * u, buf, sizeof(buf));
	cairo_move_to(cr, 16 * u, 112 * u);
	cairo_show_text(cr, buf);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 12 * u);
	cairo_set_source_rgb(cr, 0.38, 0.40, 0.46);
	fit_text(cr, w->title[0] ? w->title : w->app_id, cw - 32 * u, buf, sizeof(buf));
	cairo_move_to(cr, 16 * u, 134 * u);
	cairo_show_text(cr, buf);
	if (pressed && S.sw_target == SW_CARD) {
		rrect(cr, 0, 0, cw, ch, 18 * u);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.06);
		cairo_fill(cr);
	}
	cairo_pop_group_to_source(cr);
	cairo_paint_with_alpha(cr, alpha);
	cairo_restore(cr);
}

static void draw_switcher(cairo_t *cr, double u, double H, const struct tm *tm)
{
	double w = S.w;
	char buf[64];

	cairo_set_source_rgba(cr, 0.03, 0.03, 0.07, 0.88);
	cairo_paint(cr);
	if (!S.bar)
		draw_status_bar(cr, u, tm);

	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 22 * u);
	cairo_move_to(cr, 20 * u, 66 * u);
	cairo_show_text(cr, "Recent apps");

	for (int i = 0; i < nwins; i++)
		wins[i].w = 0;
	int shown = 0, open = wins_open(), max = SWITCHER_COLS * SWITCHER_ROWS;
	for (int i = 0; i < nwins && shown < max; i++) {
		if (wins[i].closing)
			continue;
		int col = shown % SWITCHER_COLS, row = shown / SWITCHER_COLS;
		draw_card(cr, u, &wins[i], (CARD_X0 + col * (CARD_W + CARD_GAP)) * u,
			  (CARD_Y0 + row * (CARD_H + CARD_GAP)) * u, S.sw_win == i);
		shown++;
	}
	if (open > shown) {
		snprintf(buf, sizeof(buf), "+%d more", open - shown);
		cairo_text_extents_t te;
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 14 * u);
		cairo_text_extents(cr, buf, &te);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.7);
		cairo_move_to(cr, w - 20 * u - te.x_advance, 66 * u);
		cairo_show_text(cr, buf);
	}

	S.clear_w = 0;
	if (!open) {
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 18 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
		text_centered(cr, "No recent apps", w / 2, H / 2 * u);
		cairo_set_font_size(cr, 13 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
		text_centered(cr, "Tap anywhere to go back", w / 2, (H / 2 + 26) * u);
		return;
	}

	/* Clear all */
	S.clear_w = 130 * u;
	S.clear_h = 40 * u;
	S.clear_x = (w - S.clear_w) / 2;
	S.clear_y = (H - 84) * u;
	rrect(cr, S.clear_x, S.clear_y, S.clear_w, S.clear_h, S.clear_h / 2);
	cairo_set_source_rgba(cr, 1, 1, 1, S.sw_target == SW_CLEAR ? 0.32 : 0.18);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 14 * u);
	text_centered(cr, "Clear all", w / 2, S.clear_y + 25 * u);
}

static void draw(cairo_t *cr)
{
	double w = S.w, h = S.h, u = w / 360.0, H = h / u - nav_home_dp();
	time_t t = time(NULL);
	struct tm tm;
	char buf[64];
	localtime_r(&t, &tm);
	S.last_min = tm.tm_min;

	draw_wallpaper(cr, w, h);

	if (!S.bar)
		draw_status_bar(cr, u, &tm);

	/* clock widget */
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	draw_big_clock(cr, &tm, w / 2, 122 * u, 72 * u);
	cairo_set_font_size(cr, 16 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
	strftime(buf, sizeof(buf), "%A, %-d %B", &tm);
	text_centered(cr, buf, w / 2, 152 * u);

	/* app grid */
	double icon = 58 * u, cellw = (360 - 2 * 14) / 4.0 * u, gx = 14 * u, gy = 196 * u;
	double rowh = 98 * u;
	int gi = 0;
	double grid_bottom = (H - 132 - 10) * u; /* above the page indicator */
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	for (int i = 0; i < napps; i++) {
		if (apps[i].dock)
			continue;
		int col = gi % 4, row = gi / 4;
		double ix = gx + col * cellw + (cellw - icon) / 2, iy = gy + row * rowh;
		if (iy + icon + 24 * u > grid_bottom) { /* no room: more pages come later */
			apps[i].s = 0;
			continue;
		}
		draw_icon(cr, &apps[i], ix, iy, icon, S.pressed == i);
		cairo_set_font_size(cr, 12 * u);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
		text_centered(cr, apps[i].name, ix + icon / 2 + 0.8 * u, iy + icon + 19.8 * u);
		cairo_set_source_rgb(cr, 1, 1, 1);
		text_centered(cr, apps[i].name, ix + icon / 2, iy + icon + 19 * u);
		gi++;
	}

	/* page indicator */
	double dy = (H - 132) * u;
	for (int i = 0; i < 3; i++) {
		cairo_arc(cr, w / 2 + (i - 1) * 12 * u, dy, 3 * u, 0, 2 * M_PI);
		cairo_set_source_rgba(cr, 1, 1, 1, i == 0 ? 0.95 : 0.4);
		cairo_fill(cr);
	}

	/* dock */
	double dkx = 12 * u, dkw = 336 * u, dkh = 86 * u, dky = (H - 114) * u;
	rrect(cr, dkx, dky, dkw, dkh, 30 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.16);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
	cairo_set_line_width(cr, 1 * u);
	cairo_stroke(cr);
	int di = 0, ndock = 0;
	for (int i = 0; i < napps; i++)
		ndock += apps[i].dock;
	if (ndock > MAX_DOCK)
		ndock = MAX_DOCK;
	double dcell = ndock ? dkw / ndock : 0;
	for (int i = 0; i < napps; i++) {
		if (!apps[i].dock)
			continue;
		if (di >= ndock) {
			apps[i].s = 0;
			continue;
		}
		double ix = dkx + di * dcell + (dcell - icon) / 2, iy = dky + (dkh - icon) / 2;
		draw_icon(cr, &apps[i], ix, iy, icon, S.pressed == i);
		di++;
	}

	/* gesture pill (gesture navigation: swipe up here) */
	if (!nav_shown()) {
		rrect(cr, w / 2 - 60 * u, h - 12 * u, 120 * u, 5 * u, 2.5 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
		cairo_fill(cr);
	}

	/* toast */
	if (S.toast[0] && now_mono() < S.toast_until) {
		cairo_text_extents_t te;
		cairo_set_font_size(cr, 14 * u);
		cairo_text_extents(cr, S.toast, &te);
		double tw = te.x_advance + 36 * u, th = 40 * u, tx = (w - tw) / 2, ty = dky - th - 44 * u;
		rrect(cr, tx, ty, tw, th, th / 2);
		cairo_set_source_rgba(cr, 0.06, 0.06, 0.10, 0.88);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		text_centered(cr, S.toast, w / 2, ty + 25 * u);
	} else {
		S.toast[0] = 0;
	}

	if (S.mode == MODE_SWITCHER)
		draw_switcher(cr, u, H, &tm);
	if (S.prompt)
		draw_prompt(cr, u, w, h);
}

/* ---------- shm buffers ---------- */

static void buffer_release(void *data, struct wl_buffer *wl)
{
	(void)wl;
	struct buffer *b = data;
	b->busy = 0;
}
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static void buffer_free(struct buffer *b)
{
	if (b->wl)
		wl_buffer_destroy(b->wl);
	if (b->data)
		munmap(b->data, b->size);
	memset(b, 0, sizeof(*b));
}

static int buffer_init(struct buffer *b, int w, int h, int alpha)
{
	int stride = cairo_format_stride_for_width(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, w);
	size_t size = (size_t)stride * h;
	int fd = memfd_create("tantraos-home", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) {
		close(fd);
		return -1;
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, size);
	b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, stride,
					  alpha ? WL_SHM_FORMAT_ARGB8888 : WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(b->wl, &buffer_listener, b);
	b->data = data;
	b->size = size;
	b->w = w;
	b->h = h;
	b->busy = 0;
	return 0;
}

/* A size in buffer pixels, rounded to a whole multiple of the buffer scale
 * (the compositor refuses other sizes). */
static int scaled_round(double v)
{
	int n = (int)lround(v / S.scale);
	return (n < 1 ? 1 : n) * S.scale;
}

static void redraw(void)
{
	struct buffer *b = NULL;
	for (int i = 0; i < 2; i++)
		if (!S.buf[i].busy) {
			b = &S.buf[i];
			break;
		}
	if (!b)
		return; /* both in use; stay dirty and retry on release */
	if (b->w != S.w || b->h != S.h) {
		buffer_free(b);
		if (buffer_init(b, S.w, S.h, 0) < 0) {
			fprintf(stderr, "tantraos-home: buffer allocation failed\n");
			S.running = 0;
			return;
		}
	}
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_RGB24, b->w);
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_RGB24, b->w, b->h, stride);
	cairo_t *cr = cairo_create(cs);
	draw(cr);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);

	wl_surface_set_buffer_scale(S.surf, S.scale);
	wl_surface_attach(S.surf, b->wl, 0, 0);
	wl_surface_damage_buffer(S.surf, 0, 0, b->w, b->h);
	wl_surface_commit(S.surf);
	b->busy = 1;
	S.dirty = 0;
}

/* ---------- status bar surface ---------- */

/* Ask the compositor to show a status bar surface above all apps. Tapping or
 * pulling it down opens the notification list (quick settings join it in M1.8). */
static void bar_init(void)
{
	S.bar = wl_compositor_create_surface(S.comp);
	tantraos_shell_v1_set_status_bar(S.shell, S.bar);
	S.bar_dirty = 1;
}

static void bar_redraw(void)
{
	double u = S.w / 360.0;
	int h = scaled_round(BAR_HEIGHT_DP * u);
	struct buffer *b = NULL;
	for (int i = 0; i < 2; i++)
		if (!S.barbuf[i].busy) {
			b = &S.barbuf[i];
			break;
		}
	if (!b)
		return; /* stays dirty; retried after a release */
	if (b->w != S.w || b->h != h) {
		buffer_free(b);
		if (buffer_init(b, S.w, h, 1) < 0)
			return;
	}
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, b->w);
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, b->w, b->h, stride);
	cairo_t *cr = cairo_create(cs);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	/* faint shade so white icons stay readable over light wallpapers */
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgba(p, 0, 0, 0, 0, 0.22);
	cairo_pattern_add_color_stop_rgba(p, 1, 0, 0, 0, 0);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	draw_status_bar(cr, u, &tm);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);

	wl_surface_set_buffer_scale(S.bar, S.scale);
	wl_surface_attach(S.bar, b->wl, 0, 0);
	wl_surface_damage_buffer(S.bar, 0, 0, b->w, b->h);
	wl_surface_commit(S.bar);
	b->busy = 1;
	S.bar_dirty = 0;
}

/* ---------- lock screen ---------- */

/* PIN pad layout in dp: 3 columns x 4 rows of round keys. */
#define PAD_KEY_R 32.0
#define PAD_ROW0 350.0
#define PAD_ROW_H 80.0
static const double pad_col_x[3] = { 84, 180, 276 };
/* keys: '0'-'9', 'B' backspace, 'K' OK */
static const char pad_keys[12] = { '1', '2', '3', '4', '5', '6', '7', '8', '9', 'B', '0', 'K' };
#define PAD_CANCEL_Y 668.0     /* "Cancel" text baseline */

static void pin_clear(void)
{
	explicit_bzero(S.pin, sizeof(S.pin));
	S.pin_len = 0;
}

/* Ask tantraos-pin whether a PIN is set and whether a lockout is running.
 * No hashing happens for "status", so this is quick. */
static void pin_status(void)
{
	FILE *f = popen(PIN_TOOL " status 2>/dev/null", "r");
	char line[64];
	S.has_pin = 0;
	S.storage_locked = 0;
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		int secs;
		if (!strncmp(line, "set", 3))
			S.has_pin = 1;
		else if (!strncmp(line, "storage locked", 14))
			S.storage_locked = 1;
		else if (sscanf(line, "wait %d", &secs) == 1)
			S.lockout_until = now_mono() + secs;
	}
	pclose(f);
}

static void lock_unlock(void)
{
	if (S.shell)
		tantraos_shell_v1_unlock(S.shell);
}

static void pin_submit(void);

static void lock_open_pad(void)
{
	pin_status();
	if (!S.has_pin) { /* no PIN: swipe is enough */
		if (S.storage_locked) /* first unlock since boot: tantraos-pin unlocks the storage too */
			pin_submit();
		else
			lock_unlock();
		return;
	}
	S.lock_pad = 1;
	S.lock_msg[0] = 0;
	pin_clear();
	S.lock_dirty = 1;
}

static void lock_close_pad(void)
{
	S.lock_pad = 0;
	S.lock_msg[0] = 0;
	pin_clear();
	S.lock_dirty = 1;
}

/* Run "tantraos-pin check" with the PIN on its stdin (never on the command
 * line); the answer is read from its stdout in the main loop. */
static void pin_submit(void)
{
	int in[2], out[2];
	if (S.check_fd >= 0)
		return;
	if (S.has_pin && S.pin_len < PIN_MIN) {
		snprintf(S.lock_msg, sizeof(S.lock_msg), "PIN has at least %d digits", PIN_MIN);
		S.lock_dirty = 1;
		return;
	}
	if (pipe2(in, O_CLOEXEC) < 0)
		goto fail;
	if (pipe2(out, O_CLOEXEC) < 0) {
		close(in[0]);
		close(in[1]);
		goto fail;
	}
	pid_t pid = fork();
	if (pid == 0) {
		dup2(in[0], 0);
		dup2(out[1], 1);
		execl(PIN_TOOL, "tantraos-pin", "check", (char *)NULL);
		_exit(3);
	}
	close(in[0]);
	close(out[1]);
	if (pid < 0) {
		close(in[1]);
		close(out[0]);
		goto fail;
	}
	char buf[PIN_MAX + 2];
	memcpy(buf, S.pin, S.pin_len);
	buf[S.pin_len] = '\n';
	ssize_t n = write(in[1], buf, S.pin_len + 1); /* fits in the pipe buffer */
	explicit_bzero(buf, sizeof(buf));
	close(in[1]);
	pin_clear();
	if (n < 0) {
		close(out[0]);
		goto fail;
	}
	S.check_fd = out[0];
	S.check_len = 0;
	snprintf(S.lock_msg, sizeof(S.lock_msg), "Checking\xe2\x80\xa6");
	S.lock_dirty = 1;
	return;
fail:
	pin_clear();
	snprintf(S.lock_msg, sizeof(S.lock_msg), "Could not check the PIN");
	S.lock_dirty = 1;
}

/* tantraos-pin finished: act on its answer. */
static void pin_result(void)
{
	int secs;
	S.check_out[S.check_len] = 0;
	close(S.check_fd);
	S.check_fd = -1;
	if (!strncmp(S.check_out, "ok", 2) || !strncmp(S.check_out, "none", 4)) {
		S.lock_msg[0] = 0;
		lock_unlock();
	} else if (sscanf(S.check_out, "wait %d", &secs) == 1) {
		S.lockout_until = now_mono() + secs;
		S.lock_msg[0] = 0;
	} else if (!strncmp(S.check_out, "wrong", 5)) {
		snprintf(S.lock_msg, sizeof(S.lock_msg), "Wrong PIN");
	} else {
		snprintf(S.lock_msg, sizeof(S.lock_msg), "Could not check the PIN");
	}
	S.lock_dirty = 1;
}

static void pin_read_result(void)
{
	ssize_t n = read(S.check_fd, S.check_out + S.check_len,
			 sizeof(S.check_out) - 1 - S.check_len);
	if (n > 0) {
		S.check_len += n;
		if (S.check_len < sizeof(S.check_out) - 1)
			return; /* more may follow; done at end of file */
	} else if (n < 0 && errno == EINTR) {
		return;
	}
	pin_result();
}

static int locked_out(void)
{
	return S.lockout_until > now_mono();
}

static void pad_key(char k)
{
	if (S.check_fd >= 0 || locked_out())
		return;
	if (k >= '0' && k <= '9') {
		if (S.pin_len < PIN_MAX)
			S.pin[S.pin_len++] = k;
		S.lock_msg[0] = 0;
	} else if (k == 'B') {
		if (S.pin_len > 0)
			S.pin[--S.pin_len] = 0;
	} else if (k == 'K') {
		pin_submit();
	}
	S.lock_dirty = 1;
}

static int pad_hit(double x, double y)
{
	double u = S.w / 360.0;
	for (int i = 0; i < 12; i++) {
		double cx = pad_col_x[i % 3] * u, cy = (PAD_ROW0 + (i / 3) * PAD_ROW_H) * u;
		if (hypot(x - cx, y - cy) <= (PAD_KEY_R + 6) * u)
			return i;
	}
	return -1;
}

static void draw_lock_icon(cairo_t *cr, double cx, double cy, double u)
{
	cairo_new_path(cr); /* text leaves a current point; do not join it */
	cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
	cairo_set_line_width(cr, 2.4 * u);
	cairo_arc(cr, cx, cy - 6 * u, 7 * u, M_PI, 2 * M_PI);
	cairo_line_to(cr, cx + 7 * u, cy - 1 * u);
	cairo_move_to(cr, cx - 7 * u, cy - 1 * u);
	cairo_line_to(cr, cx - 7 * u, cy - 6 * u);
	cairo_stroke(cr);
	rrect(cr, cx - 11 * u, cy - 2 * u, 22 * u, 17 * u, 3 * u);
	cairo_fill(cr);
}

static void draw_backspace(cairo_t *cr, double cx, double cy, double u)
{
	cairo_new_path(cr);
	cairo_set_line_width(cr, 2.2 * u);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_move_to(cr, cx - 14 * u, cy);
	cairo_line_to(cr, cx - 6 * u, cy - 9 * u);
	cairo_line_to(cr, cx + 13 * u, cy - 9 * u);
	cairo_line_to(cr, cx + 13 * u, cy + 9 * u);
	cairo_line_to(cr, cx - 6 * u, cy + 9 * u);
	cairo_close_path(cr);
	cairo_move_to(cr, cx - 1 * u, cy - 4 * u);
	cairo_line_to(cr, cx + 7 * u, cy + 4 * u);
	cairo_move_to(cr, cx + 7 * u, cy - 4 * u);
	cairo_line_to(cr, cx - 1 * u, cy + 4 * u);
	cairo_stroke(cr);
}

static void draw_lock(cairo_t *cr)
{
	double w = S.w, h = S.h, u = w / 360.0, H = h / u;
	time_t t = time(NULL);
	struct tm tm;
	char buf[96];
	localtime_r(&t, &tm);
	S.last_min = tm.tm_min;

	draw_wallpaper(cr, w, h);
	cairo_set_source_rgba(cr, 0, 0, 0.02, S.lock_pad ? 0.62 : 0.30);
	cairo_paint(cr);
	draw_status_bar(cr, u, &tm);

	if (!S.lock_pad) {
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		draw_big_clock(cr, &tm, w / 2, 220 * u, 84 * u);
		cairo_set_font_size(cr, 18 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.88);
		strftime(buf, sizeof(buf), "%A, %-d %B", &tm);
		text_centered(cr, buf, w / 2, 256 * u);

		/* Notifications: app and title only (not the text) for privacy. */
		if (nnotifs > 0) {
			cairo_set_font_size(cr, 13 * u);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.8);
			snprintf(buf, sizeof(buf), nnotifs == 1 ? "1 notification" : "%d notifications", nnotifs);
			text_centered(cr, buf, w / 2, 296 * u);
			for (int i = 0; i < nnotifs && i < 3; i++) {
				double cy = (308 + i * 60) * u;
				char line[160];
				rrect(cr, 12 * u, cy, 336 * u, 52 * u, 14 * u);
				cairo_set_source_rgba(cr, 1, 1, 1, 0.16);
				cairo_fill(cr);
				cairo_set_source_rgba(cr, 1, 1, 1, 0.7);
				cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
				cairo_set_font_size(cr, 11 * u);
				fit_text(cr, notifs[i].app, 300 * u, line, sizeof(line));
				cairo_move_to(cr, 26 * u, cy + 19 * u);
				cairo_show_text(cr, line);
				cairo_set_source_rgb(cr, 1, 1, 1);
				cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
				cairo_set_font_size(cr, 14 * u);
				fit_text(cr, notifs[i].summary, 300 * u, line, sizeof(line));
				cairo_move_to(cr, 26 * u, cy + 39 * u);
				cairo_show_text(cr, line);
			}
			cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		}

		draw_lock_icon(cr, w / 2, (H - 118) * u, u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 14 * u);
		text_centered(cr, "Swipe up to unlock", w / 2, (H - 76) * u);
		rrect(cr, w / 2 - 60 * u, h - 12 * u, 120 * u, 5 * u, 2.5 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
		cairo_fill(cr);
		return;
	}

	/* PIN pad */
	draw_lock_icon(cr, w / 2, 150 * u, u);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 20 * u);
	text_centered(cr, "Enter PIN", w / 2, 200 * u);

	/* one dot per digit typed (no digits shown); four empty dots when empty */
	int ndots = S.pin_len ? S.pin_len : 4;
	double gap = 18 * u, dx0 = w / 2 - (ndots - 1) * gap / 2;
	for (int i = 0; i < ndots; i++) {
		cairo_new_path(cr);
		cairo_arc(cr, dx0 + i * gap, 234 * u, 5.5 * u, 0, 2 * M_PI);
		if (S.pin_len) {
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_fill(cr);
		} else {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
			cairo_set_line_width(cr, 1.5 * u);
			cairo_stroke(cr);
		}
	}

	const char *msg = S.lock_msg;
	if (locked_out()) {
		snprintf(buf, sizeof(buf), "Too many attempts. Try again in %d s",
			 (int)ceil(S.lockout_until - now_mono()));
		msg = buf;
	}
	if (msg[0]) {
		cairo_set_font_size(cr, 14 * u);
		if (!strcmp(msg, "Wrong PIN") || locked_out())
			cairo_set_source_rgb(cr, 1.0, 0.55, 0.55);
		else
			cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
		text_centered(cr, msg, w / 2, 274 * u);
	}

	for (int i = 0; i < 12; i++) {
		double cx = pad_col_x[i % 3] * u, cy = (PAD_ROW0 + (i / 3) * PAD_ROW_H) * u;
		char k = pad_keys[i];
		int pressed = S.lk_pressing && S.lk_key == i;
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, PAD_KEY_R * u, 0, 2 * M_PI);
		if (k == 'K')
			cairo_set_source_rgba(cr, 0.30, 0.55, 1.0, pressed ? 1.0 : 0.85);
		else
			cairo_set_source_rgba(cr, 1, 1, 1, pressed ? 0.38 : 0.14);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		if (k == 'B') {
			draw_backspace(cr, cx, cy, u);
		} else if (k == 'K') {
			cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
			cairo_set_font_size(cr, 18 * u);
			text_centered(cr, "OK", cx, cy + 6.5 * u);
		} else {
			char l[2] = { k, 0 };
			cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
			cairo_set_font_size(cr, 28 * u);
			text_centered(cr, l, cx, cy + 10 * u);
		}
	}
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 15 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.8);
	text_centered(cr, "Cancel", w / 2, PAD_CANCEL_Y * u);
}

static void lock_init(void)
{
	S.lock = wl_compositor_create_surface(S.comp);
	tantraos_shell_v1_set_lock_surface(S.shell, S.lock);
	S.lock_dirty = S.locked;
}

/* ---------- volume ---------- */

/* The volume keys (the shell's volume_key event) change the volume in steps,
 * and a card under the status bar shows it for a moment: on the overlay, or on
 * the lock surface while locked. Touches go through it. */
#define VOL_STEPS 15
#define VOL_SHOW_S 1.5
#define VOL_H 44.0
static void qs_refresh(void);

static struct {
	int shown;
	double until;            /* monotonic */
} VOL;

static void vol_dirty(void)
{
	if (S.locked)
		S.lock_dirty = 1;
	else
		S.ov_dirty = 1;
}

static void sh_volume_key(void *d, struct tantraos_shell_v1 *sh, int32_t step)
{
	(void)d; (void)sh;
	if (!S.sbus || !QS.valid)
		return;
	int level = (int)(QS.volume * VOL_STEPS + 50) / 100 + (step > 0 ? 1 : -1);
	level = level < 0 ? 0 : level > VOL_STEPS ? VOL_STEPS : level;
	unsigned v = (level * 100 + VOL_STEPS / 2) / VOL_STEPS;
	if (v != QS.volume)
		sd_bus_call_method_async(S.sbus, NULL, "org.tantraos.Settings", "/org/tantraos/Settings",
					 "org.freedesktop.DBus.Properties", "Set", NULL, NULL, "ssv",
					 "org.tantraos.QuickSettings1", "Volume", "u", (uint32_t)v);
	QS.volume = v;
	VOL.shown = 1;
	VOL.until = now_mono() + VOL_SHOW_S;
	vol_dirty();
}

static void draw_volume(cairo_t *cr, double u, double y)
{
	double x = 12 * u, w = 336 * u, h = VOL_H * u, cy = y + h / 2, bx = x + 52 * u, bw = w - 72 * u;
	rrect(cr, x, y, w, h, h / 2);
	cairo_set_source_rgba(cr, 0.13, 0.14, 0.18, 0.97);
	cairo_fill(cr);
	/* loudspeaker, with waves or a cross */
	double sx = x + 26 * u;
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, 1.8 * u);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_new_path(cr);
	cairo_move_to(cr, sx - 9 * u, cy - 3 * u);
	cairo_line_to(cr, sx - 5 * u, cy - 3 * u);
	cairo_line_to(cr, sx, cy - 7 * u);
	cairo_line_to(cr, sx, cy + 7 * u);
	cairo_line_to(cr, sx - 5 * u, cy + 3 * u);
	cairo_line_to(cr, sx - 9 * u, cy + 3 * u);
	cairo_close_path(cr);
	cairo_fill(cr);
	if (QS.volume == 0) {
		cairo_move_to(cr, sx + 4 * u, cy - 3 * u);
		cairo_line_to(cr, sx + 10 * u, cy + 3 * u);
		cairo_move_to(cr, sx + 10 * u, cy - 3 * u);
		cairo_line_to(cr, sx + 4 * u, cy + 3 * u);
		cairo_stroke(cr);
	} else {
		for (int i = 0; i < (QS.volume > 50 ? 2 : 1); i++) {
			cairo_new_sub_path(cr);
			cairo_arc(cr, sx + 1 * u, cy, (4 + 4 * i) * u, -M_PI / 4, M_PI / 4);
		}
		cairo_stroke(cr);
	}
	rrect(cr, bx, cy - 3 * u, bw, 6 * u, 3 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.25);
	cairo_fill(cr);
	if (QS.volume > 0) {
		double fw = bw * QS.volume / 100;
		rrect(cr, bx, cy - 3 * u, fw < 6 * u ? 6 * u : fw, 6 * u, 3 * u);
		cairo_set_source_rgb(cr, 0.45, 0.65, 1);
		cairo_fill(cr);
	}
}

static void vol_check(void)	/* hides the card when its time is over */
{
	if (!VOL.shown || now_mono() < VOL.until)
		return;
	VOL.shown = 0;
	vol_dirty();
	qs_refresh(); /* answers were ignored meanwhile */
}

/* ---------- power menu ---------- */

/* Holding the power key (the shell's power_menu event) opens it: Power off
 * and Restart, through tantraos-powerd (org.tantraos.Power1.PowerOff and
 * Reboot, which only the home screen may call). Drawn on the overlay, or on
 * the lock surface while locked, since the lock screen covers the overlay.
 * A tap outside the card closes it. */
enum pm_target { PM_NONE, PM_OFF, PM_RESTART, PM_OUTSIDE };
static int in_rect(double x, double y, double rx, double ry, double rw, double rh);

static struct {
	int shown;
	enum pm_target busy;     /* asked powerd to do this; waiting for the end */
	enum pm_target down;     /* pressed */
	char msg[96];            /* an error from powerd */
	double cx, cy, cw, ch;   /* card, set while drawing */
	double bx, by[2], bw, bh; /* buttons */
} PM;

static void pm_open(void)
{
	fprintf(stderr, "tantraos-home: power menu\n"); /* read by make test */
	PM.shown = 1;
	PM.busy = PM_NONE;
	PM.down = PM_NONE;
	PM.msg[0] = 0;
	if (S.locked) {
		S.lock_dirty = 1;
	} else {
		S.ov_mode = OV_POWER;
		S.ov_dirty = 1;
	}
}

static void pm_close(void)
{
	if (!PM.shown)
		return;
	PM.shown = 0;
	PM.down = PM_NONE;
	if (S.ov_mode == OV_POWER) {
		S.ov_mode = OV_NONE;
		S.ov_dirty = 1;
	}
	S.lock_dirty = 1;
}

static void draw_power_menu(cairo_t *cr, double u, double W, double H)
{
	static const char *const label[2] = { "Power off", "Restart" };
	static const char *const doing[2] = { "Turning off\u2026", "Restarting\u2026" };
	cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
	cairo_paint(cr);
	PM.cw = 280 * u;
	PM.ch = PM.msg[0] ? 220 * u : 196 * u;
	PM.cx = (W - PM.cw) / 2;
	PM.cy = (H - PM.ch) / 2;
	rrect(cr, PM.cx, PM.cy, PM.cw, PM.ch, 20 * u);
	cairo_set_source_rgb(cr, 0.13, 0.14, 0.18);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 17 * u);
	text_centered(cr, "Power", W / 2, PM.cy + 38 * u);
	PM.bx = PM.cx + 16 * u;
	PM.bw = PM.cw - 32 * u;
	PM.bh = 52 * u;
	for (int i = 0; i < 2; i++) {
		enum pm_target t = i ? PM_RESTART : PM_OFF;
		PM.by[i] = PM.cy + (60 + i * 64) * u;
		rrect(cr, PM.bx, PM.by[i], PM.bw, PM.bh, PM.bh / 2);
		double k = PM.down == t ? 1.25 : 1;
		if (i == 0)
			cairo_set_source_rgb(cr, 0.80 * k, 0.22 * k, 0.22 * k);
		else
			cairo_set_source_rgb(cr, 0.24 * k, 0.42 * k, 0.80 * k);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_font_size(cr, 16 * u);
		text_centered(cr, PM.busy == t ? doing[i] : label[i], W / 2, PM.by[i] + 32 * u);
	}
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	if (PM.msg[0]) {
		cairo_set_font_size(cr, 12 * u);
		cairo_set_source_rgb(cr, 1, 0.6, 0.6);
		text_centered(cr, PM.msg, W / 2, PM.cy + 204 * u);
	}
	cairo_set_font_size(cr, 13 * u);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.7);
	text_centered(cr, "Tap outside to cancel", W / 2, PM.cy + PM.ch + 28 * u);
}

static enum pm_target pm_hit(double x, double y)
{
	if (!in_rect(x, y, PM.cx, PM.cy, PM.cw, PM.ch))
		return PM_OUTSIDE;
	for (int i = 0; i < 2; i++)
		if (in_rect(x, y, PM.bx, PM.by[i], PM.bw, PM.bh))
			return i ? PM_RESTART : PM_OFF;
	return PM_NONE;
}

static void pm_dirty(void)
{
	if (S.locked)
		S.lock_dirty = 1;
	else
		S.ov_dirty = 1;
}

static int pm_reply(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	const sd_bus_error *e = sd_bus_message_get_error(m);
	if (e) {
		fprintf(stderr, "tantraos-home: power menu: %s\n", e->message ? e->message : e->name);
		snprintf(PM.msg, sizeof(PM.msg), "Could not do that: %.60s", e->message ? e->message : e->name);
		PM.busy = PM_NONE;
		pm_dirty();
	}
	return 0;
}

static void pm_press(double x, double y)
{
	PM.down = PM.busy ? PM_NONE : pm_hit(x, y);
	pm_dirty();
}

static void pm_release(double x, double y)
{
	enum pm_target t = PM.down;
	PM.down = PM_NONE;
	pm_dirty();
	if (PM.busy || t == PM_NONE || pm_hit(x, y) != t)
		return;
	if (t == PM_OUTSIDE) {
		pm_close();
		return;
	}
	const char *method = t == PM_OFF ? "PowerOff" : "Reboot";
	fprintf(stderr, "tantraos-home: power menu %s\n", method);
	if (!S.sbus || sd_bus_call_method_async(S.sbus, NULL, "org.tantraos.Power", "/org/tantraos/Power",
						"org.tantraos.Power1", method, pm_reply, NULL, "") < 0) {
		snprintf(PM.msg, sizeof(PM.msg), "Could not do that: no power service");
		return;
	}
	PM.busy = t;
	PM.msg[0] = 0;
}

static void sh_power_menu(void *d, struct tantraos_shell_v1 *sh)
{
	(void)d; (void)sh;
	pm_open();
}

static void lock_redraw(void)
{
	struct buffer *b = NULL;
	for (int i = 0; i < 2; i++)
		if (!S.lockbuf[i].busy) {
			b = &S.lockbuf[i];
			break;
		}
	if (!b)
		return;
	if (b->w != S.w || b->h != S.h) {
		buffer_free(b);
		if (buffer_init(b, S.w, S.h, 0) < 0)
			return;
	}
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_RGB24, b->w);
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_RGB24, b->w, b->h, stride);
	cairo_t *cr = cairo_create(cs);
	draw_lock(cr);
	if (PM.shown)
		draw_power_menu(cr, S.w / 360.0, S.w, S.h);
	if (VOL.shown)
		draw_volume(cr, S.w / 360.0, BN_Y * S.w / 360.0);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
	wl_surface_set_buffer_scale(S.lock, S.scale);
	wl_surface_attach(S.lock, b->wl, 0, 0);
	wl_surface_damage_buffer(S.lock, 0, 0, b->w, b->h);
	wl_surface_commit(S.lock);
	b->busy = 1;
	S.lock_dirty = 0;
}

static void lock_on_locked(void)
{
	pm_close(); /* a short press of power locks: that also closes the menu */
	S.locked = 1;
	S.ov_mode = OV_NONE; /* no banners or list over the lock screen */
	S.ov_dirty = 1;
	S.lock_pad = 0;
	S.lock_msg[0] = 0;
	pin_clear();
	pin_status();
	/* whatever was half-done on the home screen is dropped */
	S.mode = MODE_HOME;
	S.pressed = -1;
	S.sw_target = SW_NONE;
	S.dirty = 1;
	S.lock_dirty = 1;
}

static void lock_on_unlocked(void)
{
	pm_close();
	S.locked = 0;
	S.lock_pad = 0;
	S.lk_pressing = 0;
	pin_clear();
	if (S.lock) { /* hide it and give the memory back until the next lock */
		wl_surface_attach(S.lock, NULL, 0, 0);
		wl_surface_commit(S.lock);
	}
	for (int i = 0; i < 2; i++)
		buffer_free(&S.lockbuf[i]);
	S.dirty = 1;
}

static void lock_press(double x, double y)
{
	if (PM.shown) {
		pm_press(x, y);
		return;
	}
	S.lk_x0 = x;
	S.lk_y0 = y;
	S.lk_pressing = 1;
	S.lk_key = S.lock_pad ? pad_hit(x, y) : -1;
	S.lock_dirty = 1;
}

static void lock_release(double x, double y)
{
	double u = S.w / 360.0, dy = y - S.lk_y0;
	if (PM.shown) {
		pm_release(x, y);
		return;
	}
	if (!S.lk_pressing)
		return;
	S.lk_pressing = 0;
	S.lock_dirty = 1;
	if (!S.lock_pad) {
		if (dy < -0.12 * S.h)
			lock_open_pad();
		return;
	}
	if (dy > 0.12 * S.h) { /* swipe down: back to the clock */
		lock_close_pad();
		return;
	}
	int k = pad_hit(x, y);
	if (k >= 0 && k == S.lk_key) {
		pad_key(pad_keys[k]);
	} else if (S.lk_key < 0 && fabs(y - PAD_CANCEL_Y * u) < 22 * u &&
		   fabs(x - S.w / 2) < 60 * u) {
		lock_close_pad();
	}
	S.lk_key = -1;
}

static void lock_key(uint32_t key)
{
	static const struct { uint32_t code; char k; } digits[] = {
		{ KEY_0, '0' }, { KEY_1, '1' }, { KEY_2, '2' }, { KEY_3, '3' }, { KEY_4, '4' },
		{ KEY_5, '5' }, { KEY_6, '6' }, { KEY_7, '7' }, { KEY_8, '8' }, { KEY_9, '9' },
		{ KEY_KP0, '0' }, { KEY_KP1, '1' }, { KEY_KP2, '2' }, { KEY_KP3, '3' }, { KEY_KP4, '4' },
		{ KEY_KP5, '5' }, { KEY_KP6, '6' }, { KEY_KP7, '7' }, { KEY_KP8, '8' }, { KEY_KP9, '9' },
	};
	char k = 0;
	for (size_t i = 0; i < sizeof(digits) / sizeof(digits[0]); i++)
		if (digits[i].code == key)
			k = digits[i].k;
	if (key == KEY_BACKSPACE)
		k = 'B';
	else if (key == KEY_ENTER || key == KEY_KPENTER)
		k = 'K';

	if (!S.lock_pad) {
		if (k == 'K' || key == KEY_SPACE || key == KEY_UP) {
			lock_open_pad();
		} else if (k >= '0' && k <= '9') {
			lock_open_pad();
			if (S.lock_pad)
				pad_key(k);
		}
		return;
	}
	if (key == KEY_ESC)
		lock_close_pad();
	else if (k)
		pad_key(k);
}

/* ---------- notifications ---------- */

#define NOTIFY_NAME "org.freedesktop.Notifications"
#define LIST_PATH "/org/tantraos/Notifications"
#define LIST_IFACE "org.tantraos.NotificationList1"
/* pull-down list layout (dp) */
#define SH_CARD_X 12.0
#define SH_CARD_W 336.0
#define SH_CARD_H 76.0
#define SH_CARD_GAP 10.0
#define SH_Y0 264.0
/* quick settings at the top of the pull-down panel (dp) */
#define QS_X 12.0
#define QS_W 336.0
#define QS_GAP 8.0
#define QS_TILE_W ((QS_W - 2 * QS_GAP) / 3)
#define QS_TILE_H 56.0
#define QS_Y0 40.0
#define QS_SLIDER_Y 172.0
#define QS_SLIDER_H 40.0
#define QS_NAME "org.tantraos.Settings"
#define QS_PATH "/org/tantraos/Settings"
#define QS_IFACE "org.tantraos.QuickSettings1"

static int in_rect(double x, double y, double rx, double ry, double rw, double rh);

static void notifs_changed(void)
{
	S.bar_dirty = 1;
	S.lock_dirty = 1;
	if (S.ov_mode == OV_SHADE)
		S.ov_dirty = 1;
	if (S.ov_mode == OV_BANNER) { /* hide the banner if it was dismissed elsewhere */
		int found = 0;
		for (int i = 0; i < nnotifs; i++)
			found |= notifs[i].id == S.banner.id;
		if (!found) {
			S.ov_mode = OV_NONE;
			S.ov_dirty = 1;
		}
	}
}

static int list_reply(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	struct notif tmp[MAX_NOTIFS];
	int n = 0, r;
	if (sd_bus_message_is_method_error(m, NULL))
		return 0;
	if ((r = sd_bus_message_enter_container(m, 'a', "(usssyxas)")) < 0)
		return 0;
	while ((r = sd_bus_message_enter_container(m, 'r', "usssyxas")) > 0) {
		uint32_t id;
		const char *app, *summary, *body;
		uint8_t urg;
		int64_t t;
		if (sd_bus_message_read(m, "usssyx", &id, &app, &summary, &body, &urg, &t) < 0 ||
		    sd_bus_message_skip(m, "as") < 0)
			return 0;
		sd_bus_message_exit_container(m);
		if (n == MAX_NOTIFS)
			continue;
		struct notif *x = &tmp[n++];
		memset(x, 0, sizeof(*x));
		x->id = id;
		snprintf(x->app, sizeof(x->app), "%s", app);
		snprintf(x->summary, sizeof(x->summary), "%s", summary);
		snprintf(x->body, sizeof(x->body), "%s", body);
		x->urgency = urg;
		x->time_usec = t;
	}
	/* the daemon lists oldest first; keep newest first */
	for (int i = 0; i < n; i++)
		notifs[i] = tmp[n - 1 - i];
	nnotifs = n;
	if (S.sh_card >= nnotifs) {
		S.sh_card = -1;
		S.sh_target = SH_NONE;
	}
	notifs_changed();
	return 0;
}

static void list_refresh(void)
{
	if (S.nbus)
		sd_bus_call_method_async(S.nbus, NULL, NOTIFY_NAME, LIST_PATH, LIST_IFACE, "List",
					 list_reply, NULL, "");
}

static int on_changed(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)m; (void)data; (void)err;
	list_refresh();
	return 0;
}

static int on_posted(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	uint32_t id;
	const char *app, *summary, *body;
	uint8_t urg;
	if (sd_bus_message_read(m, "usssy", &id, &app, &summary, &body, &urg) < 0)
		return 0;
	if (S.locked || S.ov_mode == OV_SHADE || S.ov_mode == OV_POWER)
		return 0; /* the list on screen shows it already, or the power menu is up */
	if (QS.valid && QS.on[QS_DND] && urg < 2)
		return 0; /* do not disturb: only critical ones get a banner */
	memset(&S.banner, 0, sizeof(S.banner));
	S.banner.id = id;
	snprintf(S.banner.app, sizeof(S.banner.app), "%s", app);
	snprintf(S.banner.summary, sizeof(S.banner.summary), "%s", summary);
	snprintf(S.banner.body, sizeof(S.banner.body), "%s", body);
	S.banner.urgency = urg;
	S.banner.time_usec = 0;
	S.banner_until = now_mono() + (urg >= 2 ? BANNER_CRITICAL_S : BANNER_S);
	S.ov_mode = OV_BANNER;
	S.ov_dirty = 1;
	return 0;
}

/* Connect to the session bus (DBUS_SESSION_BUS_ADDRESS). Without one the
 * home screen works as before, just without notifications. */
static void nbus_init(void)
{
	int r = sd_bus_open_user(&S.nbus);
	if (r < 0) {
		fprintf(stderr, "tantraos-home: no session bus (%s), notifications off\n", strerror(-r));
		S.nbus = NULL;
		return;
	}
	fprintf(stderr, "tantraos-home: connected to the session bus\n");
	sd_bus_match_signal(S.nbus, NULL, NULL, LIST_PATH, LIST_IFACE, "Changed", on_changed, NULL);
	sd_bus_match_signal(S.nbus, NULL, NULL, LIST_PATH, LIST_IFACE, "Posted", on_posted, NULL);
	list_refresh();
}

static void notif_call(const char *method, uint32_t id, const char *action)
{
	if (!S.nbus)
		return;
	if (!strcmp(method, "DismissAll"))
		sd_bus_call_method_async(S.nbus, NULL, NOTIFY_NAME, LIST_PATH, LIST_IFACE, method,
					 NULL, NULL, "");
	else if (action)
		sd_bus_call_method_async(S.nbus, NULL, NOTIFY_NAME, LIST_PATH, LIST_IFACE, method,
					 NULL, NULL, "us", id, action);
	else
		sd_bus_call_method_async(S.nbus, NULL, NOTIFY_NAME, LIST_PATH, LIST_IFACE, method,
					 NULL, NULL, "u", id);
}

/* ---------- quick settings (tantraos-settingsd, system bus) ---------- */

static void qs_changed(void)
{
	S.bar_dirty = 1;
	S.nav_dirty = 1;
	S.lock_dirty = 1;
	if (S.ov_mode == OV_SHADE)
		S.ov_dirty = 1;
}

static void kb_set_scripts(const char *ids);

static int qs_reply(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	const char *name;
	int r;
	if (sd_bus_message_is_method_error(m, NULL)) {
		if (QS.valid) {
			QS.valid = 0;
			qs_changed();
		}
		return 0;
	}
	if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0)
		return 0;
	while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
		int done = 0;
		if (sd_bus_message_read(m, "s", &name) < 0)
			return 0;
		for (int i = 0; i < QS_NTILES && !done; i++)
			if (!strcmp(name, qs_prop[i])) {
				int v;
				if (sd_bus_message_read(m, "v", "b", &v) >= 0)
					QS.on[i] = v;
				done = 1;
			}
		if (!done && !strcmp(name, "GestureNavigation")) {
			int v;
			if (sd_bus_message_read(m, "v", "b", &v) >= 0 && v != QS.gestures) {
				QS.gestures = v;
				S.dirty = 1; /* the dock moves */
			}
			done = 1;
		}
		if (!done && !strcmp(name, "Keyboards")) {
			const char *v;
			if (sd_bus_message_read(m, "v", "s", &v) >= 0)
				kb_set_scripts(v);
			done = 1;
		}
		if (!done && !strcmp(name, "Brightness")) {
			uint32_t v;
			if (sd_bus_message_read(m, "v", "u", &v) >= 0 && v >= 1 && v <= 100)
				QS.brightness = v;
			done = 1;
		}
		if (!done && !strcmp(name, "Volume")) {
			uint32_t v;
			/* while the keys change it, answers to earlier steps still come in */
			if (sd_bus_message_read(m, "v", "u", &v) >= 0 && v <= 100 && !VOL.shown)
				QS.volume = v;
			done = 1;
		}
		if (!done)
			sd_bus_message_skip(m, "v");
		sd_bus_message_exit_container(m);
	}
	QS.valid = 1;
	qs_changed();
	return 0;
}

static void qs_refresh(void)
{
	if (S.sbus)
		sd_bus_call_method_async(S.sbus, NULL, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties",
					 "GetAll", qs_reply, NULL, "s", QS_IFACE);
}

static int vpn_reply(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	const char *st;
	if (sd_bus_message_is_method_error(m, NULL) || sd_bus_message_read(m, "v", "s", &st) < 0)
		return 0;
	int v = !strcmp(st, "connected") ? 2 : strcmp(st, "off") ? 1 : 0;
	if (v != QS.vpn) {
		QS.vpn = v;
		qs_changed();
	}
	return 0;
}

static void vpn_refresh(void)
{
	if (S.sbus)
		sd_bus_call_method_async(S.sbus, NULL, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties",
					 "Get", vpn_reply, NULL, "ss", "org.tantraos.Vpn1", "State");
}

static int on_qs_props(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	const char *iface = NULL;
	if (sd_bus_message_read(m, "s", &iface) >= 0 && iface && !strcmp(iface, "org.tantraos.Vpn1"))
		vpn_refresh();
	else if (iface && !strcmp(iface, "org.tantraos.Time1")) {
		tzset(); /* a new time zone or clock format */
		clock_format_read();
		S.dirty = S.bar_dirty = S.lock_dirty = S.ov_dirty = 1;
	} else
		qs_refresh(); /* one call gets every value, including linked ones (flight mode) */
	return 0;
}

static void qs_init(void)
{
	int r = sd_bus_open_system(&S.sbus);
	if (r < 0) {
		fprintf(stderr, "tantraos-home: no system bus (%s), quick settings off\n", strerror(-r));
		S.sbus = NULL;
		return;
	}
	sd_bus_match_signal(S.sbus, NULL, NULL, QS_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
			    on_qs_props, NULL);
	qs_refresh();
	vpn_refresh();
}

/* ---------- battery (tantraos-powerd, system bus) ---------- */

#define PW_NAME "org.tantraos.Power"
#define PW_PATH "/org/tantraos/Power"
#define PW_IFACE "org.tantraos.Power1"

static int pw_reply(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)data; (void)err;
	const char *name;
	if (sd_bus_message_is_method_error(m, NULL)) {
		PW.valid = 0; /* back to sysfs */
		qs_changed();
		return 0;
	}
	if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0)
		return 0;
	while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
		if (sd_bus_message_read(m, "s", &name) < 0)
			return 0;
		if (!strcmp(name, "Level"))
			sd_bus_message_read(m, "v", "i", &PW.level);
		else if (!strcmp(name, "Plugged"))
			sd_bus_message_read(m, "v", "b", &PW.plugged);
		else
			sd_bus_message_skip(m, "v");
		sd_bus_message_exit_container(m);
	}
	PW.valid = 1;
	qs_changed(); /* redraws the status bar and the lock screen */
	return 0;
}

static void pw_refresh(void)
{
	if (S.sbus)
		sd_bus_call_method_async(S.sbus, NULL, PW_NAME, PW_PATH, "org.freedesktop.DBus.Properties",
					 "GetAll", pw_reply, NULL, "s", PW_IFACE);
}

static int on_pw_props(sd_bus_message *m, void *data, sd_bus_error *err)
{
	(void)m; (void)data; (void)err;
	pw_refresh();
	return 0;
}

static void pw_init(void)
{
	if (!S.sbus)
		return;
	sd_bus_match_signal(S.sbus, NULL, NULL, PW_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
			    on_pw_props, NULL);
	/* powerd starting later (or restarting) takes the name */
	sd_bus_match_signal(S.sbus, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
			    "NameOwnerChanged", on_pw_props, NULL);
	pw_refresh();
}

static void qs_toggle(int i)
{
	if (!S.sbus || !QS.valid)
		return;
	QS.on[i] = !QS.on[i]; /* show it at once; the service's answer follows */
	sd_bus_call_method_async(S.sbus, NULL, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "Set",
				 NULL, NULL, "ssv", QS_IFACE, qs_prop[i], "b", QS.on[i]);
	qs_changed();
}

static void qs_set_brightness(unsigned v)
{
	if (!S.sbus || !QS.valid || v == QS.brightness)
		return;
	QS.brightness = v;
	sd_bus_call_method_async(S.sbus, NULL, QS_NAME, QS_PATH, "org.freedesktop.DBus.Properties", "Set",
				 NULL, NULL, "ssv", QS_IFACE, "Brightness", "u", (uint32_t)v);
	S.ov_dirty = 1;
}

static void qs_tile_rect(int i, double u, double *x, double *y, double *w, double *h)
{
	*x = (QS_X + (i % 3) * (QS_TILE_W + QS_GAP)) * u;
	*y = (QS_Y0 + (i / 3) * (QS_TILE_H + QS_GAP)) * u;
	*w = QS_TILE_W * u;
	*h = QS_TILE_H * u;
}

static unsigned qs_brightness_at(double x, double u)
{
	double f = (x - QS_X * u) / (QS_W * u);
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	return 1 + (unsigned)lround(f * 99);
}

static void draw_quick_settings(cairo_t *cr, double u)
{
	char buf[64];
	for (int i = 0; i < QS_NTILES; i++) {
		double x, y, w, h;
		int on = QS.valid && QS.on[i];
		qs_tile_rect(i, u, &x, &y, &w, &h);
		rrect(cr, x, y, w, h, 14 * u);
		if (on)
			cairo_set_source_rgb(cr, 0.36, 0.55, 1.0);
		else
			cairo_set_source_rgba(cr, 1, 1, 1, S.sh_target == SH_TILE && S.sh_tile == i ? 0.22 : 0.12);
		cairo_fill(cr);
		if (on && S.sh_target == SH_TILE && S.sh_tile == i) { /* pressed */
			rrect(cr, x, y, w, h, 14 * u);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.15);
			cairo_fill(cr);
		}
		double a = QS.valid ? 1.0 : 0.4;
		cairo_set_source_rgba(cr, 1, 1, 1, a);
		draw_qs_icon(cr, i, x + 19 * u, y + 16 * u, 8 * u);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
		cairo_set_font_size(cr, 11 * u);
		fit_text(cr, qs_label[i], w - 14 * u, buf, sizeof(buf));
		cairo_move_to(cr, x + 10 * u, y + 36 * u);
		cairo_show_text(cr, buf);
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 10.5 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.75 * a);
		cairo_move_to(cr, x + 10 * u, y + 49 * u);
		cairo_show_text(cr, !QS.valid ? "Unavailable" : on ? "On" : "Off");
	}
	/* brightness slider */
	double sx = QS_X * u, sy = QS_SLIDER_Y * u, sw = QS_W * u, sh = QS_SLIDER_H * u;
	double f = (QS.brightness - 1) / 99.0;
	rrect(cr, sx, sy, sw, sh, sh / 2);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
	cairo_fill(cr);
	double fw = sh + (sw - sh) * f;
	rrect(cr, sx, sy, fw, sh, sh / 2);
	cairo_set_source_rgba(cr, 1, 1, 1, QS.valid ? 0.9 : 0.3);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 0.10, 0.12, 0.18);
	draw_qs_icon(cr, QS_BRIGHTNESS, sx + sh / 2, sy + sh / 2, 9 * u);
}

static void time_ago(int64_t usec, char *out, size_t size)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	int64_t secs = (int64_t)ts.tv_sec - usec / 1000000;
	if (usec <= 0 || secs < 60) {
		snprintf(out, size, "now");
	} else if (secs < 3600) {
		snprintf(out, size, "%d min", (int)(secs / 60));
	} else {
		time_t t = usec / 1000000;
		struct tm tm;
		localtime_r(&t, &tm);
		format_time(out, size, &tm);
	}
}

/* One notification card: app and time, title, first line of the text. */
static void draw_notif_card(cairo_t *cr, double u, struct notif *n, double x, double y, double dx)
{
	double w = SH_CARD_W * u, h = SH_CARD_H * u, alpha = fmax(0.25, 1 - fabs(dx) / w);
	char line[256], when[16];
	n->x = x;
	n->y = y;
	n->w = w;
	n->h = h;
	cairo_save(cr);
	cairo_translate(cr, x + dx, y);
	cairo_push_group(cr);
	rrect(cr, 0, 0, w, h, 16 * u);
	cairo_set_source_rgb(cr, 0.97, 0.97, 0.99);
	cairo_fill(cr);
	if (n->urgency >= 2) { /* critical: red edge */
		cairo_save(cr);
		rrect(cr, 0, 0, w, h, 16 * u);
		cairo_clip(cr);
		cairo_rectangle(cr, 0, 0, 5 * u, h);
		cairo_set_source_rgb(cr, 0.86, 0.15, 0.15);
		cairo_fill(cr);
		cairo_restore(cr);
	}
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 11.5 * u);
	cairo_set_source_rgb(cr, 0.40, 0.42, 0.48);
	time_ago(n->time_usec, when, sizeof(when));
	cairo_text_extents_t te;
	cairo_text_extents(cr, when, &te);
	cairo_move_to(cr, w - 14 * u - te.x_advance, 20 * u);
	cairo_show_text(cr, when);
	fit_text(cr, n->app, w - 40 * u - te.x_advance, line, sizeof(line));
	cairo_move_to(cr, 14 * u, 20 * u);
	cairo_show_text(cr, line);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 15 * u);
	cairo_set_source_rgb(cr, 0.07, 0.08, 0.12);
	fit_text(cr, n->summary, w - 28 * u, line, sizeof(line));
	cairo_move_to(cr, 14 * u, 43 * u);
	cairo_show_text(cr, line);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, 13 * u);
	cairo_set_source_rgb(cr, 0.30, 0.32, 0.38);
	char first[256];
	snprintf(first, sizeof(first), "%s", n->body);
	first[strcspn(first, "\n")] = 0;
	fit_text(cr, first, w - 28 * u, line, sizeof(line));
	cairo_move_to(cr, 14 * u, 63 * u);
	cairo_show_text(cr, line);
	cairo_pop_group_to_source(cr);
	cairo_paint_with_alpha(cr, alpha);
	cairo_restore(cr);
}

static void draw_shade(cairo_t *cr, double u, double H)
{
	double w = S.w;
	time_t t = time(NULL);
	struct tm tm;
	char buf[64];
	localtime_r(&t, &tm);

	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0.05, 0.06, 0.10, 0.985);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	draw_status_bar(cr, u, &tm);
	draw_quick_settings(cr, u);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 16 * u);
	cairo_move_to(cr, 16 * u, (SH_Y0 - 14) * u);
	cairo_show_text(cr, "Notifications");

	for (int i = 0; i < nnotifs; i++)
		notifs[i].w = 0;
	S.sh_clear_w = 0;
	if (!nnotifs) {
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 18 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
		text_centered(cr, "No notifications", w / 2, (SH_Y0 + 120) * u);
		cairo_set_font_size(cr, 13 * u);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
		text_centered(cr, "Tap here to close", w / 2, (SH_Y0 + 146) * u);
		return;
	}
	int fit = (int)((H - 100 - SH_Y0) / (SH_CARD_H + SH_CARD_GAP));
	int shown = 0;
	for (int i = 0; i < nnotifs && shown < fit; i++, shown++)
		draw_notif_card(cr, u, &notifs[i], SH_CARD_X * u, (SH_Y0 + i * (SH_CARD_H + SH_CARD_GAP)) * u,
				S.sh_target == SH_CARD && S.sh_card == i ? S.sh_dx : 0);
	if (nnotifs > shown) {
		snprintf(buf, sizeof(buf), "+%d more", nnotifs - shown);
		cairo_text_extents_t te;
		cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, 14 * u);
		cairo_text_extents(cr, buf, &te);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.7);
		cairo_move_to(cr, w - 20 * u - te.x_advance, (SH_Y0 - 14) * u);
		cairo_show_text(cr, buf);
	}
	S.sh_clear_w = 130 * u;
	S.sh_clear_h = 40 * u;
	S.sh_clear_x = (w - S.sh_clear_w) / 2;
	S.sh_clear_y = (H - 84) * u;
	rrect(cr, S.sh_clear_x, S.sh_clear_y, S.sh_clear_w, S.sh_clear_h, S.sh_clear_h / 2);
	cairo_set_source_rgba(cr, 1, 1, 1, S.sh_target == SH_CLEAR ? 0.32 : 0.18);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, 14 * u);
	text_centered(cr, "Clear all", w / 2, S.sh_clear_y + 25 * u);
}

static void ov_init(void)
{
	S.ov = wl_compositor_create_surface(S.comp);
	tantraos_shell_v1_set_overlay_surface(S.shell, S.ov);
}

static void ov_redraw(void)
{
	double u = S.w / 360.0, H = S.h / u;
	/* the volume card: under a banner, or over anything else */
	int volume = VOL.shown && !S.locked;
	double vol_y = S.ov_mode == OV_BANNER ? BN_Y + BN_H + 8 : BN_Y;
	S.ov_dirty = 0;
	if (S.ov_mode == OV_NONE && !volume) {
		if (S.ov_shown) {
			wl_surface_attach(S.ov, NULL, 0, 0);
			wl_surface_commit(S.ov);
			S.ov_shown = 0;
		}
		for (int i = 0; i < 2; i++)
			buffer_free(&S.ovbuf[i]);
		return;
	}
	int bh = S.ov_mode == OV_SHADE || S.ov_mode == OV_POWER ? S.h
		 : scaled_round((volume ? vol_y + VOL_H + 8 : BN_Y + BN_H + 8) * u);
	struct buffer *b = NULL;
	for (int i = 0; i < 2; i++)
		if (!S.ovbuf[i].busy) {
			b = &S.ovbuf[i];
			break;
		}
	if (!b) {
		S.ov_dirty = 1;
		return;
	}
	if (b->w != S.w || b->h != bh) {
		buffer_free(b);
		if (buffer_init(b, S.w, bh, 1) < 0)
			return;
	}
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, b->w);
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, b->w, b->h, stride);
	cairo_t *cr = cairo_create(cs);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	struct wl_region *region = wl_compositor_create_region(S.comp);
	if (S.ov_mode == OV_POWER) {
		draw_power_menu(cr, u, S.w, S.h);
		wl_region_add(region, 0, 0, S.lw ? S.lw : S.w, S.lh ? S.lh : S.h);
	} else if (S.ov_mode == OV_SHADE) {
		draw_shade(cr, u, H);
		wl_region_add(region, 0, 0, S.lw ? S.lw : S.w, S.lh ? S.lh : S.h);
	} else if (S.ov_mode == OV_BANNER) {
		/* soft shadow, then the card */
		rrect(cr, 12 * u, (BN_Y + 2) * u, SH_CARD_W * u, BN_H * u, 16 * u);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
		cairo_fill(cr);
		draw_notif_card(cr, u, &S.banner, 12 * u, BN_Y * u, 0);
		wl_region_add(region, (int)(12 * u / S.scale), (int)(BN_Y * u / S.scale), (int)(SH_CARD_W * u / S.scale),
			      (int)(BN_H * u / S.scale));
	}
	if (volume)
		draw_volume(cr, u, vol_y * u);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
	wl_surface_set_input_region(S.ov, region);
	wl_region_destroy(region);
	wl_surface_set_buffer_scale(S.ov, S.scale);
	wl_surface_attach(S.ov, b->wl, 0, 0);
	wl_surface_damage_buffer(S.ov, 0, 0, b->w, b->h);
	wl_surface_commit(S.ov);
	b->busy = 1;
	S.ov_shown = 1;
}

/* Long press on a quick settings tile: its page in Settings, as on Android.
 * Wi-Fi has a page of its own; the other tiles' switches are on the main page. */
#define QS_LONG_PRESS 0.5	/* seconds */
#define SETTINGS_ID "org.tantraos.apps.Settings"
static const char *const qs_page[QS_NTILES] = { "wifi", "main", "main", "main", "main", "main" };

static void settings_open_page(const char *page)
{
	struct app *a = NULL;
	for (int i = 0; i < napps && !a; i++)
		if (!strcmp(apps[i].app_id, SETTINGS_ID))
			a = &apps[i];
	if (!a)
		return;
	int w = win_find_app(SETTINGS_ID);
	if (w >= 0 && S.nbus) { /* running: GApplication's action, over the session bus */
		sd_bus_call_method_async(S.nbus, NULL, SETTINGS_ID, "/org/tantraos/apps/Settings", "org.gtk.Actions",
					 "Activate", NULL, NULL, "sava{sv}", "show-page", 1, "s", page, 0);
		win_activate(w);
		return;
	}
	char args[32];
	snprintf(args, sizeof(args), "--page=%s", page);
	launch_args(a, args);
}

static int qs_long_press_ms(void)	/* until the pressed tile counts as long-pressed, or -1 */
{
	if (S.ov_mode != OV_SHADE || S.sh_target != SH_TILE)
		return -1;
	int ms = (int)((S.sh_press_at + QS_LONG_PRESS - now_mono()) * 1000) + 5;
	return ms < 0 ? 0 : ms;
}

static void shade_close(void);

static void qs_long_press_check(void)
{
	int tile = S.sh_tile;
	if (qs_long_press_ms() != 0 || tile < 0 || tile >= QS_NTILES)
		return;
	S.sh_target = SH_NONE; /* the release then does nothing */
	S.sh_tile = -1;
	S.ov_dirty = 1;
	if (S.sh_moved >= 12 * S.w / 360.0)
		return; /* a drag, not a press */
	shade_close();
	settings_open_page(qs_page[tile]);
}

static void shade_open(void)
{
	if (S.locked || PM.shown)
		return;
	S.ov_mode = OV_SHADE;
	S.sh_target = SH_NONE;
	S.ov_dirty = 1;
	list_refresh();
	qs_refresh();
}

static void shade_close(void)
{
	S.ov_mode = OV_NONE;
	S.sh_target = SH_NONE;
	S.ov_dirty = 1;
}

/* Press and release on the overlay (banner or list). */
static void ov_press(double x, double y)
{
	if (S.ov_mode == OV_POWER) {
		pm_press(x, y);
		return;
	}
	S.sh_x0 = x;
	S.sh_y0 = y;
	S.sh_dx = 0;
	S.sh_card = -1;
	if (S.ov_mode == OV_BANNER) {
		S.sh_target = SH_BANNER;
		return;
	}
	S.sh_target = SH_BACKGROUND;
	S.sh_tile = -1;
	double u = S.w / 360.0;
	for (int i = 0; i < QS_NTILES; i++) {
		double tx, ty, tw, th;
		qs_tile_rect(i, u, &tx, &ty, &tw, &th);
		if (in_rect(x, y, tx, ty, tw, th)) {
			S.sh_target = SH_TILE;
			S.sh_tile = i;
			S.sh_press_at = now_mono();
			S.sh_moved = 0;
			S.ov_dirty = 1;
			return;
		}
	}
	if (in_rect(x, y, QS_X * u, QS_SLIDER_Y * u, QS_W * u, QS_SLIDER_H * u)) {
		S.sh_target = SH_SLIDER;
		qs_set_brightness(qs_brightness_at(x, u));
		return;
	}
	if (in_rect(x, y, S.sh_clear_x, S.sh_clear_y, S.sh_clear_w, S.sh_clear_h)) {
		S.sh_target = SH_CLEAR;
	} else {
		for (int i = 0; i < nnotifs; i++)
			if (in_rect(x, y, notifs[i].x, notifs[i].y, notifs[i].w, notifs[i].h)) {
				S.sh_target = SH_CARD;
				S.sh_card = i;
				break;
			}
	}
	S.ov_dirty = 1;
}

static void ov_motion(double x, double y)
{
	if (S.ov_mode == OV_POWER)
		return;
	if (S.sh_target == SH_SLIDER) {
		qs_set_brightness(qs_brightness_at(x, S.w / 360.0));
		return;
	}
	if (S.sh_target == SH_CARD) {
		S.sh_dx = x - S.sh_x0;
		S.ov_dirty = 1;
	}
	if (S.sh_target == SH_TILE)
		S.sh_moved = fmax(S.sh_moved, hypot(x - S.sh_x0, y - S.sh_y0));
}

static void ov_release(double x, double y)
{
	if (S.ov_mode == OV_POWER) {
		pm_release(x, y);
		return;
	}
	double u = S.w / 360.0, dy = y - S.sh_y0, moved = hypot(x - S.sh_x0, dy);
	int i = S.sh_card, tile = S.sh_tile;
	enum sh_target t = S.sh_target;
	S.sh_target = SH_NONE;
	S.sh_tile = -1;
	S.sh_card = -1;
	S.sh_dx = 0;
	S.ov_dirty = 1;
	switch (t) {
	case SH_BANNER:
		if (dy < -16 * u) { /* flicked up: just hide it */
			S.ov_mode = OV_NONE;
		} else if (moved < 12 * u) { /* tap: the app's default action */
			notif_call("Invoke", S.banner.id, "default");
			S.ov_mode = OV_NONE;
		}
		break;
	case SH_CARD:
		if (i < 0 || i >= nnotifs)
			break;
		if (fabs(x - S.sh_x0) > 0.35 * notifs[i].w) {
			notif_call("Dismiss", notifs[i].id, NULL); /* swiped away */
		} else if (moved < 12 * u) {
			notif_call("Invoke", notifs[i].id, "default");
			shade_close();
		}
		break;
	case SH_CLEAR:
		if (in_rect(x, y, S.sh_clear_x, S.sh_clear_y, S.sh_clear_w, S.sh_clear_h)) {
			notif_call("DismissAll", 0, NULL);
			shade_close();
		}
		break;
	case SH_BACKGROUND:
		if (moved < 12 * u || dy < -0.15 * S.h)
			shade_close();
		break;
	case SH_TILE:
		if (moved < 12 * u && tile >= 0)
			qs_toggle(tile);
		break;
	case SH_SLIDER:
		break; /* already sent while dragging */
	case SH_NONE:
		break;
	}
}

/* The status bar: tap or pull down opens the list. */
static void bar_press(double y)
{
	S.bar_pressing = 1;
	S.bar_y0 = y;
}

static void bar_release(double y)
{
	double u = S.w / 360.0;
	if (!S.bar_pressing)
		return;
	S.bar_pressing = 0;
	if (y - S.bar_y0 > 16 * u || fabs(y - S.bar_y0) < 8 * u)
		shade_open();
}

/* ---------- input ---------- */

static int hit(double x, double y)
{
	for (int i = 0; i < napps; i++) {
		struct app *a = &apps[i];
		if (a->s > 0 && x >= a->x && x <= a->x + a->s && y >= a->y && y <= a->y + a->s)
			return i;
	}
	return -1;
}

static int in_rect(double x, double y, double rx, double ry, double rw, double rh)
{
	return rw > 0 && x >= rx && x <= rx + rw && y >= ry && y <= ry + rh;
}

static void sw_press(double x, double y)
{
	double u = S.w / 360.0;
	S.sw_x0 = x;
	S.sw_y0 = y;
	S.sw_dx = 0;
	S.sw_win = -1;
	S.sw_target = SW_BACKGROUND;
	if (in_rect(x, y, S.clear_x, S.clear_y, S.clear_w, S.clear_h)) {
		S.sw_target = SW_CLEAR;
	} else {
		for (int i = 0; i < nwins; i++) {
			struct win *w = &wins[i];
			if (w->closing || !in_rect(x, y, w->x, w->y, w->w, w->h))
				continue;
			S.sw_win = i;
			double cx = w->x + w->w - 22 * u, cy = w->y + 22 * u;
			/* close button, with a finger-sized hit area */
			S.sw_target = hypot(x - cx, y - cy) <= 24 * u ? SW_CLOSE : SW_CARD;
			break;
		}
	}
	S.dirty = 1;
}

static void sw_motion(double x, double y)
{
	(void)y;
	if (S.sw_target == SW_CARD) {
		S.sw_dx = x - S.sw_x0;
		S.dirty = 1;
	}
}

static void sw_release(double x, double y)
{
	double u = S.w / 360.0, moved = hypot(x - S.sw_x0, y - S.sw_y0);
	int i = S.sw_win;

	switch (S.sw_target) {
	case SW_CARD:
		if (i < 0)
			break;
		if (fabs(S.sw_dx) > 0.35 * wins[i].w) {
			win_close(i); /* swiped away */
		} else if (moved < 12 * u) {
			S.mode = MODE_HOME;
			win_activate(i);
		}
		break;
	case SW_CLOSE:
		if (i >= 0 && moved < 24 * u)
			win_close(i);
		break;
	case SW_CLEAR:
		if (in_rect(x, y, S.clear_x, S.clear_y, S.clear_w, S.clear_h)) {
			for (int k = 0; k < nwins; k++)
				if (!wins[k].closing)
					win_close(k);
		}
		break;
	case SW_BACKGROUND:
		if (moved < 12 * u)
			S.mode = MODE_HOME;
		break;
	case SW_NONE:
		break;
	}
	if (S.mode == MODE_SWITCHER && S.sw_target != SW_BACKGROUND && !wins_open())
		S.mode = MODE_HOME; /* nothing left to switch to */
	S.sw_target = SW_NONE;
	S.sw_win = -1;
	S.sw_dx = 0;
	S.dirty = 1;
}

static void press(double x, double y)
{
	S.px = x;
	S.py = y;
	if (S.prompt)
		return; /* answered on release */
	if (S.mode == MODE_SWITCHER) {
		sw_press(x, y);
		return;
	}
	S.pressed = hit(x, y);
	S.dirty = 1;
}

static void motion(double x, double y)
{
	S.px = x;
	S.py = y;
	if (S.mode == MODE_SWITCHER)
		sw_motion(x, y);
}

static void release(void)
{
	if (S.prompt) {
		if (in_rect(S.px, S.py, S.pr_yes_x, S.pr_btn_y, S.pr_btn_w, S.pr_btn_h))
			prompt_answer(1);
		else if (in_rect(S.px, S.py, S.pr_no_x, S.pr_btn_y, S.pr_btn_w, S.pr_btn_h))
			prompt_answer(0);
		return;
	}
	if (S.mode == MODE_SWITCHER) {
		sw_release(S.px, S.py);
		return;
	}
	int i = hit(S.px, S.py);
	if (i >= 0 && i == S.pressed)
		launch(&apps[i]);
	S.pressed = -1;
	S.dirty = 1;
}

static void cancel_press(void)
{
	S.pressed = -1;
	S.sw_target = SW_NONE;
	S.sw_win = -1;
	S.sw_dx = 0;
	S.dirty = 1;
}

/* ---------- on-screen keyboard ---------- */

/* Drawn on a surface the shell places at the bottom of the screen
 * (tantraos_shell_v1.set_keyboard_surface); apps are resized to end above it.
 * It shows when the app in front has a text field active (the shell's
 * keyboard_wanted event, from GTK's text-input-v3), and always for terminal
 * apps (Categories=TerminalEmulator), which take plain key presses; never for
 * apps with their own keys (X-TantraOS-Keyboard=no, a calculator). Text goes
 * to the app through the shell (keyboard_text); Backspace, Enter, arrows and
 * the terminal keys are typed as key presses (keyboard_key).
 *
 * Settings > Keyboard turns on Indian scripts (settingsd's Keyboards). Then
 * the keyboard has a globe key that goes from English to each of them. Their
 * keys are in keyboards.h, made by tools/make-keyboards.py. */

enum kb_act { KA_TEXT, KA_KEY, KA_SHIFT, KA_LAYOUT, KA_HIDE, KA_SHOW, KA_CTRL, KA_ALT, KA_LANG };
enum kb_layout { KL_LETTERS, KL_SYMBOLS, KL_SYMBOLS2, KL_NUMBERS, KL_COUNT };

#include "keyboards.h"
#define KB_NSCRIPTS ((int)(sizeof(kb_scripts) / sizeof(kb_scripts[0])))

struct kb_key {
	const char *label;
	const char *text;    /* KA_TEXT */
	int act;
	int arg;             /* KA_KEY: evdev key code; KA_LAYOUT: layout */
	double w;            /* width in key units; a row is 10 units */
};

#define K(t) { t, t, KA_TEXT, 0, 1 }
#define KKEY(l, code, w) { l, NULL, KA_KEY, code, w }
#define KLAY(l, lay, w) { l, NULL, KA_LAYOUT, lay, w }
#define KBKSP KKEY("", KEY_BACKSPACE, 1.5)
#define KHIDE { "", NULL, KA_HIDE, 0, 1 }
#define KENTER KKEY("", KEY_ENTER, 1.5)
#define KSPACE { "", " ", KA_TEXT, 0, 4 }
#define KB_COLS 12

static const struct kb_key kb_layouts[KL_COUNT][4][KB_COLS] = {
	[KL_LETTERS] = {
		{ K("q"), K("w"), K("e"), K("r"), K("t"), K("y"), K("u"), K("i"), K("o"), K("p") },
		{ K("a"), K("s"), K("d"), K("f"), K("g"), K("h"), K("j"), K("k"), K("l") },
		{ { "", NULL, KA_SHIFT, 0, 1.5 }, K("z"), K("x"), K("c"), K("v"), K("b"), K("n"), K("m"), KBKSP },
		{ KLAY("?123", KL_SYMBOLS, 1.5), K(","), KSPACE, K("."), KHIDE, KENTER },
	},
	[KL_SYMBOLS] = {
		{ K("1"), K("2"), K("3"), K("4"), K("5"), K("6"), K("7"), K("8"), K("9"), K("0") },
		{ K("@"), K("#"), K("$"), K("_"), K("&"), K("-"), K("+"), K("("), K(")"), K("/") },
		{ KLAY("=\\<", KL_SYMBOLS2, 1.5), K("*"), K("\""), K("'"), K(":"), K(";"), K("!"), K("?"), KBKSP },
		{ KLAY("ABC", KL_LETTERS, 1.5), K(","), KSPACE, K("."), KHIDE, KENTER },
	},
	[KL_SYMBOLS2] = {
		{ K("~"), K("`"), K("|"), K("\\"), K("^"), K("%"), K("="), K("{"), K("}"), K("₹") },
		{ K("["), K("]"), K("<"), K(">"), K("€"), K("£"), K("¥"), K("°"), K("•"), K("×") },
		{ KLAY("?123", KL_SYMBOLS, 1.5), K("÷"), K("§"), K("©"), K("®"), K("™"), K("¿"), K("¡"), KBKSP },
		{ KLAY("ABC", KL_LETTERS, 1.5), K(","), KSPACE, K("."), KHIDE, KENTER },
	},
	[KL_NUMBERS] = { /* digits, numbers, phone numbers and PINs */
		{ { "1", "1", KA_TEXT, 0, 2.5 }, { "2", "2", KA_TEXT, 0, 2.5 }, { "3", "3", KA_TEXT, 0, 2.5 },
		  KKEY("", KEY_BACKSPACE, 2.5) },
		{ { "4", "4", KA_TEXT, 0, 2.5 }, { "5", "5", KA_TEXT, 0, 2.5 }, { "6", "6", KA_TEXT, 0, 2.5 },
		  KKEY("", KEY_ENTER, 2.5) },
		{ { "7", "7", KA_TEXT, 0, 2.5 }, { "8", "8", KA_TEXT, 0, 2.5 }, { "9", "9", KA_TEXT, 0, 2.5 },
		  { "", NULL, KA_HIDE, 0, 2.5 } },
		{ { "+", "+", KA_TEXT, 0, 2.5 }, { "0", "0", KA_TEXT, 0, 2.5 }, { ".", ".", KA_TEXT, 0, 2.5 },
		  { "-", "-", KA_TEXT, 0, 2.5 } },
	},
};

/* Terminal keys, above the layout for terminal apps. The last key hides the
 * layout (leaving this row) or shows it again. */
static const struct kb_key kb_term_row[KB_COLS] = {
	KKEY("Esc", KEY_ESC, 1.2), KKEY("Tab", KEY_TAB, 1.2), { "Ctrl", NULL, KA_CTRL, 0, 1.2 },
	{ "Alt", NULL, KA_ALT, 0, 1.2 }, K("-"), K("/"), K("|"), KKEY("←", KEY_LEFT, 1),
	KKEY("↓", KEY_DOWN, 1), KKEY("↑", KEY_UP, 1), KKEY("→", KEY_RIGHT, 1),
};
static const struct kb_key kb_key_hide = { "", NULL, KA_HIDE, 0, 1 };
static const struct kb_key kb_key_show = { "", NULL, KA_SHOW, 0, 1 };

/* The keys of the script in use, made from its table: [shifted][row]. */
static struct kb_key kb_script_keys[2][5][KB_COLS + 1];
static char kb_script_text[4096];
static struct kb_key kb_lang_row[KB_COLS + 1]; /* the bottom row with a globe key */

/* sizes in dp (1/360 of the screen width) */
#define KB_PAD 6.0
#define KB_ROW_H 46.0
#define KB_GAP 8.0
#define KB_TERM_H 38.0
#define KB_REPEAT_DELAY 0.5
#define KB_REPEAT_EVERY 0.07
#define KB_MAX_HITS 64

enum kb_mode { KM_HIDDEN, KM_TERM_ROW, KM_FULL };

static struct {
	struct wl_surface *s;
	struct buffer buf[2];
	int dirty;
	enum kb_mode shown;      /* what the surface shows now */
	int ti;                  /* the app in front has a text field active */
	uint32_t purpose;        /* its content purpose */
	int user_hidden;         /* hidden with the hide key until the next field or app */
	enum kb_layout layout;
	int shift;               /* 0 off, 1 next letter, 2 caps lock */
	double shift_at;         /* when shift was last tapped, for caps lock */
	int on[KB_NSCRIPTS];     /* the scripts turned on in Settings */
	int script;              /* the one in use, -1 for English */
	uint32_t mods;           /* latched Ctrl/Alt for the next key */
	struct { double x, y, w, h; const struct kb_key *k; } hit[KB_MAX_HITS];
	int nhit;
	const struct kb_key *down;   /* key under the finger */
	double repeat_at;            /* monotonic time of the next repeat, 0 if none */
	int home;                    /* the home screen has focus (switcher, or an app's not in front) */
} KB = { .script = -1 };

static int app_wants_keys(void);

/* Only fields that take text-input can get these letters: an app that wants
 * plain key presses (the terminal) has the English keyboard. */
static int kb_any_script(void)
{
	if (app_wants_keys() && !KB.ti)
		return 0;
	for (int i = 0; i < KB_NSCRIPTS; i++)
		if (KB.on[i])
			return 1;
	return 0;
}

/* Letters of an Indian script are shown (not its numbers and symbols). */
static int kb_in_script(void)
{
	return KB.script >= 0 && KB.layout == KL_LETTERS && kb_any_script();
}

static void kb_use_script(int script)
{
	char *t = kb_script_text, *end = kb_script_text + sizeof(kb_script_text);
	KB.script = script;
	KB.layout = KL_LETTERS;
	KB.shift = 0;
	KB.down = NULL;
	KB.repeat_at = 0;
	KB.dirty = 1;
	fprintf(stderr, "tantraos-home: keyboard language %s\n", script < 0 ? "en" : kb_scripts[script].id);
	if (script < 0)
		return;
	const struct kb_script *ks = &kb_scripts[script];
	memset(kb_script_keys, 0, sizeof(kb_script_keys));
	for (int lv = 0; lv < 2; lv++) {
		for (int r = 0; r < ks->rows; r++) {
			struct kb_key *k = kb_script_keys[lv][r], *stop = k + KB_COLS;
			int last = r == ks->rows - 1;
			if (last)
				*k++ = (struct kb_key){ "", NULL, KA_SHIFT, 0, 1.5 };
			size_t len = strlen(ks->keys[lv][r]) + 1;
			if (len > (size_t)(end - t))
				return;
			char *save = NULL, *row = memcpy(t, ks->keys[lv][r], len);
			t += len;
			for (char *w = strtok_r(row, " ", &save); w && k < stop - last; w = strtok_r(NULL, " ", &save)) {
				char *text = strchr(w, '|');
				if (text)
					*text++ = 0;
				*k++ = (struct kb_key){ w, text ? text : w, KA_TEXT, 0, 1 };
			}
			if (last)
				*k++ = (struct kb_key)KBKSP;
		}
		struct kb_key bottom[] = { KLAY("?123", KL_SYMBOLS, 1.5), K(","), { "", NULL, KA_LANG, 0, 1 },
					   { ks->name, " ", KA_TEXT, 0, 3 }, K("."), KHIDE, KENTER };
		memcpy(kb_script_keys[lv][ks->rows], bottom, sizeof(bottom));
	}
}

/* The next script that is on, after the last one English. */
static void kb_next_script(void)
{
	int i = KB.script + 1;
	while (i < KB_NSCRIPTS && !KB.on[i])
		i++;
	kb_use_script(i < KB_NSCRIPTS ? i : -1);
}

/* ids: "hi,te", from settingsd */
static void kb_set_scripts(const char *ids)
{
	for (int i = 0; i < KB_NSCRIPTS; i++) {
		size_t n = strlen(kb_scripts[i].id);
		KB.on[i] = 0;
		for (const char *p = ids; p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL)
			if (!strncmp(p, kb_scripts[i].id, n) && (!p[n] || p[n] == ','))
				KB.on[i] = 1;
	}
	if (KB.script >= 0 && !KB.on[KB.script])
		kb_use_script(-1);
	KB.dirty = 1;
}

/* The app in front takes plain key presses and keeps the keyboard up. */
static int app_wants_keys(void)
{
	return S.app_front && nwins > 0 && !wins[0].closing && app_for_win(&wins[0]).kbd;
}

/* The app in front has its own keys (X-TantraOS-Keyboard=no): text fields do not pop the keyboard up. */
static int app_has_own_keys(void)
{
	return S.app_front && nwins > 0 && !wins[0].closing && app_for_win(&wins[0]).nokbd;
}

static enum kb_mode kb_mode(void)
{
	if (!S.shell || S.locked || !S.app_front || S.prompt || KB.home || S.mode == MODE_SWITCHER || PM.shown)
		return KM_HIDDEN;
	if (KB.ti)
		return KB.user_hidden || app_has_own_keys() ? KM_HIDDEN : KM_FULL;
	if (app_wants_keys())
		return KB.user_hidden ? KM_TERM_ROW : KM_FULL;
	return KM_HIDDEN;
}

/* Purposes that get the number pad. */
static int kb_numeric(uint32_t purpose)
{
	return purpose == 2 || purpose == 3 || purpose == 4 || purpose == 9;
}

static void kb_reset(void)
{
	KB.layout = kb_numeric(KB.purpose) && KB.ti ? KL_NUMBERS : KL_LETTERS;
	KB.shift = 0;
	KB.mods = 0;
	KB.down = NULL;
	KB.repeat_at = 0;
	KB.dirty = 1;
}

static void sh_keyboard_wanted(void *d, struct tantraos_shell_v1 *sh, uint32_t visible, uint32_t purpose)
{
	(void)d; (void)sh;
	fprintf(stderr, "tantraos-home: keyboard wanted %u purpose %u\n", visible, purpose);
	int numeric_changed = kb_numeric(purpose) != kb_numeric(KB.purpose);
	KB.ti = visible != 0;
	KB.purpose = purpose;
	if (visible) {
		KB.user_hidden = 0; /* the user tapped a text field */
		if (numeric_changed || KB.layout == KL_NUMBERS || kb_numeric(purpose))
			kb_reset();
	}
	KB.dirty = 1;
}

/* A new app (or home) is in front: the keyboard starts over. */
static void kb_focus_changed(void)
{
	KB.user_hidden = 0;
	kb_reset();
}

static void kb_home_focused(int home)
{
	if (KB.home != home)
		KB.dirty = 1;
	KB.home = home;
}

static void kb_init(void)
{
	KB.s = wl_compositor_create_surface(S.comp);
	tantraos_shell_v1_set_keyboard_surface(S.shell, KB.s);
	KB.dirty = 1;
}

static void kb_icon(cairo_t *cr, const struct kb_key *k, double cx, double cy, double u)
{
	cairo_new_path(cr);
	cairo_set_line_width(cr, 2.2 * u);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	if (k->act == KA_SHIFT) { /* outlined up arrow, filled when on, underlined for caps lock */
		cairo_move_to(cr, cx, cy - 10 * u);
		cairo_line_to(cr, cx + 9 * u, cy);
		cairo_line_to(cr, cx + 4 * u, cy);
		cairo_line_to(cr, cx + 4 * u, cy + 8 * u);
		cairo_line_to(cr, cx - 4 * u, cy + 8 * u);
		cairo_line_to(cr, cx - 4 * u, cy);
		cairo_line_to(cr, cx - 9 * u, cy);
		cairo_close_path(cr);
		if (KB.shift)
			cairo_fill_preserve(cr);
		cairo_stroke(cr);
		if (KB.shift == 2) {
			cairo_move_to(cr, cx - 6 * u, cy + 13 * u);
			cairo_line_to(cr, cx + 6 * u, cy + 13 * u);
			cairo_stroke(cr);
		}
	} else if (k->act == KA_KEY && k->arg == KEY_BACKSPACE) {
		draw_backspace(cr, cx, cy, u * 0.9);
	} else if (k->act == KA_KEY && k->arg == KEY_ENTER) { /* return arrow */
		cairo_move_to(cr, cx + 9 * u, cy - 8 * u);
		cairo_line_to(cr, cx + 9 * u, cy + 3 * u);
		cairo_line_to(cr, cx - 9 * u, cy + 3 * u);
		cairo_move_to(cr, cx - 4 * u, cy - 2 * u);
		cairo_line_to(cr, cx - 9 * u, cy + 3 * u);
		cairo_line_to(cr, cx - 4 * u, cy + 8 * u);
		cairo_stroke(cr);
	} else if (k->act == KA_LANG) { /* globe */
		cairo_set_line_width(cr, 1.6 * u);
		cairo_arc(cr, cx, cy, 9 * u, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_translate(cr, cx, cy);
		cairo_scale(cr, 0.45, 1);
		cairo_arc(cr, 0, 0, 9 * u, 0, 2 * M_PI);
		cairo_restore(cr);
		cairo_move_to(cr, cx - 9 * u, cy);
		cairo_line_to(cr, cx + 9 * u, cy);
		cairo_stroke(cr);
	} else if (k->act == KA_HIDE || k->act == KA_SHOW) { /* chevron down or up */
		double s = k->act == KA_HIDE ? 1 : -1;
		cairo_move_to(cr, cx - 8 * u, cy - 4 * u * s);
		cairo_line_to(cr, cx, cy + 4 * u * s);
		cairo_line_to(cr, cx + 8 * u, cy - 4 * u * s);
		cairo_stroke(cr);
	}
}

static int kb_is_special(const struct kb_key *k)
{
	return k->act != KA_TEXT || !strcmp(k->text, " ");
}

/* Lay out (and draw, if cr) one row of keys at y, h high. */
static void kb_row(cairo_t *cr, const struct kb_key *row, int n, const struct kb_key *extra,
		   double y, double h, double u)
{
	double total = 0, W = S.w;
	int count = 0;
	for (int i = 0; i < n && row[i].label; i++, count++)
		total += row[i].w;
	if (extra)
		total += extra->w;
	double unit = (W - 2 * KB_PAD * u) / (total > 10 ? total : 10);
	double x = (W - total * unit) / 2;
	for (int i = 0; i < count + (extra ? 1 : 0); i++) {
		const struct kb_key *k = i < count ? &row[i] : extra;
		double kx = x + 3 * u, kw = k->w * unit - 6 * u;
		x += k->w * unit;
		if (KB.nhit < KB_MAX_HITS) { /* the hit box includes the gaps */
			KB.hit[KB.nhit].x = kx - 3 * u;
			KB.hit[KB.nhit].y = y - KB_GAP / 2 * u;
			KB.hit[KB.nhit].w = kw + 6 * u;
			KB.hit[KB.nhit].h = h + KB_GAP * u;
			KB.hit[KB.nhit].k = k;
			KB.nhit++;
		}
		if (!cr)
			continue;
		int on = (k->act == KA_CTRL && (KB.mods & TANTRAOS_SHELL_V1_MODIFIER_CTRL)) ||
			 (k->act == KA_ALT && (KB.mods & TANTRAOS_SHELL_V1_MODIFIER_ALT));
		rrect(cr, kx, y, kw, h, 6 * u);
		if (KB.down == k)
			cairo_set_source_rgb(cr, 0.42, 0.47, 0.60);
		else if (on)
			cairo_set_source_rgb(cr, 0.23, 0.45, 0.85);
		else if (kb_is_special(k))
			cairo_set_source_rgb(cr, 0.20, 0.22, 0.28);
		else
			cairo_set_source_rgb(cr, 0.29, 0.32, 0.39);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		if (!k->label[0]) {
			kb_icon(cr, k, kx + kw / 2, y + h / 2, u);
			continue;
		}
		char label[48];
		snprintf(label, sizeof(label), "%s", k->label);
		if (k->act == KA_TEXT && KB.shift && KB.layout == KL_LETTERS && islower((unsigned char)label[0]))
			label[0] = (char)toupper((unsigned char)label[0]);
		/* words (Ctrl, ?123) are smaller than letters and arrows */
		int small = (k->act != KA_TEXT && (unsigned char)k->label[0] < 0x80) ||
			    (k->text && !strcmp(k->text, " ")); /* the space bar's language */
		int script = kb_in_script() && (unsigned char)k->label[0] >= 0x80;
		cairo_select_font_face(cr, script ? kb_scripts[KB.script].font : FONT, CAIRO_FONT_SLANT_NORMAL,
				       CAIRO_FONT_WEIGHT_NORMAL);
		cairo_set_font_size(cr, (small ? 14 : script ? 19 : 21) * u);
		if (script) { /* some are wider than a key; signs may have no width of their own */
			cairo_text_extents_t te;
			cairo_text_extents(cr, label, &te);
			if (te.width > kw - 5 * u) {
				cairo_set_font_size(cr, 19 * u * (kw - 5 * u) / te.width);
				cairo_text_extents(cr, label, &te);
			}
			cairo_move_to(cr, kx + kw / 2 - te.x_bearing - te.width / 2, y + h / 2 + 7 * u);
			cairo_show_text(cr, label);
			continue;
		}
		text_centered(cr, label, kx + kw / 2, y + h / 2 + (small ? 5 : 7) * u);
	}
}

/* Height in buffer pixels of what mode shows, also laying out its keys. */
static int kb_layout_keys(cairo_t *cr, enum kb_mode mode, double u)
{
	double y = KB_PAD * u;
	KB.nhit = 0;
	if (app_wants_keys() && !KB.ti) {
		kb_row(cr, kb_term_row, KB_COLS, mode == KM_FULL ? &kb_key_hide : &kb_key_show, y,
		       KB_TERM_H * u, u);
		y += (KB_TERM_H + KB_GAP) * u;
	}
	if (mode == KM_FULL && kb_in_script()) { /* a row more than English, lower ones */
		int rows = kb_scripts[KB.script].rows + 1;
		double h = rows > 4 ? KB_ROW_H - 5 : KB_ROW_H;
		for (int r = 0; r < rows; r++) {
			kb_row(cr, kb_script_keys[KB.shift != 0][r], KB_COLS, NULL, y, h * u, u);
			y += (h + KB_GAP) * u;
		}
	} else if (mode == KM_FULL) {
		for (int r = 0; r < 4; r++) {
			const struct kb_key *row = kb_layouts[KB.layout][r];
			struct kb_key *lang = kb_lang_row;
			if (r == 3 && KB.layout != KL_NUMBERS && kb_any_script()) {
				/* the globe key, taken from the space bar */
				for (int i = 0; i < KB_COLS && row[i].label; i++) {
					*lang = row[i];
					if (row[i].text && !strcmp(row[i].text, " ")) {
						*lang++ = (struct kb_key){ "", NULL, KA_LANG, 0, 1 };
						*lang = row[i];
						lang->w = 3;
					}
					lang++;
				}
				*lang = (struct kb_key){ 0 };
				row = kb_lang_row;
			}
			kb_row(cr, row, KB_COLS, NULL, y, KB_ROW_H * u, u);
			y += (KB_ROW_H + KB_GAP) * u;
		}
	}
	/* room for the swipe-up home gesture (bottom 3% of the screen); with
	 * the navigation bar the keyboard sits on the bar instead */
	double bottom = nav_shown() ? 4 * u : (S.lh ? S.lh : 800) * 0.03 * S.scale + 4 * u;
	return scaled_round(y - KB_GAP * u + bottom);
}

static void kb_redraw(void)
{
	double u = S.w / 360.0;
	enum kb_mode mode = kb_mode();
	KB.dirty = 0;
	if (mode == KM_HIDDEN) {
		if (KB.shown != KM_HIDDEN) {
			wl_surface_attach(KB.s, NULL, 0, 0);
			wl_surface_commit(KB.s);
			KB.shown = KM_HIDDEN;
			S.nav_dirty = 1;
			fprintf(stderr, "tantraos-home: keyboard hidden\n");
		}
		for (int i = 0; i < 2; i++)
			buffer_free(&KB.buf[i]);
		KB.nhit = 0;
		KB.down = NULL;
		KB.repeat_at = 0;
		return;
	}
	int bh = kb_layout_keys(NULL, mode, u);
	struct buffer *b = NULL;
	for (int i = 0; i < 2; i++)
		if (!KB.buf[i].busy) {
			b = &KB.buf[i];
			break;
		}
	if (!b) {
		KB.dirty = 1;
		return;
	}
	if (b->w != S.w || b->h != bh) {
		buffer_free(b);
		if (buffer_init(b, S.w, bh, 0) < 0)
			return;
	}
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_RGB24, b->w);
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_RGB24, b->w, b->h, stride);
	cairo_t *cr = cairo_create(cs);
	cairo_set_source_rgb(cr, 0.11, 0.12, 0.16);
	cairo_paint(cr);
	kb_layout_keys(cr, mode, u);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
	wl_surface_set_buffer_scale(KB.s, S.scale);
	wl_surface_attach(KB.s, b->wl, 0, 0);
	wl_surface_damage_buffer(KB.s, 0, 0, b->w, b->h);
	wl_surface_commit(KB.s);
	b->busy = 1;
	if (KB.shown != mode) { /* read by make test */
		fprintf(stderr, "tantraos-home: keyboard shown %s %dx%d layout %d\n",
			mode == KM_FULL ? "full" : "keys", b->w / S.scale, b->h / S.scale, KB.layout);
		S.nav_dirty = 1;
	}
	KB.shown = mode;
}

static const struct kb_key *kb_hit(double x, double y)
{
	for (int i = 0; i < KB.nhit; i++)
		if (in_rect(x, y, KB.hit[i].x, KB.hit[i].y, KB.hit[i].w, KB.hit[i].h))
			return KB.hit[i].k;
	return NULL;
}

static void kb_send_key(uint32_t key)
{
	tantraos_shell_v1_keyboard_key(S.shell, key, KB.mods);
	if (KB.mods) {
		KB.mods = 0;
		KB.dirty = 1;
	}
}

static void kb_type(const struct kb_key *k)
{
	switch (k->act) {
	case KA_TEXT: {
		char text[32];
		snprintf(text, sizeof(text), "%s", k->text);
		if (KB.shift && KB.layout == KL_LETTERS && islower((unsigned char)text[0]))
			text[0] = (char)toupper((unsigned char)text[0]);
		tantraos_shell_v1_keyboard_text(S.shell, text, KB.mods);
		if (KB.shift == 1 && KB.layout == KL_LETTERS)
			KB.shift = 0;
		KB.mods = 0;
		break;
	}
	case KA_KEY:
		kb_send_key(k->arg);
		break;
	case KA_SHIFT: {
		double now = now_mono();
		/* tap: next letter; double tap: caps lock; tap again: off */
		KB.shift = KB.shift == 0 ? 1 : KB.shift == 1 && now - KB.shift_at < 0.4 ? 2 : 0;
		KB.shift_at = now;
		break;
	}
	case KA_LAYOUT:
		KB.layout = k->arg;
		KB.shift = 0;
		break;
	case KA_LANG:
		kb_next_script();
		break;
	case KA_HIDE:
		KB.user_hidden = 1;
		kb_reset();
		break;
	case KA_SHOW:
		KB.user_hidden = 0;
		break;
	case KA_CTRL:
		KB.mods ^= TANTRAOS_SHELL_V1_MODIFIER_CTRL;
		break;
	case KA_ALT:
		KB.mods ^= TANTRAOS_SHELL_V1_MODIFIER_ALT;
		break;
	}
	KB.dirty = 1;
}

/* Keys that type on press and repeat while held: Backspace and arrows. */
static int kb_repeats(const struct kb_key *k)
{
	return k->act == KA_KEY && k->arg != KEY_ENTER && k->arg != KEY_ESC && k->arg != KEY_TAB;
}

static void kb_press(double x, double y)
{
	KB.down = kb_hit(x, y);
	KB.repeat_at = 0;
	if (KB.down && kb_repeats(KB.down)) {
		kb_type(KB.down);
		KB.repeat_at = now_mono() + KB_REPEAT_DELAY;
	}
	KB.dirty = 1;
}

static void kb_motion(double x, double y)
{
	const struct kb_key *k = kb_hit(x, y);
	if (k != KB.down) { /* slid off: nothing is typed on release */
		KB.down = NULL;
		KB.repeat_at = 0;
		KB.dirty = 1;
	}
}

static void kb_release(double x, double y)
{
	const struct kb_key *k = KB.down;
	KB.down = NULL;
	KB.repeat_at = 0;
	if (k && k == kb_hit(x, y) && !kb_repeats(k))
		kb_type(k);
	KB.dirty = 1;
}

static void kb_cancel(void)
{
	KB.down = NULL;
	KB.repeat_at = 0;
	KB.dirty = 1;
}

/* Called from the main loop: key repeat, and showing or hiding as needed. */
static void kb_tick(void)
{
	if (KB.repeat_at > 0 && KB.down && now_mono() >= KB.repeat_at) {
		kb_type(KB.down);
		KB.repeat_at = now_mono() + KB_REPEAT_EVERY;
	}
	if (kb_mode() != KB.shown)
		KB.dirty = 1;
}

static int kb_timeout_ms(void)
{
	if (KB.repeat_at <= 0)
		return -1;
	int ms = (int)((KB.repeat_at - now_mono()) * 1000) + 1;
	return ms < 0 ? 0 : ms;
}

/* ---------- navigation bar (Back, Home, Recent apps) ---------- */

/* The bar is a surface of its own at the bottom (set_nav_bar); apps end
 * above it and the keyboard sits on it. In gesture navigation it is hidden
 * and the shell's edge swipes do the same jobs. */
#define NAV_HEIGHT_DP 48
enum nav_key { NAV_NONE = -1, NAV_BACK, NAV_HOME, NAV_RECENTS };
static const double nav_x[3] = { 70, 180, 290 }; /* button centres, dp */

/* Buttons unless settingsd says gesture navigation. Without an answer from
 * settingsd the bar stays hidden, which leaves the gestures on. */
static int nav_shown(void)
{
	return S.nav && (QS.valid || !S.sbus) && !QS.gestures;
}

/* Space the home screen keeps clear for the bar, in dp: the bar is 48 dp,
 * and the 20 dp under the dock that held the gesture pill are reused. */
static double nav_home_dp(void)
{
	return nav_shown() ? NAV_HEIGHT_DP - 20 : 0;
}

static void nav_init(void)
{
	S.nav = wl_compositor_create_surface(S.comp);
	tantraos_shell_v1_set_nav_bar(S.shell, S.nav);
	S.nav_key = NAV_NONE;
	S.nav_dirty = 1;
}

static void nav_icon(cairo_t *cr, int key, double cx, double cy, double u)
{
	cairo_set_line_width(cr, 2 * u);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	if (key == NAV_BACK && KB.shown == KM_FULL) { /* Back hides the keyboard first */
		cairo_move_to(cr, cx - 7 * u, cy - 3.5 * u);
		cairo_line_to(cr, cx, cy + 3.5 * u);
		cairo_line_to(cr, cx + 7 * u, cy - 3.5 * u);
	} else if (key == NAV_BACK) {
		cairo_move_to(cr, cx + 6 * u, cy - 8 * u);
		cairo_line_to(cr, cx - 7 * u, cy);
		cairo_line_to(cr, cx + 6 * u, cy + 8 * u);
		cairo_close_path(cr);
	} else if (key == NAV_HOME) {
		cairo_new_sub_path(cr);
		cairo_arc(cr, cx, cy, 8 * u, 0, 2 * M_PI);
	} else {
		rrect(cr, cx - 7.5 * u, cy - 7.5 * u, 15 * u, 15 * u, 3 * u);
	}
	cairo_stroke(cr);
}

static void nav_redraw(void)
{
	S.nav_dirty = 0;
	if (!nav_shown()) {
		if (S.nav_visible) {
			wl_surface_attach(S.nav, NULL, 0, 0);
			wl_surface_commit(S.nav);
			S.nav_visible = 0;
			fprintf(stderr, "tantraos-home: navigation bar hidden\n"); /* read by make test */
		}
		for (int i = 0; i < 2; i++)
			if (!S.navbuf[i].busy)
				buffer_free(&S.navbuf[i]);
		return;
	}
	double u = S.w / 360.0;
	int h = scaled_round(NAV_HEIGHT_DP * u);
	struct buffer *b = NULL;
	for (int i = 0; i < 2; i++)
		if (!S.navbuf[i].busy) {
			b = &S.navbuf[i];
			break;
		}
	if (!b) {
		S.nav_dirty = 1; /* retried after a release */
		return;
	}
	if (b->w != S.w || b->h != h) {
		buffer_free(b);
		if (buffer_init(b, S.w, h, 1) < 0)
			return;
	}
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, b->w);
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, b->w, b->h, stride);
	cairo_t *cr = cairo_create(cs);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	if (S.home_front) {
		/* over the wallpaper: a faint shade, as under the status bar */
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
		cairo_pattern_add_color_stop_rgba(p, 0, 0, 0, 0, 0);
		cairo_pattern_add_color_stop_rgba(p, 1, 0, 0, 0, 0.25);
		cairo_set_source(cr, p);
		cairo_paint(cr);
		cairo_pattern_destroy(p);
	} else {
		cairo_set_source_rgb(cr, 0.02, 0.02, 0.03);
		cairo_paint(cr);
	}
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	for (int k = 0; k < 3; k++) {
		double cx = nav_x[k] * u, cy = h / 2.0;
		if (S.nav_key == k) {
			cairo_arc(cr, cx, cy, 20 * u, 0, 2 * M_PI);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.18);
			cairo_fill(cr);
		}
		cairo_set_source_rgba(cr, 1, 1, 1, 0.92);
		nav_icon(cr, k, cx, cy, u);
	}
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);

	wl_surface_set_buffer_scale(S.nav, S.scale);
	wl_surface_attach(S.nav, b->wl, 0, 0);
	wl_surface_damage_buffer(S.nav, 0, 0, b->w, b->h);
	wl_surface_commit(S.nav);
	b->busy = 1;
	if (!S.nav_visible) /* read by make test */
		fprintf(stderr, "tantraos-home: navigation bar shown %dx%d\n", b->w / S.scale, b->h / S.scale);
	S.nav_visible = 1;
}

/* Back, from the button or the shell's back gesture: close what the home
 * screen shows first, then pass it to the app in front. */
static void nav_back(void)
{
	if (S.locked)
		return;
	fprintf(stderr, "tantraos-home: back\n"); /* read by make test */
	if (PM.shown) {
		pm_close();
		return;
	}
	if (S.ov_mode == OV_SHADE) {
		shade_close();
		return;
	}
	if (KB.shown == KM_FULL) {
		KB.user_hidden = 1;
		KB.dirty = 1;
		return;
	}
	if (S.prompt) { /* the permission question: not answered, nothing started */
		S.prompt = 0;
		S.dirty = 1;
		return;
	}
	if (S.home_front) {
		if (S.mode == MODE_SWITCHER) { /* back to the app the switcher came from */
			for (int i = 0; i < nwins; i++)
				if (!wins[i].closing) {
					win_activate(i);
					return;
				}
			S.mode = MODE_HOME;
			S.dirty = 1;
		}
		return;
	}
	if (S.shell)
		tantraos_shell_v1_send_back(S.shell);
}

static void nav_home(void)
{
	if (S.locked || !S.shell)
		return;
	tantraos_shell_v1_go_home(S.shell);
	sh_home(NULL, S.shell);
}

static void nav_recents(void)
{
	if (S.locked || !S.shell)
		return;
	if (S.home_front && S.mode == MODE_SWITCHER) { /* pressed again: the last app */
		nav_back();
		return;
	}
	tantraos_shell_v1_go_home(S.shell);
	sh_show_switcher(NULL, S.shell);
}

static int nav_key_at(double x)
{
	double u = S.w / 360.0;
	return x < 125 * u ? NAV_BACK : x < 235 * u ? NAV_HOME : NAV_RECENTS;
}

static void nav_press(double x, double y)
{
	S.nav_key = nav_key_at(x);
	S.nav_x0 = x;
	S.nav_y0 = y;
	S.nav_dirty = 1;
}

/* A button acts on release, if the finger stayed on it: a drag (such as a
 * short swipe up from the edge) presses nothing. */
static void nav_release(double x, double y)
{
	double u = S.w / 360.0;
	int k = S.nav_key;
	S.nav_key = NAV_NONE;
	S.nav_dirty = 1;
	if (k == NAV_NONE || k != nav_key_at(x) || hypot(x - S.nav_x0, y - S.nav_y0) > 12 * u)
		return;
	if (k == NAV_BACK)
		nav_back();
	else if (k == NAV_HOME)
		nav_home();
	else
		nav_recents();
}

/* Arrow cursor for mouse use (emulator, docked phone). Touch-only devices can
 * hide it with TANTRAOS_NO_CURSOR=1. Drawn once into its own small buffer. */
#define CURSOR_SIZE 24
static struct wl_surface *cursor_surf;
static struct wl_buffer *cursor_buf;

static void cursor_init(void)
{
	int stride = CURSOR_SIZE * 4;
	size_t size = (size_t)stride * CURSOR_SIZE;
	int fd = memfd_create("tantraos-cursor", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0)
		goto fail;
	void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED)
		goto fail;
	cairo_surface_t *cs = cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32,
								  CURSOR_SIZE, CURSOR_SIZE, stride);
	cairo_t *cr = cairo_create(cs);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_move_to(cr, 2, 2);
	cairo_line_to(cr, 2, 19);
	cairo_line_to(cr, 6.5, 15);
	cairo_line_to(cr, 9.5, 21.5);
	cairo_line_to(cr, 12.5, 20);
	cairo_line_to(cr, 9.5, 13.5);
	cairo_line_to(cr, 15.5, 13.5);
	cairo_close_path(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_set_line_width(cr, 1.5);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_stroke(cr);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
	struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, size);
	cursor_buf = wl_shm_pool_create_buffer(pool, 0, CURSOR_SIZE, CURSOR_SIZE, stride,
					       WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	cursor_surf = wl_compositor_create_surface(S.comp);
	wl_surface_attach(cursor_surf, cursor_buf, 0, 0);
	wl_surface_damage_buffer(cursor_surf, 0, 0, CURSOR_SIZE, CURSOR_SIZE);
	wl_surface_commit(cursor_surf);
	return;
fail:
	if (fd >= 0)
		close(fd);
	cursor_surf = NULL;
}

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
		    wl_fixed_t x, wl_fixed_t y)
{
	(void)d;
	S.ptr_focus = s;
	/* hotspot is the arrow tip at (2,2); NULL surface hides the cursor */
	wl_pointer_set_cursor(p, serial, cursor_surf, 2, 2);
	S.px = wl_fixed_to_double(x) * S.scale;
	S.py = wl_fixed_to_double(y) * S.scale;
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
	(void)d; (void)p; (void)serial; (void)s;
	S.ptr_focus = NULL;
	S.lk_pressing = 0;
	if (KB.down)
		kb_cancel();
	if (S.pressed >= 0 || S.sw_target != SW_NONE)
		cancel_press();
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)p; (void)time;
	S.px = wl_fixed_to_double(x) * S.scale;
	S.py = wl_fixed_to_double(y) * S.scale;
	if (S.lock && S.ptr_focus == S.lock)
		return;
	if (S.ov && S.ptr_focus == S.ov) {
		ov_motion(S.px, S.py);
		return;
	}
	if (KB.s && S.ptr_focus == KB.s) {
		kb_motion(S.px, S.py);
		return;
	}
	if (S.bar && S.ptr_focus == S.bar)
		return;
	if (S.nav && S.ptr_focus == S.nav)
		return;
	motion(S.px, S.py);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time,
		     uint32_t button, uint32_t state)
{
	(void)d; (void)p; (void)serial; (void)time;
	if (button != BTN_LEFT)
		return;
	int down = state == WL_POINTER_BUTTON_STATE_PRESSED;
	if (S.lock && S.ptr_focus == S.lock) {
		if (down)
			lock_press(S.px, S.py);
		else
			lock_release(S.px, S.py);
		return;
	}
	/* The pointer stays on the surface it pressed until release (implicit
	 * grab), so a pull-down that started on the bar ends on the bar too. */
	if (S.ov && S.ptr_focus == S.ov) {
		if (down)
			ov_press(S.px, S.py);
		else
			ov_release(S.px, S.py);
		return;
	}
	if (KB.s && S.ptr_focus == KB.s) {
		if (down)
			kb_press(S.px, S.py);
		else
			kb_release(S.px, S.py);
		return;
	}
	if (S.bar && S.ptr_focus == S.bar) {
		if (down)
			bar_press(S.py);
		else
			bar_release(S.py);
		return;
	}
	if (S.nav && S.ptr_focus == S.nav) {
		if (down)
			nav_press(S.px, S.py);
		else
			nav_release(S.px, S.py);
		return;
	}
	if (state == WL_POINTER_BUTTON_STATE_PRESSED)
		press(S.px, S.py);
	else
		release();
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t v)
{
	(void)d; (void)p; (void)time; (void)axis; (void)v;
}
/* Every event of the bound version needs a handler: libwayland aborts on a NULL one. */
static void p_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void p_axis_source(void *d, struct wl_pointer *p, uint32_t src) { (void)d; (void)p; (void)src; }
static void p_axis_stop(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis)
{
	(void)d; (void)p; (void)time; (void)axis;
}
static void p_axis_discrete(void *d, struct wl_pointer *p, uint32_t axis, int32_t disc)
{
	(void)d; (void)p; (void)axis; (void)disc;
}
static const struct wl_pointer_listener pointer_listener = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
	.frame = p_frame, .axis_source = p_axis_source, .axis_stop = p_axis_stop,
	.axis_discrete = p_axis_discrete,
};

static void t_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time,
		   struct wl_surface *s, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)t; (void)serial; (void)time;
	if (id != 0)
		return;
	S.touch_focus = s;
	S.px = wl_fixed_to_double(x) * S.scale;
	S.py = wl_fixed_to_double(y) * S.scale;
	if (S.lock && s == S.lock) {
		lock_press(S.px, S.py);
		return;
	}
	if (S.ov && s == S.ov) {
		ov_press(S.px, S.py);
		return;
	}
	if (KB.s && s == KB.s) {
		kb_press(S.px, S.py);
		return;
	}
	if (S.bar && s == S.bar) {
		bar_press(S.py);
		return;
	}
	if (S.nav && s == S.nav) {
		nav_press(S.px, S.py);
		return;
	}
	press(S.px, S.py);
}
static void t_up(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id)
{
	(void)d; (void)t; (void)serial; (void)time;
	if (id != 0)
		return;
	if (S.lock && S.touch_focus == S.lock)
		lock_release(S.px, S.py);
	else if (S.ov && S.touch_focus == S.ov)
		ov_release(S.px, S.py);
	else if (KB.s && S.touch_focus == KB.s)
		kb_release(S.px, S.py);
	else if (S.bar && S.touch_focus == S.bar)
		bar_release(S.py);
	else if (S.nav && S.touch_focus == S.nav)
		nav_release(S.px, S.py);
	else
		release();
}
static void t_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)t; (void)time;
	if (id != 0)
		return;
	S.px = wl_fixed_to_double(x) * S.scale;
	S.py = wl_fixed_to_double(y) * S.scale;
	if (S.ov && S.touch_focus == S.ov)
		ov_motion(S.px, S.py);
	else if (KB.s && S.touch_focus == KB.s)
		kb_motion(S.px, S.py);
	else if (!(S.lock && S.touch_focus == S.lock) && !(S.bar && S.touch_focus == S.bar) &&
		 !(S.nav && S.touch_focus == S.nav))
		motion(S.px, S.py);
}
static void t_frame(void *d, struct wl_touch *t) { (void)d; (void)t; }
static void t_cancel(void *d, struct wl_touch *t)
{
	(void)d; (void)t;
	S.lk_pressing = 0;
	S.lk_key = -1;
	S.bar_pressing = 0;
	if (S.nav_key != NAV_NONE) {
		S.nav_key = NAV_NONE;
		S.nav_dirty = 1;
	}
	if (KB.down)
		kb_cancel();
	if (S.sh_target != SH_NONE) {
		S.sh_target = SH_NONE;
		S.ov_dirty = 1;
	}
	cancel_press();
}
static const struct wl_touch_listener touch_listener = {
	.down = t_down, .up = t_up, .motion = t_motion, .frame = t_frame, .cancel = t_cancel,
};

/* Keyboard: only the lock screen uses it (PIN entry). Raw evdev key codes;
 * no keymap is needed for digits, Enter, Backspace and Escape. */
static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size)
{
	(void)d; (void)k; (void)fmt; (void)size;
	close(fd);
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s,
		    struct wl_array *keys)
{
	(void)d; (void)k; (void)serial; (void)s; (void)keys;
}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
	(void)d; (void)k; (void)serial; (void)s;
}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key,
		  uint32_t state)
{
	(void)d; (void)k; (void)serial; (void)time;
	if (state == WL_KEYBOARD_KEY_STATE_PRESSED && S.locked)
		lock_key(key);
}
static void k_modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep,
			uint32_t lat, uint32_t lock, uint32_t group)
{
	(void)d; (void)k; (void)serial; (void)dep; (void)lat; (void)lock; (void)group;
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
	(void)d; (void)k; (void)rate; (void)delay;
}
static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key,
	.modifiers = k_modifiers, .repeat_info = k_repeat,
};

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps)
{
	(void)d;
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !S.ptr) {
		S.ptr = wl_seat_get_pointer(seat);
		wl_pointer_add_listener(S.ptr, &pointer_listener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !S.touch) {
		S.touch = wl_seat_get_touch(seat);
		wl_touch_add_listener(S.touch, &touch_listener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !S.kbd) {
		S.kbd = wl_seat_get_keyboard(seat);
		wl_keyboard_add_listener(S.kbd, &keyboard_listener, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ---------- xdg shell ---------- */

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t serial)
{
	(void)d;
	xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

/* The output's integer scale, for all four surfaces (the status bar, lock and
 * overlay surfaces sit on the home screen's output). It comes from the output
 * the home screen's surface entered (wl_output.scale); a compositor with
 * wl_compositor v6 also says it with preferred_buffer_scale. */
#define MAX_OUTPUTS 4
static struct out {
	struct wl_output *o;
	int scale;
} outs[MAX_OUTPUTS];
static struct wl_output *cur_output;

static void set_scale(int32_t factor)
{
	if (factor < 1 || factor == S.scale)
		return;
	fprintf(stderr, "tantraos-home: buffer scale %d\n", factor);
	S.scale = factor;
	if (S.lw > 0) {
		S.w = S.lw * S.scale;
		S.h = S.lh * S.scale;
	}
	S.dirty = S.bar_dirty = S.lock_dirty = S.ov_dirty = 1;
}
static void surf_enter(void *d, struct wl_surface *s, struct wl_output *o)
{
	(void)d; (void)s;
	cur_output = o;
	for (int i = 0; i < MAX_OUTPUTS; i++)
		if (outs[i].o == o)
			set_scale(outs[i].scale);
}
static void surf_leave(void *d, struct wl_surface *s, struct wl_output *o)
{
	(void)d; (void)s; (void)o;
}
static void surf_scale(void *d, struct wl_surface *s, int32_t factor)
{
	(void)d; (void)s;
	set_scale(factor);
}
static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
			 int32_t sub, const char *make, const char *model, int32_t tr)
{
	(void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)tr;
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r)
{
	(void)d; (void)o; (void)flags; (void)w; (void)h; (void)r;
}
static void out_done(void *d, struct wl_output *o)
{
	struct out *e = d;
	if (o == cur_output)
		set_scale(e->scale);
}
static void out_scale(void *d, struct wl_output *o, int32_t factor)
{
	(void)o;
	((struct out *)d)->scale = factor;
}
static const struct wl_output_listener out_listener = {
	.geometry = out_geometry, .mode = out_mode, .done = out_done, .scale = out_scale,
};
static void surf_transform(void *d, struct wl_surface *s, uint32_t t)
{
	(void)d; (void)s; (void)t;
}
static const struct wl_surface_listener surf_listener = {
	.enter = surf_enter, .leave = surf_leave,
	.preferred_buffer_scale = surf_scale, .preferred_buffer_transform = surf_transform,
};

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial)
{
	(void)d;
	xdg_surface_ack_configure(xs, serial);
	if (S.pend_w > 0 && S.pend_h > 0) {
		S.lw = S.pend_w;
		S.lh = S.pend_h;
		S.w = S.lw * S.scale;
		S.h = S.lh * S.scale;
	}
	S.configured = 1;
	S.dirty = 1;
	S.bar_dirty = 1; /* the bar follows the screen width */
}
static const struct xdg_surface_listener xs_listener = { .configure = xs_configure };

static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st)
{
	(void)d; (void)t; (void)st;
	S.pend_w = w;
	S.pend_h = h;
}
static void top_close(void *d, struct xdg_toplevel *t)
{
	(void)d; (void)t;
	S.running = 0;
}
static const struct xdg_toplevel_listener top_listener = { .configure = top_configure, .close = top_close };

/* tantraos-shell only lets the installed home screen bind its protocol (and
 * disconnects anyone else), so a copy run from elsewhere does without it. */
static int is_installed_home(void)
{
	char exe[256];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n < 0)
		return 0;
	exe[n] = 0;
	return !strcmp(exe, HOME_EXE);
}

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
	(void)d;
	if (!strcmp(iface, tantraos_shell_v1_interface.name) && !S.shell && is_installed_home()) {
		S.shell = wl_registry_bind(r, name, &tantraos_shell_v1_interface, 1);
		tantraos_shell_v1_add_listener(S.shell, &shell_listener, NULL);
		return;
	}
	if (!strcmp(iface, wl_compositor_interface.name)) {
		S.comp = wl_registry_bind(r, name, &wl_compositor_interface, ver < 6 ? ver : 6);
	} else if (!strcmp(iface, wl_output_interface.name) && ver >= 2) {
		for (int i = 0; i < MAX_OUTPUTS; i++)
			if (!outs[i].o) {
				outs[i].scale = 1;
				outs[i].o = wl_registry_bind(r, name, &wl_output_interface, 2);
				wl_output_add_listener(outs[i].o, &out_listener, &outs[i]);
				break;
			}
	} else if (!strcmp(iface, wl_shm_interface.name))
		S.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		S.wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(S.wm, &wm_listener, NULL);
	} else if (!strcmp(iface, wl_seat_interface.name) && !S.seat) {
		S.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
		wl_seat_add_listener(S.seat, &seat_listener, NULL);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* ---------- main loop ---------- */

static int next_timeout_ms(void)
{
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	int ms = (60 - tm.tm_sec) * 1000;
	if (S.toast[0]) {
		int tms = (int)((S.toast_until - now_mono()) * 1000) + 20;
		if (tms < ms)
			ms = tms < 0 ? 0 : tms;
	}
	if (S.locked && S.lockout_until > 0 && ms > 1000)
		ms = 1000; /* lockout countdown on the PIN pad */
	if (S.ov_mode == OV_BANNER) {
		int bms = (int)((S.banner_until - now_mono()) * 1000) + 20;
		if (bms < ms)
			ms = bms < 0 ? 0 : bms;
	}
	if (VOL.shown) {
		int vms = (int)((VOL.until - now_mono()) * 1000) + 5;
		if (vms < ms)
			ms = vms < 0 ? 0 : vms;
	}
	int kms = kb_timeout_ms();
	if (kms >= 0 && kms < ms)
		ms = kms;
	int lms = qs_long_press_ms();
	if (lms >= 0 && lms < ms)
		ms = lms;
	sd_bus *buses[2] = { S.nbus, S.sbus };
	for (int i = 0; i < 2; i++) {
		uint64_t until;
		if (buses[i] && sd_bus_get_timeout(buses[i], &until) >= 0 && until != UINT64_MAX) {
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			uint64_t now = (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
			int bus_ms = until > now ? (int)((until - now + 999) / 1000) : 0;
			if (bus_ms < ms)
				ms = bus_ms;
		}
	}
	return ms;
}

int main(void)
{
	signal(SIGCHLD, SIG_IGN); /* launched apps are reaped automatically */
	signal(SIGPIPE, SIG_IGN); /* tantraos-pin may exit before reading the PIN */
	load_apps();
	int apps_fd = apps_watch();

	S.dpy = wl_display_connect(NULL);
	if (!S.dpy) {
		fprintf(stderr, "tantraos-home: cannot connect to Wayland display\n");
		return 1;
	}
	struct wl_registry *reg = wl_display_get_registry(S.dpy);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(S.dpy);
	if (!S.comp || !S.shm || !S.wm) {
		fprintf(stderr, "tantraos-home: compositor lacks wl_compositor/wl_shm/xdg_wm_base\n");
		return 1;
	}

	const char *nc = getenv("TANTRAOS_NO_CURSOR");
	if (!nc || strcmp(nc, "1"))
		cursor_init();

	S.w = 540;
	S.h = 1080;
	S.home_front = 1; /* until the shell says otherwise */
	S.scale = 1;
	S.surf = wl_compositor_create_surface(S.comp);
	wl_surface_add_listener(S.surf, &surf_listener, NULL);
	S.xs = xdg_wm_base_get_xdg_surface(S.wm, S.surf);
	xdg_surface_add_listener(S.xs, &xs_listener, NULL);
	S.top = xdg_surface_get_toplevel(S.xs);
	xdg_toplevel_add_listener(S.top, &top_listener, NULL);
	xdg_toplevel_set_title(S.top, "TantraOS Home");
	xdg_toplevel_set_app_id(S.top, "tantraos-home");
	xdg_toplevel_set_fullscreen(S.top, NULL);
	wl_surface_commit(S.surf);

	S.running = 1;
	nbus_init();
	clock_format_read();
	qs_init();
	pw_init();
	apps_bus_init();
	struct pollfd pfd[5] = { { .fd = wl_display_get_fd(S.dpy), .events = POLLIN },
				 { .fd = -1, .events = POLLIN },
				 { .fd = -1, .events = POLLIN },
				 { .fd = -1, .events = POLLIN },
				 { .fd = apps_fd, .events = POLLIN } };
	while (S.running) {
		if (S.configured && S.shell && !S.bar)
			bar_init();
		if (S.configured && S.shell && !S.nav)
			nav_init();
		if (S.configured && S.shell && !S.lock)
			lock_init();
		if (S.lock && S.locked && S.lock_dirty)
			lock_redraw();
		if (S.configured && S.shell && !S.ov)
			ov_init();
		if (S.ov && S.ov_dirty)
			ov_redraw();
		if (S.configured && S.shell && !KB.s)
			kb_init();
		if (KB.s) {
			kb_tick();
			if (KB.dirty)
				kb_redraw();
		}
		if (S.configured && S.dirty)
			redraw();
		if (S.bar && S.bar_dirty)
			bar_redraw();
		if (S.nav && S.nav_dirty)
			nav_redraw();
		while (wl_display_prepare_read(S.dpy) != 0)
			wl_display_dispatch_pending(S.dpy);
		wl_display_flush(S.dpy);
		pfd[1].fd = S.check_fd; /* a running PIN check, or -1 (ignored) */
		pfd[1].revents = 0;
		pfd[2].fd = S.nbus ? sd_bus_get_fd(S.nbus) : -1;
		pfd[2].events = S.nbus ? sd_bus_get_events(S.nbus) : 0;
		pfd[2].revents = 0;
		pfd[3].fd = S.sbus ? sd_bus_get_fd(S.sbus) : -1;
		pfd[3].events = S.sbus ? sd_bus_get_events(S.sbus) : 0;
		pfd[3].revents = 0;
		pfd[4].revents = 0;
		int r = poll(pfd, 5, next_timeout_ms());
		if (r > 0 && pfd[1].revents)
			pin_read_result();
		if (r > 0 && (pfd[4].revents & POLLIN))
			apps_changed(apps_fd);
		if (S.nbus) /* also runs bus timeouts */
			while (sd_bus_process(S.nbus, NULL) > 0)
				;
		if (S.sbus)
			while (sd_bus_process(S.sbus, NULL) > 0)
				;
		if (r > 0 && (pfd[0].revents & POLLIN)) {
			if (wl_display_read_events(S.dpy) < 0)
				break;
		} else {
			wl_display_cancel_read(S.dpy);
			if (r < 0 && errno != EINTR)
				break;
		}
		if (wl_display_dispatch_pending(S.dpy) < 0)
			break;
		/* minute rollover or toast expiry -> redraw */
		time_t t = time(NULL);
		struct tm tm;
		localtime_r(&t, &tm);
		if (tm.tm_min != S.last_min) {
			tzset(); /* localtime_r() does not look for a new time zone */
			localtime_r(&t, &tm);
		}
		if (tm.tm_min != S.last_min || tm.tm_gmtoff != S.last_off) {
			S.last_off = tm.tm_gmtoff;
			S.last_min = -1;
			S.dirty = S.bar_dirty = S.lock_dirty = 1;
		}
		if (S.locked && S.lockout_until > 0) { /* countdown, then clear it */
			if (now_mono() >= S.lockout_until)
				S.lockout_until = 0;
			S.lock_dirty = 1;
		}
		if (S.toast[0] && now_mono() >= S.toast_until)
			S.dirty = 1;
		if (S.ov_mode == OV_BANNER && now_mono() >= S.banner_until) {
			S.ov_mode = OV_NONE;
			S.ov_dirty = 1;
		}
		if (S.ov_mode == OV_SHADE && tm.tm_min != S.last_min)
			S.ov_dirty = 1;
		qs_long_press_check();
		vol_check();
	}
	wl_display_disconnect(S.dpy);
	return 0;
}
