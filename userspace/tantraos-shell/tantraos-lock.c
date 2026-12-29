/*
 * Copyright © 2026 TantraOS contributors
 * SPDX-License-Identifier: MIT
 *
 * Screen lock for tantraos-shell.
 *
 * The shell starts locked. The lock layer sits above every other layer
 * (WESTON_LAYER_POSITION_LOCK). Locking moves into it an opaque black curtain
 * the size of any screen, which hides everything below and captures all
 * pointer and touch input, and on top of it the lock surface drawn by
 * tantraos-home. Unlocking moves both out again. Keyboard focus goes to the
 * lock surface (or nowhere until it is mapped). Home, switcher and edge-swipe
 * bindings do nothing while locked.
 *
 * The app and status bar layers are deliberately left in place: libweston
 * unmaps views that are moved into a layer that is not shown, so hiding the
 * app layer would leave windows mapped during the lock (such as the home
 * screen at start-up) invisible after unlocking.
 *
 * Locking: at start-up, the power key, Super+L, the screen-lock key, the
 * idle timeout (weston.ini [core] idle-time) and the protocol's lock request.
 * Unlocking: only the protocol's unlock request, from tantraos-home after it
 * has checked the PIN with tantraos-pin (or after a swipe when no PIN is set).
 *
 * Screen power, as on a phone: the power key and the idle timeout lock and
 * turn the screen off; the power key turns it back on, still locked. The
 * outputs are forced off (weston_output_power_off), so other input does not
 * turn them on as it would after weston_compositor_sleep(), and touches are
 * swallowed while the screen is off: nothing is tapped in a pocket.
 */

#include "config.h"

#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

#include <libweston/libweston.h>
#include <libweston/shell-utils.h>

#include "kiosk-shell.h"
#include "shared/helpers.h"
#include "tantraos-shell-v1-server-protocol.h"

#define CURTAIN_SIZE 16384   /* covers any output arrangement */

bool
tantraos_shell_is_locked(struct kiosk_shell *shell)
{
	return shell->tantraos_locked;
}

static struct weston_output *
first_output(struct kiosk_shell *shell)
{
	struct weston_output *output;

	wl_list_for_each(output, &shell->compositor->output_list, link)
		return output;
	return NULL;
}

/* Keyboard focus to the lock surface, or to nothing. */
static void
focus_lock(struct kiosk_shell *shell)
{
	struct weston_seat *seat;

	wl_list_for_each(seat, &shell->compositor->seat_list, link) {
		struct weston_keyboard *keyboard = weston_seat_get_keyboard(seat);

		if (shell->tantraos_lock_view)
			weston_view_activate_input(shell->tantraos_lock_view, seat,
						   WESTON_ACTIVATE_FLAG_NONE);
		else if (keyboard)
			weston_keyboard_set_focus(keyboard, NULL);
	}
}

/* Give keyboard focus back to the window that had it before locking. */
static void
restore_focus(struct kiosk_shell *shell)
{
	struct weston_seat *seat;

	wl_list_for_each(seat, &shell->compositor->seat_list, link) {
		struct kiosk_shell_seat *kseat = get_kiosk_shell_seat(seat);
		struct kiosk_shell_surface *shsurf;

		if (!kseat || !kseat->focused_surface)
			continue;
		shsurf = get_kiosk_shell_surface(kseat->focused_surface);
		if (shsurf)
			weston_view_activate_input(shsurf->view, seat, WESTON_ACTIVATE_FLAG_NONE);
	}
}

