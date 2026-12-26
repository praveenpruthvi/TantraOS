/*
 * Copyright © 2026 TantraOS contributors
 * SPDX-License-Identifier: MIT
 *
 * TantraOS additions to the kiosk shell: getting home and to the app switcher.
 *
 *  - Swipe up from the bottom edge of the screen (touch or mouse drag) and
 *    let go: home. Swipe up and hold still for HOLD_MS: app switcher.
 *  - Gesture navigation (no navigation bar shown): swipe in from the left or
 *    right edge: back (tantraos_shell_back(), which asks the home screen).
 *  - The Home key (KEY_HOMEPAGE, the hardware home button on many phones)
 *    and Super+H: home.
 *  - The Recent apps key (KEY_APPSELECT), Alt+Tab and Super+Tab: app switcher.
 *
 * The home screen is the toplevel whose app_id is "tantraos-home". Going home
 * makes its surface tree the active one and activates it, which moves the app
 * that was in front to the inactive (hidden) layer; the app keeps running.
 * The switcher is drawn by the home screen: the shell brings it to the front
 * and sends it show_switcher (tantraos-shell-protocol.c).
 *
 * Edge gesture: a press that starts in the bottom EDGE_FRACTION of an output
 * is taken by a grab. Once it travels up SWIPE_FRACTION of the output height,
 * the gesture is ours and the app does not see the rest (touch: it gets a
 * cancel). If it never gets that far, the events are passed on to the app, so
 * taps near the bottom still work. The side edges work the same way, with
 * SIDE_FRACTION of the width and BACK_FRACTION of inward travel.
 */

#include "config.h"

#include <linux/input.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <libweston/libweston.h>
#include <libweston/desktop.h>

#include "kiosk-shell.h"
#include "shared/helpers.h"

#define EDGE_FRACTION 0.03   /* gesture starts in the bottom 3% of the screen */
#define SWIPE_FRACTION 0.10  /* and must travel up 10% of the screen height */
#define HOLD_MS 300          /* still for this long after the swipe: switcher */
#define HOLD_SLOP_FRACTION 0.01 /* moving less than 1% of the height is "still" */
#define SIDE_FRACTION 0.04   /* back gesture starts in the outer 4% of the width */
#define BACK_FRACTION 0.10   /* and must travel inwards 10% of the width */

enum edge { EDGE_BOTTOM, EDGE_LEFT, EDGE_RIGHT };

/* ---------- going home ---------- */

static struct kiosk_shell_surface *
find_home(struct kiosk_shell *shell)
{
	struct weston_layer *layers[] = { &shell->normal_layer, &shell->inactive_layer };
	struct weston_view *view;

	for (size_t i = 0; i < ARRAY_LENGTH(layers); i++) {
		wl_list_for_each(view, &layers[i]->view_list.link, layer_link.link) {
			struct kiosk_shell_surface *shsurf = get_kiosk_shell_surface(view->surface);
			const char *app_id;

			if (!shsurf)
				continue;
			app_id = weston_desktop_surface_get_app_id(shsurf->desktop_surface);
			if (app_id && strcmp(app_id, TANTRAOS_HOME_APP_ID) == 0)
				return shsurf;
		}
	}
	return NULL;
}

void
tantraos_shell_go_home(struct kiosk_shell *shell, struct weston_seat *seat)
{
	struct kiosk_shell_surface *home = find_home(shell);
	struct kiosk_shell_seat *kseat;

	if (!home || !seat)
		return;
	kseat = get_kiosk_shell_seat(seat);
	if (!kseat)
		return;
	kiosk_shell_surface_bring_to_front(home, kseat);
	weston_compositor_schedule_repaint(shell->compositor);
}

/* The user asked for home: show it and close the switcher if it is open. */
static void
go_home(struct kiosk_shell *shell, struct weston_seat *seat)
{
	if (tantraos_shell_is_locked(shell))
		return;
	tantraos_shell_go_home(shell, seat);
	tantraos_shell_send_home(shell);
}

static void
show_switcher(struct kiosk_shell *shell, struct weston_seat *seat)
{
	if (tantraos_shell_is_locked(shell))
		return;
	tantraos_shell_go_home(shell, seat);
	tantraos_shell_send_show_switcher(shell);
}

