/* D2 spike: the Settings page in LVGL 9 (see ../README.md). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "lvgl/lvgl.h"

#define FONT_DIR "/usr/share/fonts/dejavu/"
static lv_font_t *f_title, *f_section, *f_row, *f_sub;

static lv_obj_t *add_row(lv_obj_t *card, const char *title, const char *subtitle)
{
	lv_obj_t *row = lv_obj_create(card);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), 64);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 12, 0);
	lv_obj_set_scrollable(row, false);

	lv_obj_t *texts = lv_obj_create(row);
	lv_obj_remove_style_all(texts);
	lv_obj_set_size(texts, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(texts, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(texts, 2, 0);
	lv_obj_t *l = lv_label_create(texts);
	lv_label_set_text(l, title);
	lv_obj_set_style_text_font(l, f_row, 0);
	if (subtitle) {
		lv_obj_t *s = lv_label_create(texts);
		lv_label_set_text(s, subtitle);
		lv_obj_set_style_text_font(s, f_sub, 0);
		lv_obj_set_style_text_color(s, lv_color_hex(0x6b7280), 0);
	}
	return row;
}

static void sw(lv_obj_t *row, bool on)
{
	lv_obj_t *s = lv_switch_create(row);
	if (on)
		lv_obj_add_state(s, LV_STATE_CHECKED);
}

static void slider(lv_obj_t *row, int v)
{
	lv_obj_t *s = lv_slider_create(row);
	lv_slider_set_range(s, 1, 100);
	lv_slider_set_value(s, v, LV_ANIM_OFF);
	lv_obj_set_flex_grow(s, 1);
	lv_obj_set_style_margin_left(s, 16, 0);
}

static lv_obj_t *section(lv_obj_t *page, const char *name)
{
	lv_obj_t *h = lv_label_create(page);
	lv_label_set_text(h, name);
	lv_obj_set_style_text_font(h, f_section, 0);
	lv_obj_set_style_text_color(h, lv_color_hex(0x3b5bdb), 0);
	lv_obj_set_style_margin_left(h, 16, 0);
	lv_obj_set_style_margin_top(h, 18, 0);
	lv_obj_set_style_margin_bottom(h, 6, 0);

	lv_obj_t *card = lv_obj_create(page);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(card, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(card, 14, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scrollable(card, false);
	return card;
}

static lv_font_t *font(const char *file, int px, int bold)
{
	lv_font_t *f = lv_freetype_font_create(file, LV_FREETYPE_FONT_RENDER_MODE_BITMAP, px,
					      bold ? LV_FREETYPE_FONT_STYLE_BOLD : LV_FREETYPE_FONT_STYLE_NORMAL);
	if (!f) {
		fprintf(stderr, "settings-lvgl: cannot load %s\n", file);
		exit(1);
	}
	return f;
}

int main(void)
{
	static char app_id[] = "org.tantraos.SpikeLvgl"; /* LVGL uses the title as the app id */
	lv_init(); /* also starts FreeType (LV_USE_FREETYPE) */
	f_title = font(FONT_DIR "DejaVuSans-Bold.ttf", 30, 0);
	f_section = font(FONT_DIR "DejaVuSans-Bold.ttf", 15, 0);
	f_row = font(FONT_DIR "DejaVuSans.ttf", 18, 0);
	f_sub = font(FONT_DIR "DejaVuSans.ttf", 14, 0);

	lv_display_t *disp = lv_wayland_window_create(540, 1038, app_id, NULL);
	if (!disp) {
		fprintf(stderr, "settings-lvgl: cannot open a Wayland window\n");
		return 1;
	}

	lv_obj_t *page = lv_screen_active();
	lv_obj_set_style_bg_color(page, lv_color_hex(0xf4f5f7), 0);
	lv_obj_set_style_text_font(page, f_row, 0);
	lv_obj_set_style_text_color(page, lv_color_hex(0x111827), 0);
	lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_hor(page, 12, 0);
	lv_obj_set_style_pad_bottom(page, 24, 0);
	lv_obj_set_style_pad_row(page, 0, 0);
	lv_obj_set_scroll_dir(page, LV_DIR_VER);

	lv_obj_t *t = lv_label_create(page);
	lv_label_set_text(t, "Settings");
	lv_obj_set_style_text_font(t, f_title, 0);
	lv_obj_set_style_margin_left(t, 4, 0);
	lv_obj_set_style_margin_top(t, 24, 0);
	lv_obj_set_style_margin_bottom(t, 8, 0);

	lv_obj_t *c = section(page, "Connections");
	sw(add_row(c, "Wi-Fi", "Connected"), true);
	sw(add_row(c, "Bluetooth", NULL), false);
	sw(add_row(c, "Mobile data", NULL), true);
	sw(add_row(c, "Flight mode", NULL), false);

	c = section(page, "Display");
	slider(add_row(c, "Brightness", NULL), 70);
	sw(add_row(c, "Dark theme", NULL), false);
	sw(add_row(c, "Rotation lock", NULL), false);
	add_row(c, "Font size", "Default");

	c = section(page, "Sound and notifications");
	slider(add_row(c, "Volume", NULL), 50);
	sw(add_row(c, "Do not disturb", NULL), false);
	add_row(c, "Ringtone", "Default");

	c = section(page, "Device");
	lv_obj_t *bar = lv_bar_create(add_row(c, "Storage", "12.4 GB of 64 GB used"));
	lv_obj_set_size(bar, 140, 8);
	lv_bar_set_value(bar, 19, LV_ANIM_OFF);
	add_row(c, "Memory", "1.2 GB free of 2 GB");
	add_row(c, "About phone", "TantraOS 0.1");

	/* LVGL's Wayland driver reads compositor events from one of its timers
	 * (every LV_DEF_REFR_PERIOD ms), so the loop wakes at least that often.
	 * Sleep with usleep(): without an OS layer (LV_USE_OS LV_OS_NONE),
	 * lv_sleep_ms() is a busy wait and uses a whole core. */
	for (;;) {
		uint32_t ms = lv_timer_handler();
		if (ms == LV_NO_TIMER_READY || ms > LV_DEF_REFR_PERIOD)
			ms = LV_DEF_REFR_PERIOD;
		usleep(ms * 1000);
	}
}