void
tantraos_shell_lock(struct kiosk_shell *shell)
{
	struct weston_seat *seat;

	if (shell->tantraos_locked)
		return;
	shell->tantraos_locked = true;

	/* end any gesture or grab in progress (edge swipe, app grabs) */
	wl_list_for_each(seat, &shell->compositor->seat_list, link)
		weston_seat_break_desktop_grabs(seat);

	if (shell->tantraos_lock_curtain)
		weston_view_move_to_layer(shell->tantraos_lock_curtain->view,
					  &shell->tantraos_lock_layer.view_list);
	if (shell->tantraos_lock_view) /* above the curtain */
		weston_view_move_to_layer(shell->tantraos_lock_view,
					  &shell->tantraos_lock_layer.view_list);
	focus_lock(shell);
	weston_compositor_schedule_repaint(shell->compositor);

	weston_log("tantraos-shell: locked\n");
	tantraos_shell_send_lock_state(shell);
}

void
tantraos_shell_unlock(struct kiosk_shell *shell)
{
	if (!shell->tantraos_locked)
		return;
	shell->tantraos_locked = false;

	if (shell->tantraos_lock_view)
		weston_view_move_to_layer(shell->tantraos_lock_view, NULL);
	if (shell->tantraos_lock_curtain)
		weston_view_move_to_layer(shell->tantraos_lock_curtain->view, NULL);
	restore_focus(shell);
	weston_compositor_schedule_repaint(shell->compositor);

	weston_log("tantraos-shell: unlocked\n");
	tantraos_shell_send_lock_state(shell);
}

/* ---------- lock surface ---------- */

static int
lock_get_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "tantraos lock screen");
}

static void
lock_committed(struct weston_surface *surface, struct weston_coord_surface new_origin)
{
	struct kiosk_shell *shell = surface->committed_private;
	struct weston_output *output = first_output(shell);

	if (!weston_surface_has_content(surface)) {
		/* no buffer: hide it */
		if (shell->tantraos_lock_view) {
			weston_view_destroy(shell->tantraos_lock_view);
			shell->tantraos_lock_view = NULL;
			weston_surface_unmap(surface);
			if (shell->tantraos_locked)
				focus_lock(shell);
		}
		return;
	}
	if (!output)
		return;

	if (!shell->tantraos_lock_view) {
		weston_surface_map(surface);
		shell->tantraos_lock_view = weston_view_create(surface);
		if (!shell->tantraos_lock_view)
			return;
		weston_view_set_position(shell->tantraos_lock_view, output->pos);
		if (shell->tantraos_locked) {
			/* inserted above the curtain */
			weston_view_move_to_layer(shell->tantraos_lock_view,
						  &shell->tantraos_lock_layer.view_list);
			focus_lock(shell);
		}
	}
	weston_view_set_position(shell->tantraos_lock_view, output->pos);
	weston_compositor_schedule_repaint(shell->compositor);
}

static void
lock_surface_destroyed(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_lock_destroy_listener);

	wl_list_remove(&listener->link);
	shell->tantraos_lock_surface = NULL;
	shell->tantraos_lock_view = NULL; /* destroyed with the surface */
	/* Stay locked: the curtain keeps everything covered until the home
	 * screen comes back (systemd restarts it) and unlocks. */
}

void
tantraos_shell_set_lock_surface(struct kiosk_shell *shell, struct wl_resource *resource,
				struct weston_surface *surface)
{
	if (surface->committed) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_ROLE,
				       "surface already has a role");
		return;
	}
	if (shell->tantraos_lock_surface) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_LOCK_SURFACE_EXISTS,
				       "a lock surface is already set");
		return;
	}
	surface->committed = lock_committed;
	surface->committed_private = shell;
	weston_surface_set_label_func(surface, lock_get_label);
	shell->tantraos_lock_surface = surface;
	shell->tantraos_lock_destroy_listener.notify = lock_surface_destroyed;
	wl_signal_add(&surface->destroy_signal, &shell->tantraos_lock_destroy_listener);
}

/* ---------- screen power ---------- */

static void
off_touch_down(struct weston_touch_grab *grab, const struct timespec *time,
	       int touch_id, struct weston_coord_global c)
{
}

static void
off_touch_up(struct weston_touch_grab *grab, const struct timespec *time,
	     int touch_id)
{
}