static void
home_key_binding(struct weston_keyboard *keyboard, const struct timespec *time,
		 uint32_t key, void *data)
{
	go_home(data, keyboard->seat);
}

static void
switcher_key_binding(struct weston_keyboard *keyboard, const struct timespec *time,
		     uint32_t key, void *data)
{
	show_switcher(data, keyboard->seat);
}

/* ---------- edge gesture helpers ---------- */

/* Output under pos, if pos is in one of its edge strips, and which one. The
 * side edges go back only in gesture navigation (no navigation bar). */
static struct weston_output *
edge_output(struct kiosk_shell *shell, struct weston_coord_global pos, enum edge *edge)
{
	struct weston_output *output;

	wl_list_for_each(output, &shell->compositor->output_list, link) {
		double bottom = output->pos.c.y + output->height;
		double side = output->width * SIDE_FRACTION;

		if (!weston_output_contains_coord(output, pos))
			continue;
		if (pos.c.y >= bottom - output->height * EDGE_FRACTION) {
			*edge = EDGE_BOTTOM;
			return output;
		}
		if (shell->tantraos_nav_height > 0)
			return NULL;
		if (pos.c.x < output->pos.c.x + side) {
			*edge = EDGE_LEFT;
			return output;
		}
		if (pos.c.x >= output->pos.c.x + output->width - side) {
			*edge = EDGE_RIGHT;
			return output;
		}
		return NULL;
	}
	return NULL;
}

struct edge_grab {
	struct kiosk_shell *shell;
	struct weston_seat *seat;
	struct weston_pointer_grab pointer_grab;
	struct weston_touch_grab touch_grab;
	enum edge edge;
	double start_x, start_y;
	double threshold;          /* pixels of upward travel that make it a swipe */
	double back_threshold;     /* pixels of inward travel from a side edge */
	double hold_slop;          /* pixels of movement that still count as holding */
	double hold_y;             /* position when the hold timer was last started */
	bool armed;                /* travelled far enough: the gesture is ours */
	bool switcher_shown;       /* held still long enough: switcher is up */
	struct wl_event_source *hold_timer;
	int touch_id;
	uint32_t button;
	struct timespec press_time;
};

static struct edge_grab *
edge_grab_create(struct kiosk_shell *shell, struct weston_seat *seat,
		 struct weston_output *output, enum edge edge, struct weston_coord_global pos)
{
	struct edge_grab *eg = zalloc(sizeof *eg);

	if (!eg)
		return NULL;
	eg->shell = shell;
	eg->seat = seat;
	eg->edge = edge;
	eg->start_x = pos.c.x;
	eg->start_y = pos.c.y;
	eg->threshold = output->height * SWIPE_FRACTION;
	eg->back_threshold = output->width * BACK_FRACTION;
	eg->hold_slop = output->height * HOLD_SLOP_FRACTION;
	return eg;
}

static int
hold_timer_fired(void *data)
{
	struct edge_grab *eg = data;

	if (eg->armed && !eg->switcher_shown) {
		eg->switcher_shown = true;
		show_switcher(eg->shell, eg->seat);
	}
	return 0;
}

static void
hold_timer_restart(struct edge_grab *eg, double y)
{
	eg->hold_y = y;
	if (!eg->hold_timer) {
		struct wl_event_loop *loop =
			wl_display_get_event_loop(eg->shell->compositor->wl_display);

		eg->hold_timer = wl_event_loop_add_timer(loop, hold_timer_fired, eg);
		if (!eg->hold_timer)
			return;
	}
	wl_event_source_timer_update(eg->hold_timer, HOLD_MS);
}

/* Feed a new position; returns true once the gesture is ours. */
static bool
edge_grab_update(struct edge_grab *eg, struct weston_coord_global pos)
{
	double y = pos.c.y;

	if (eg->edge != EDGE_BOTTOM) {
		double inward = eg->edge == EDGE_LEFT ? pos.c.x - eg->start_x
						      : eg->start_x - pos.c.x;

		if (inward >= eg->back_threshold)
			eg->armed = true;
		return eg->armed;
	}
	if (eg->switcher_shown)
		return true;
	if (!eg->armed) {
		if (eg->start_y - y < eg->threshold)
			return false;
		eg->armed = true;
		hold_timer_restart(eg, y);
		return true;
	}
	if (fabs(y - eg->hold_y) > eg->hold_slop)
		hold_timer_restart(eg, y);
	return true;
}

