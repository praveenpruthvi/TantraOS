/*
 * Copyright 2020 Collabora, Ltd.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#ifndef WESTON_KIOSK_SHELL_H
#define WESTON_KIOSK_SHELL_H

#include <libweston/desktop.h>
#include <libweston/libweston.h>
#include <libweston/config-parser.h>

struct kiosk_shell {
	struct weston_compositor *compositor;
	struct weston_desktop *desktop;

	struct wl_listener destroy_listener;
	struct wl_listener output_created_listener;
	struct wl_listener output_resized_listener;
	struct wl_listener output_moved_listener;
	struct wl_listener seat_created_listener;
	struct wl_listener transform_listener;

	struct weston_layer background_layer;
	struct weston_layer normal_layer;
	struct weston_layer inactive_layer;

	struct wl_list output_list;
	struct wl_list seat_list;

	const struct weston_xwayland_surface_api *xwayland_surface_api;
	struct weston_config *config;
	struct wl_listener session_listener;

	/* TANTRAOS: tantraos-shell-v1 state (tantraos-shell-protocol.c) */
	struct wl_list tantraos_resources;
	uint32_t tantraos_next_id;
	uint32_t tantraos_focused_id;	/* UINT32_MAX until known; 0 = home */
	struct weston_layer tantraos_panel_layer;	/* status bar, above apps */
	struct weston_surface *tantraos_bar_surface;
	struct weston_view *tantraos_bar_view;
	struct wl_listener tantraos_bar_destroy_listener;
	int32_t tantraos_bar_height;	/* space reserved at the top for apps */
	struct weston_surface *tantraos_overlay_surface;	/* banners, notification list */
	struct weston_view *tantraos_overlay_view;
	struct wl_listener tantraos_overlay_destroy_listener;
	/* TANTRAOS: screen lock (tantraos-lock.c) */
	bool tantraos_locked;
	struct weston_layer tantraos_lock_layer;
	struct weston_curtain *tantraos_lock_curtain;
	struct weston_surface *tantraos_lock_surface;
	struct weston_view *tantraos_lock_view;
	struct wl_listener tantraos_lock_destroy_listener;
	struct wl_listener tantraos_idle_listener;
	/* TANTRAOS: screen power (tantraos-lock.c) */
	bool tantraos_screen_off;
	struct weston_touch_grab tantraos_off_touch_grab;
	struct weston_keyboard_grab tantraos_power_grab;	/* power key held down */
	struct wl_event_source *tantraos_power_timer;	/* long press */
	struct weston_keyboard_grab tantraos_volume_grab;	/* volume key held down */
	struct wl_event_source *tantraos_volume_timer;	/* repeats while held */
	uint32_t tantraos_volume_key;
	/* TANTRAOS: on-screen keyboard (tantraos-keyboard.c) */
	struct weston_layer tantraos_kbd_layer;	/* under the status bar, above apps */
	struct weston_surface *tantraos_kbd_surface;
	struct weston_view *tantraos_kbd_view;
	struct wl_listener tantraos_kbd_destroy_listener;
	int32_t tantraos_kbd_height;	/* space reserved at the bottom for apps */
	struct wl_list tantraos_text_inputs;	/* zwp_text_input_v3 objects */
	struct wl_list tantraos_kbd_seats;	/* keyboard focus watchers */
	struct wl_listener tantraos_seat_created_listener;
	bool tantraos_kbd_wanted;
	uint32_t tantraos_kbd_purpose;
	/* TANTRAOS: navigation bar (tantraos-shell-protocol.c); hidden in
	 * gesture navigation, where the side edges go back */
	struct weston_surface *tantraos_nav_surface;
	struct weston_view *tantraos_nav_view;
	struct wl_listener tantraos_nav_destroy_listener;
	int32_t tantraos_nav_height;	/* space reserved at the bottom, under the keyboard */
};

struct kiosk_shell_surface {
	struct weston_desktop_surface *desktop_surface;
	struct weston_view *view;

	struct kiosk_shell *shell;

	struct kiosk_shell_output *output;
	struct wl_listener output_destroy_listener;

	struct wl_signal destroy_signal;

	struct wl_signal parent_destroy_signal;
	struct wl_listener parent_destroy_listener;
	struct kiosk_shell_surface *parent;

	struct wl_list surface_tree_list;
	struct wl_list surface_tree_link;

	int focus_count;

	int32_t last_width, last_height;
	bool grabbed;

	struct {
		bool is_set;
		struct weston_coord_global pos;
	} xwayland;