static void
off_touch_motion(struct weston_touch_grab *grab, const struct timespec *time,
		 int touch_id, struct weston_coord_global c)
{
}

static void
off_touch_frame(struct weston_touch_grab *grab)
{
}

static void
off_touch_cancel(struct weston_touch_grab *grab)
{
}

static const struct weston_touch_grab_interface off_touch_grab_interface = {
	off_touch_down,
	off_touch_up,
	off_touch_motion,
	off_touch_frame,
	off_touch_cancel,
};

/* The touch grab is held on the first seat with a touchscreen: a phone has
 * one. Locking has already ended any other grab. */
static void
swallow_touch(struct kiosk_shell *shell, bool on)
{
	struct weston_touch_grab *grab = &shell->tantraos_off_touch_grab;
	struct weston_seat *seat;
	struct weston_touch *touch;

	if (!on) {
		if (grab->touch && grab->touch->grab == grab)
			weston_touch_end_grab(grab->touch);
		grab->touch = NULL;
		return;
	}
	wl_list_for_each(seat, &shell->compositor->seat_list, link) {
		touch = weston_seat_get_touch(seat);
		if (touch && touch->grab == &touch->default_grab) {
			grab->interface = &off_touch_grab_interface;
			weston_touch_start_grab(touch, grab);
			return;
		}
	}
}

/* Tells tantraos-powerd (root) whether the screen is on: it holds a wakelock
 * while it is, and lets the phone suspend when it is off. Written to a new
 * file and renamed, so powerd never reads half of it. */
#define SCREEN_STATE_DIR "/run/tantraos-power"

static void
report_screen(bool on)
{
	const char *tmp = SCREEN_STATE_DIR "/.screen";
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

	if (fd < 0)
		return; /* no powerd directory (a desktop session) */
	bool ok = write(fd, on ? "on\n" : "off\n", on ? 3 : 4) == (on ? 3 : 4);

	ok = close(fd) == 0 && ok;
	if (!ok || rename(tmp, SCREEN_STATE_DIR "/screen") < 0)
		weston_log("tantraos-shell: cannot report the screen state\n");
}

static void
screen_set(struct kiosk_shell *shell, bool on)
{
	struct weston_output *output;

	if (shell->tantraos_screen_off == !on)
		return;
	shell->tantraos_screen_off = !on;

	wl_list_for_each(output, &shell->compositor->output_list, link) {
		if (on)
			weston_output_power_on(output);
		else
			weston_output_power_off(output);
	}
	swallow_touch(shell, !on);
	if (on)
		weston_compositor_schedule_repaint(shell->compositor);
	report_screen(on);

	weston_log("tantraos-shell: screen %s\n", on ? "on" : "off");
}

static void
screen_off(struct kiosk_shell *shell)
{
	bool was_locked = shell->tantraos_locked;

	tantraos_shell_lock(shell);
	/* already locked: tell the home screen again, so it goes back to the
	 * clock (closing the PIN pad or the power menu), as a phone does */
	if (was_locked)
		tantraos_shell_send_lock_state(shell);
	screen_set(shell, false);
}

/* ---------- triggers ---------- */

static void
lock_key_binding(struct weston_keyboard *keyboard, const struct timespec *time,
		 uint32_t key, void *data)
{
	tantraos_shell_lock(data);
}

/* The power key, as on a phone: a press turns the screen on; with the screen
 * on, a short press turns it off and locks, and holding it for
 * POWER_LONG_PRESS_MS asks the home screen for the power menu. While the key
 * is down a keyboard grab waits for its release (Weston's own binding grab
 * would swallow the release where we cannot see it). */
#define POWER_LONG_PRESS_MS 600

static void
volume_grab_end(struct kiosk_shell *shell);