/* Finger or button released: a side swipe goes back, a bottom swipe that was
 * not held goes home. */
static void
edge_grab_finish(struct edge_grab *eg)
{
	if (eg->hold_timer) {
		wl_event_source_remove(eg->hold_timer);
		eg->hold_timer = NULL;
	}
	if (eg->armed && eg->edge != EDGE_BOTTOM)
		tantraos_shell_back(eg->shell);
	else if (eg->armed && !eg->switcher_shown)
		go_home(eg->shell, eg->seat);
}

/* ---------- pointer (mouse / emulator tablet) ---------- */

static void
pointer_grab_focus(struct weston_pointer_grab *grab)
{
}

static void
pointer_grab_motion(struct weston_pointer_grab *grab, const struct timespec *time,
		    struct weston_pointer_motion_event *event)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, pointer_grab);

	weston_pointer_move(grab->pointer, event);
	edge_grab_update(eg, grab->pointer->pos);
}

static void
pointer_grab_end(struct edge_grab *eg)
{
	if (eg->hold_timer)
		wl_event_source_remove(eg->hold_timer);
	weston_pointer_end_grab(eg->pointer_grab.pointer);
	free(eg);
}

static void
pointer_grab_button(struct weston_pointer_grab *grab, const struct timespec *time,
		    uint32_t button, uint32_t state)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, pointer_grab);
	struct weston_pointer *pointer = grab->pointer;

	if (state != WL_POINTER_BUTTON_STATE_RELEASED || pointer->button_count != 0)
		return;

	if (!eg->armed && pointer->focus) {
		/* Not a swipe: a click or short drag near the edge. Deliver it as
		 * it happened: pressed where it started, released where it ended,
		 * so a drag is not mistaken for a tap at the end point. */
		struct weston_pointer_motion_event ev = { .mask = WESTON_POINTER_MOTION_ABS };
		struct weston_coord_global end = pointer->pos;

		ev.abs.c = weston_coord(eg->start_x, eg->start_y);
		weston_pointer_send_motion(pointer, &eg->press_time, &ev);
		weston_pointer_send_button(pointer, &eg->press_time, eg->button,
					   WL_POINTER_BUTTON_STATE_PRESSED);
		weston_pointer_send_frame(pointer);
		ev.abs = end;
		weston_pointer_send_motion(pointer, time, &ev);
		weston_pointer_send_button(pointer, time, button,
					   WL_POINTER_BUTTON_STATE_RELEASED);
		weston_pointer_send_frame(pointer);
	}
	edge_grab_finish(eg);
	pointer_grab_end(eg);
}

static void
pointer_grab_axis(struct weston_pointer_grab *grab, const struct timespec *time,
		  struct weston_pointer_axis_event *event)
{
}

static void
pointer_grab_axis_source(struct weston_pointer_grab *grab, uint32_t source)
{
}

static void
pointer_grab_frame(struct weston_pointer_grab *grab)
{
}

static void
pointer_grab_cancel(struct weston_pointer_grab *grab)
{
	pointer_grab_end(container_of(grab, struct edge_grab, pointer_grab));
}

static const struct weston_pointer_grab_interface pointer_edge_grab_interface = {
	pointer_grab_focus,
	pointer_grab_motion,
	pointer_grab_button,
	pointer_grab_axis,
	pointer_grab_axis_source,
	pointer_grab_frame,
	pointer_grab_cancel,
};

static void
edge_button_binding(struct weston_pointer *pointer, const struct timespec *time,
		    uint32_t button, void *data)
{
	struct kiosk_shell *shell = data;
	struct weston_output *output;
	struct edge_grab *eg;
	enum edge edge;

	/* Bindings run before the grab sees the press, so the grab started here
	 * receives this press and the app does not. */
	if (pointer->grab != &pointer->default_grab || tantraos_shell_is_locked(shell))
		return;
	output = edge_output(shell, pointer->pos, &edge);
	if (!output)
		return;

	eg = edge_grab_create(shell, pointer->seat, output, edge, pointer->pos);
	if (!eg)
		return;
	eg->button = button;
	eg->press_time = *time;
	eg->pointer_grab.interface = &pointer_edge_grab_interface;
	weston_pointer_start_grab(pointer, &eg->pointer_grab);
}

