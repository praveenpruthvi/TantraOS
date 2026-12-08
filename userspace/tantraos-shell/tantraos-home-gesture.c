/*
 * Copyright © 2026 TantraOS contributors
 * SPDX-License-Identifier: MIT
 *
 * TantraOS additions to the kiosk shell: getting back to the home screen.
 *
 *  - Swipe up from the bottom edge of the screen (touch or mouse drag).
 *  - The Home key (KEY_HOMEPAGE, the hardware home button on many phones).
 *  - Super+H (keyboard, e.g. in the emulator).
 *
 * The home screen is the toplevel whose app_id is "tantraos-home". Going home
 * makes its surface tree the active one and activates it, which moves the app
 * that was in front to the inactive (hidden) layer; the app keeps running.
 *
 * Edge gesture: a press that starts in the bottom EDGE_FRACTION of an output
 * is taken by a grab. If it travels up SWIPE_FRACTION of the output height, we
 * go home and the app never sees the gesture (touch: it gets a cancel). If not,
 * the events are passed on to the app, so taps near the bottom still work.
 */

#include "config.h"

#include <linux/input.h>
#include <stdlib.h>
#include <string.h>

#include <libweston/libweston.h>
#include <libweston/desktop.h>

#include "kiosk-shell.h"
#include "shared/helpers.h"

#define HOME_APP_ID "tantraos-home"
#define EDGE_FRACTION 0.03   /* gesture starts in the bottom 3% of the screen */
#define SWIPE_FRACTION 0.10  /* and must travel up 10% of the screen height */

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
			if (app_id && strcmp(app_id, HOME_APP_ID) == 0)
				return shsurf;
		}
	}
	return NULL;
}

static void
go_home(struct kiosk_shell *shell, struct weston_seat *seat)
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

static void
home_key_binding(struct weston_keyboard *keyboard, const struct timespec *time,
		 uint32_t key, void *data)
{
	go_home(data, keyboard->seat);
}

/* ---------- edge gesture helpers ---------- */

/* Output under pos, and whether pos is in its bottom edge strip. */
static struct weston_output *
edge_output(struct kiosk_shell *shell, struct weston_coord_global pos)
{
	struct weston_output *output;

	wl_list_for_each(output, &shell->compositor->output_list, link) {
		double bottom = output->pos.c.y + output->height;

		if (!weston_output_contains_coord(output, pos))
			continue;
		if (pos.c.y >= bottom - output->height * EDGE_FRACTION)
			return output;
		return NULL;
	}
	return NULL;
}

struct edge_grab {
	struct kiosk_shell *shell;
	struct weston_pointer_grab pointer_grab;
	struct weston_touch_grab touch_grab;
	double start_y;
	double threshold;          /* pixels of upward travel that trigger home */
	bool fired;
	int touch_id;
	uint32_t button;
	struct timespec press_time;
};

static bool
edge_grab_check(struct edge_grab *eg, double y, struct weston_seat *seat)
{
	if (!eg->fired && eg->start_y - y >= eg->threshold) {
		eg->fired = true;
		go_home(eg->shell, seat);
	}
	return eg->fired;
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
	edge_grab_check(eg, grab->pointer->pos.c.y, grab->pointer->seat);
}

static void
pointer_grab_end(struct edge_grab *eg)
{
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

	if (!eg->fired && pointer->focus) {
		/* Not a swipe: it was a click near the bottom edge. Deliver it. */
		weston_pointer_send_button(pointer, &eg->press_time, eg->button,
					   WL_POINTER_BUTTON_STATE_PRESSED);
		weston_pointer_send_button(pointer, time, button,
					   WL_POINTER_BUTTON_STATE_RELEASED);
		weston_pointer_send_frame(pointer);
	}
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

	/* Bindings run before the grab sees the press, so the grab started here
	 * receives this press and the app does not. */
	if (pointer->grab != &pointer->default_grab)
		return;
	output = edge_output(shell, pointer->pos);
	if (!output)
		return;

	eg = zalloc(sizeof *eg);
	if (!eg)
		return;
	eg->shell = shell;
	eg->start_y = pointer->pos.c.y;
	eg->threshold = output->height * SWIPE_FRACTION;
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

	if (!eg->fired)
		weston_touch_send_down(grab->touch, time, touch_id, c);
}

static void
touch_grab_end(struct edge_grab *eg)
{
	weston_touch_end_grab(eg->touch_grab.touch);
	free(eg);
}

static void
touch_grab_up(struct weston_touch_grab *grab, const struct timespec *time, int touch_id)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, touch_grab);

	if (!eg->fired)
		weston_touch_send_up(grab->touch, time, touch_id);
	if (grab->touch->num_tp == 0)
		touch_grab_end(eg);
}

static void
touch_grab_motion(struct weston_touch_grab *grab, const struct timespec *time,
		  int touch_id, struct weston_coord_global c)
{
	struct edge_grab *eg = container_of(grab, struct edge_grab, touch_grab);

	if (eg->fired)
		return;
	if (touch_id == eg->touch_id && edge_grab_check(eg, c.c.y, grab->touch->seat)) {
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

	if (!eg->fired)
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

	/* Runs for the first finger only. The app has already been sent this
	 * touch-down; later events go through the grab, which forwards them
	 * unless the swipe triggers. */
	if (touch->grab != &touch->default_grab)
		return;
	output = edge_output(shell, touch->grab_pos);
	if (!output)
		return;

	eg = zalloc(sizeof *eg);
	if (!eg)
		return;
	eg->shell = shell;
	eg->start_y = touch->grab_pos.c.y;
	eg->threshold = output->height * SWIPE_FRACTION;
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
	weston_compositor_add_button_binding(ec, BTN_LEFT, 0, edge_button_binding, shell);
	weston_compositor_add_touch_binding(ec, 0, edge_touch_binding, shell);
}