static void
power_grab_end(struct kiosk_shell *shell)
{
	if (shell->tantraos_power_grab.keyboard)
		weston_keyboard_end_grab(shell->tantraos_power_grab.keyboard);
	shell->tantraos_power_grab.keyboard = NULL;
	if (shell->tantraos_power_timer) {
		wl_event_source_remove(shell->tantraos_power_timer);
		shell->tantraos_power_timer = NULL;
	}
}

static int
power_long_press(void *data)
{
	struct kiosk_shell *shell = data;

	wl_event_source_remove(shell->tantraos_power_timer);
	shell->tantraos_power_timer = NULL;
	/* read by make test */
	weston_log("tantraos-shell: power menu\n");
	tantraos_shell_send_power_menu(shell);
	return 0;
}

static void
power_grab_key(struct weston_keyboard_grab *grab, const struct timespec *time,
	       uint32_t key, uint32_t state)
{
	struct kiosk_shell *shell =
		container_of(grab, struct kiosk_shell, tantraos_power_grab);
	bool short_press;

	/* other keys are ignored while power is held */
	if (key != KEY_POWER || state != WL_KEYBOARD_KEY_STATE_RELEASED)
		return;
	short_press = shell->tantraos_power_timer != NULL;
	power_grab_end(shell);
	if (short_press)
		screen_off(shell);
}

static void
power_grab_modifiers(struct weston_keyboard_grab *grab, uint32_t serial,
		     uint32_t mods_depressed, uint32_t mods_latched,
		     uint32_t mods_locked, uint32_t group)
{
}

static void
power_grab_cancel(struct weston_keyboard_grab *grab)
{
	struct kiosk_shell *shell =
		container_of(grab, struct kiosk_shell, tantraos_power_grab);

	power_grab_end(shell);
}

static const struct weston_keyboard_grab_interface power_grab_interface = {
	power_grab_key,
	power_grab_modifiers,
	power_grab_cancel,
};

static void
power_key_binding(struct weston_keyboard *keyboard, const struct timespec *time,
		  uint32_t key, void *data)
{
	struct kiosk_shell *shell = data;
	struct wl_event_loop *loop;

	if (shell->tantraos_screen_off) {
		screen_set(shell, true);
		return;
	}
	if (shell->tantraos_power_grab.keyboard)
		return; /* already held (key repeat) */
	volume_grab_end(shell);
	loop = wl_display_get_event_loop(shell->compositor->wl_display);
	shell->tantraos_power_timer = wl_event_loop_add_timer(loop, power_long_press, shell);
	if (!shell->tantraos_power_timer) {
		screen_off(shell);
		return;
	}
	wl_event_source_timer_update(shell->tantraos_power_timer, POWER_LONG_PRESS_MS);
	shell->tantraos_power_grab.interface = &power_grab_interface;
	weston_keyboard_start_grab(keyboard, &shell->tantraos_power_grab);
}

/* The volume keys: one step at once, then more while the key is held. They
 * work with the screen off too, for music, and leave it off. The grab waits
 * for the release, as for the power key: libinput does not repeat keys. */
#define VOLUME_REPEAT_DELAY_MS 500
#define VOLUME_REPEAT_MS 120

static void
volume_grab_end(struct kiosk_shell *shell)
{
	if (shell->tantraos_volume_grab.keyboard)
		weston_keyboard_end_grab(shell->tantraos_volume_grab.keyboard);
	shell->tantraos_volume_grab.keyboard = NULL;
	if (shell->tantraos_volume_timer) {
		wl_event_source_remove(shell->tantraos_volume_timer);
		shell->tantraos_volume_timer = NULL;
	}
}

static void
volume_step(struct kiosk_shell *shell)
{
	tantraos_shell_send_volume_key(shell, shell->tantraos_volume_key == KEY_VOLUMEUP ? 1 : -1);
}

static int
volume_repeat(void *data)
{
	struct kiosk_shell *shell = data;

	volume_step(shell);
	wl_event_source_timer_update(shell->tantraos_volume_timer, VOLUME_REPEAT_MS);
	return 0;
}