/* ---------- touch ---------- */

static void
touch_send_cancel(struct weston_touch *touch)
{
	struct wl_resource *resource;

	/* every client resource of the focused surface (empty list: nothing sent) */
	wl_resource_for_each(resource, &touch->focus_resource_list)
		wl_touch_send_cancel(resource);
}

static void
touch_grab_down(struct weston_touch_grab *grab, const struct timespec *time,
		int touch_id, struct weston_coord_global c)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, touch_grab);

	if (!eg->armed)
		weston_touch_send_down(grab->touch, time, touch_id, c);
}

static void
touch_grab_end(struct edge_grab *eg)
{
	if (eg->hold_timer)
		wl_event_source_remove(eg->hold_timer);
	weston_touch_end_grab(eg->touch_grab.touch);
	free(eg);
}

static void
touch_grab_up(struct weston_touch_grab *grab, const struct timespec *time, int touch_id)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, touch_grab);

	if (!eg->armed)
		weston_touch_send_up(grab->touch, time, touch_id);
	if (grab->touch->num_tp == 0) {
		edge_grab_finish(eg);
		touch_grab_end(eg);
	}
}

static void
touch_grab_motion(struct weston_touch_grab *grab, const struct timespec *time,
		  int touch_id, struct weston_coord_global c)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, touch_grab);

	if (eg->armed) {
		if (touch_id == eg->touch_id)
			edge_grab_update(eg, c);
		return;
	}
	if (touch_id == eg->touch_id && edge_grab_update(eg, c)) {
		/* The app already saw the touch go down; tell it the touch is gone. */
		touch_send_cancel(grab->touch);
		return;
	}
	weston_touch_send_motion(grab->touch, time, touch_id, c);
}

static void
touch_grab_frame(struct weston_touch_grab *grab)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, touch_grab);

	if (!eg->armed)
		weston_touch_send_frame(grab->touch);
}

static void
touch_grab_cancel(struct weston_touch_grab *grab)
{
	touch_grab_end(container_of(grab, struct edge_grab, touch_grab));
}

static const struct weston_touch_grab_interface touch_edge_grab_interface = {
	touch_grab_down,
	touch_grab_up,
	touch_grab_motion,
	touch_grab_frame,
	touch_grab_cancel,
};

static void
edge_touch_binding(struct weston_touch *touch, const struct timespec *time, void *data)
{
	struct kiosk_shell *shell = data;
	struct weston_output *output;
	struct edge_grab *eg;
	enum edge edge;

	/* Runs for the first finger only. The app has already been sent this
	 * touch-down; later events go through the grab, which forwards them
	 * unless the swipe triggers. */
	if (touch->grab != &touch->default_grab || tantraos_shell_is_locked(shell))
		return;
	output = edge_output(shell, touch->grab_pos, &edge);
	if (!output)
		return;

	eg = edge_grab_create(shell, touch->seat, output, edge, touch->grab_pos);
	if (!eg)
		return;
	eg->touch_id = touch->grab_touch_id;
	eg->touch_grab.interface = &touch_edge_grab_interface;
	weston_touch_start_grab(touch, &eg->touch_grab);
}

/* ---------- setup ---------- */

void
tantraos_shell_add_home_bindings(struct kiosk_shell *shell)
{
	struct weston_compositor *ec = shell->compositor;

	weston_compositor_add_key_binding(ec, KEY_HOMEPAGE, 0, home_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_H, MODIFIER_SUPER, home_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_APPSELECT, 0, switcher_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_TAB, MODIFIER_ALT, switcher_key_binding, shell);
	weston_compositor_add_key_binding(ec, KEY_TAB, MODIFIER_SUPER, switcher_key_binding, shell);
	weston_compositor_add_button_binding(ec, BTN_LEFT, 0, edge_button_binding, shell);
	weston_compositor_add_touch_binding(ec, 0, edge_touch_binding, shell);
}