	bool appid_output_assigned;

	/* TANTRAOS: app switcher state (tantraos-shell-protocol.c) */
	uint32_t tantraos_id;		/* 0 = not announced as a window */
	char *tantraos_app_id;
	char *tantraos_title;
	struct wl_event_source *tantraos_kill_timer;
};

struct kiosk_shell_seat {
	struct weston_seat *seat;
	struct wl_listener seat_destroy_listener;
	struct weston_surface *focused_surface;

	struct wl_list link;	/** kiosk_shell::seat_list */
};

struct kiosk_shell_output {
	struct weston_output *output;
	struct wl_listener output_destroy_listener;
	struct weston_curtain *curtain;

	struct kiosk_shell *shell;
	struct wl_list link;

	char *app_ids;
	char *x11_wm_name_app_ids;
	char *x11_wm_class_app_ids;

	struct wl_list *active_surface_tree;
};

/* TANTRAOS additions (see tantraos-home-gesture.c and README.md) */
struct kiosk_shell_surface *
get_kiosk_shell_surface(struct weston_surface *surface);
struct kiosk_shell_seat *
get_kiosk_shell_seat(struct weston_seat *seat);
void
kiosk_shell_surface_activate(struct kiosk_shell_surface *shsurf,
			     struct kiosk_shell_seat *kiosk_seat,
			     uint32_t activate_flags);
void
kiosk_shell_surface_bring_to_front(struct kiosk_shell_surface *shsurf,
				   struct kiosk_shell_seat *kiosk_seat);
void
tantraos_shell_add_home_bindings(struct kiosk_shell *shell);

#define TANTRAOS_HOME_APP_ID "tantraos-home"

void
tantraos_shell_go_home(struct kiosk_shell *shell, struct weston_seat *seat);
void
tantraos_shell_protocol_init(struct kiosk_shell *shell);
void
tantraos_shell_surface_committed(struct kiosk_shell_surface *shsurf);
void
tantraos_shell_surface_activated(struct kiosk_shell_surface *shsurf);
void
tantraos_shell_surface_removed(struct kiosk_shell_surface *shsurf);
void
tantraos_shell_send_home(struct kiosk_shell *shell);
void
tantraos_shell_send_show_switcher(struct kiosk_shell *shell);
struct weston_geometry
tantraos_shell_work_area(struct kiosk_shell_surface *shsurf,
			 struct weston_output *output);
void
tantraos_shell_center_view(struct kiosk_shell_surface *shsurf,
			   struct weston_output *output);
void
kiosk_shell_surface_reconfigure_for_output(struct kiosk_shell_surface *shsurf);

bool
tantraos_shell_is_locked(struct kiosk_shell *shell);
void
tantraos_shell_lock(struct kiosk_shell *shell);
void
tantraos_shell_unlock(struct kiosk_shell *shell);
void
tantraos_shell_lock_init(struct kiosk_shell *shell);
void
tantraos_shell_lock_fini(struct kiosk_shell *shell);
void
tantraos_shell_set_lock_surface(struct kiosk_shell *shell, struct wl_resource *resource,
				struct weston_surface *surface);
void
tantraos_shell_send_lock_state(struct kiosk_shell *shell);
void
tantraos_shell_work_area_changed(struct kiosk_shell *shell);
void
tantraos_shell_send_power_menu(struct kiosk_shell *shell);

void
tantraos_shell_send_volume_key(struct kiosk_shell *shell, int32_t step);

void
tantraos_shell_keyboard_init(struct kiosk_shell *shell);
void
tantraos_shell_keyboard_fini(struct kiosk_shell *shell);
void
tantraos_shell_set_keyboard_surface(struct kiosk_shell *shell, struct wl_resource *resource,
				    struct weston_surface *surface);
void
tantraos_shell_keyboard_text(struct kiosk_shell *shell, const char *text, uint32_t modifiers);
void
tantraos_shell_keyboard_key(struct kiosk_shell *shell, uint32_t key, uint32_t modifiers);
void
tantraos_shell_send_keyboard_wanted(struct kiosk_shell *shell, struct wl_resource *resource);
void
tantraos_shell_keyboard_place(struct kiosk_shell *shell);
void
tantraos_shell_back(struct kiosk_shell *shell);
void
tantraos_shell_send_back_key(struct kiosk_shell *shell);
void
tantraos_shell_surface_minimized(struct kiosk_shell_surface *shsurf);

#endif /* WESTON_KIOSK_SHELL_H */