static void
volume_grab_key(struct weston_keyboard_grab *grab, const struct timespec *time,
		uint32_t key, uint32_t state)
{
	struct kiosk_shell *shell =
		container_of(grab, struct kiosk_shell, tantraos_volume_grab);

	if (key == shell->tantraos_volume_key && state == WL_KEYBOARD_KEY_STATE_RELEASED)
		volume_grab_end(shell);
}

static void
volume_grab_cancel(struct weston_keyboard_grab *grab)
{
	struct kiosk_shell *shell =
		container_of(grab, struct kiosk_shell, tantraos_volume_grab);

	volume_grab_end(shell);
}

static const struct weston_keyboard_grab_interface volume_grab_interface = {
	volume_grab_key,
	power_grab_modifiers,
	volume_grab_cancel,
};

static void
volume_key_binding(struct weston_keyboard *keyboard, const struct timespec *time,
		   uint32_t key, void *data)
{
	struct kiosk_shell *shell = data;
	struct wl_event_loop *loop;

	if (shell->tantraos_power_grab.keyboard)
		return;
	if (shell->tantraos_volume_grab.keyboard) { /* the other key, or power, took over */
		if (shell->tantraos_volume_key == key)
			return;
		volume_grab_end(shell);
	}
	shell->tantraos_volume_key = key;
	volume_step(shell);
	loop = wl_display_get_event_loop(shell->compositor->wl_display);
	shell->tantraos_volume_timer = wl_event_loop_add_timer(loop, volume_repeat, shell);
	if (!shell->tantraos_volume_timer)
		return;
	wl_event_source_timer_update(shell->tantraos_volume_timer, VOLUME_REPEAT_DELAY_MS);
	shell->tantraos_volume_grab.interface = &volume_grab_interface;
	weston_keyboard_start_grab(keyboard, &shell->tantraos_volume_grab);
}

static void
idle_handler(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_idle_listener);

	screen_off(shell);
}

static int
curtain_get_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "tantraos lock curtain");
}

void
tantraos_shell_lock_init(struct kiosk_shell *shell)
{
	struct weston_compositor *ec = shell->compositor;
	struct weston_curtain_params params = {
		.get_label = curtain_get_label,
		.r = 0.0, .g = 0.0, .b = 0.0, .a = 1.0,
		.pos = { .c = { .x = 0, .y = 0 } },
		.width = CURTAIN_SIZE, .height = CURTAIN_SIZE,
		.capture_input = true,
	};

	weston_layer_init(&shell->tantraos_lock_layer, ec);
	weston_layer_set_position(&shell->tantraos_lock_layer, WESTON_LAYER_POSITION_LOCK);
	shell->tantraos_lock_curtain = weston_shell_utils_curtain_create(ec, &params);
	if (shell->tantraos_lock_curtain)
		weston_surface_set_role(shell->tantraos_lock_curtain->view->surface,
					"tantraos-lock-curtain", NULL, 0);

	shell->tantraos_idle_listener.notify = idle_handler;
	wl_signal_add(&ec->idle_signal, &shell->tantraos_idle_listener);

	weston_compositor_add_key_binding(ec, KEY_POWER, 0, power_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_VOLUMEUP, 0, volume_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_VOLUMEDOWN, 0, volume_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_SCREENLOCK, 0, lock_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_L, MODIFIER_SUPER, lock_key_binding, shell);

	/* a phone starts locked, with the screen on */
	report_screen(true);
	tantraos_shell_lock(shell);
}

void
tantraos_shell_lock_fini(struct kiosk_shell *shell)
{
	wl_list_remove(&shell->tantraos_idle_listener.link);
	power_grab_end(shell);
	volume_grab_end(shell);
	swallow_touch(shell, false);
	if (shell->tantraos_lock_curtain)
		weston_shell_utils_curtain_destroy(shell->tantraos_lock_curtain);
	shell->tantraos_lock_curtain = NULL;
}
