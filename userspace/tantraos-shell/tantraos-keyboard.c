/*
 * Copyright © 2026 TantraOS contributors
 * SPDX-License-Identifier: MIT
 *
 * On-screen keyboard support. The keyboard itself is drawn by the home screen
 * (tantraos-home); the shell:
 *
 *  - implements zwp_text_input_manager_v3, the text input protocol GTK 4
 *    uses. When the focused app enables text input (a text field got focus,
 *    or the user tapped it) the home screen is told to show the keyboard
 *    (keyboard_wanted), and text typed on it is committed to the app;
 *  - gives the home screen's keyboard surface its place at the bottom of the
 *    screen, and makes apps end above it;
 *  - types keys for the keyboard (Backspace, Enter, arrows, Ctrl+C...) as if
 *    they came from a hardware keyboard, so apps without text input, such as
 *    the terminal, can be used too.
 *
 * Weston's own text-backend only speaks text-input v1, which GTK 4 does not
 * use, and needs a separate input method client.
 */

#include "config.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <linux/input.h>

#include <libweston/libweston.h>
#include <libweston/desktop.h>

#include "kiosk-shell.h"
#include "shared/helpers.h"
#include "libweston/backend.h"
#include "tantraos-shell-v1-server-protocol.h"
#include "text-input-unstable-v3-server-protocol.h"

/* ---------- text-input-v3 ---------- */

struct text_input {
	struct wl_resource *resource;
	struct kiosk_shell *shell;
	struct weston_seat *seat;		/* NULL once the seat is gone */
	struct wl_list link;			/* kiosk_shell::tantraos_text_inputs */
	struct weston_surface *entered;		/* surface sent with enter, or NULL */
	struct wl_listener entered_destroy;
	bool enabled;
	uint32_t purpose;
	bool pending_enable, pending_disable;
	uint32_t pending_purpose;
	uint32_t commits;			/* commit requests: the serial for done */
};

/* Watches a seat's keyboard focus: text inputs follow it. */
struct kbd_seat {
	struct kiosk_shell *shell;
	struct weston_seat *seat;
	struct weston_keyboard *keyboard;	/* watched keyboard, or NULL */
	struct wl_listener focus_listener;
	struct wl_listener caps_listener;
	struct wl_listener destroy_listener;
	struct wl_list link;			/* kiosk_shell::tantraos_kbd_seats */
};

static struct weston_surface *
seat_focus(struct weston_seat *seat)
{
	struct weston_keyboard *keyboard = seat ? weston_seat_get_keyboard(seat) : NULL;

	return keyboard ? keyboard->focus : NULL;
}

/* The text input that typed text goes to: enabled, on the focused surface. */
static struct text_input *
active_text_input(struct kiosk_shell *shell)
{
	struct text_input *ti;

	if (shell->tantraos_locked)
		return NULL;
	wl_list_for_each(ti, &shell->tantraos_text_inputs, link) {
		if (ti->enabled && ti->entered && ti->entered == seat_focus(ti->seat))
			return ti;
	}
	return NULL;
}

void
tantraos_shell_send_keyboard_wanted(struct kiosk_shell *shell, struct wl_resource *resource)
{
	tantraos_shell_v1_send_keyboard_wanted(resource, shell->tantraos_kbd_wanted ? 1 : 0,
					       shell->tantraos_kbd_purpose);
}

/* Tell the home screen whether the keyboard is wanted: when that changes,
 * or always with force (an app enabled text input again). */
static void
update_wanted(struct kiosk_shell *shell, bool force)
{
	struct text_input *ti = active_text_input(shell);
	bool wanted = ti != NULL;
	uint32_t purpose = ti ? ti->purpose : 0;
	struct wl_resource *resource;

	if (!force && wanted == shell->tantraos_kbd_wanted &&
	    purpose == shell->tantraos_kbd_purpose)
		return;
	shell->tantraos_kbd_wanted = wanted;
	shell->tantraos_kbd_purpose = purpose;
	/* read by make test */
	weston_log("tantraos-shell: keyboard wanted=%d purpose=%u\n", wanted, purpose);
	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_send_keyboard_wanted(shell, resource);
}

static void
ti_leave(struct text_input *ti)
{
	if (!ti->entered)
		return;
	zwp_text_input_v3_send_leave(ti->resource, ti->entered->resource);
	wl_list_remove(&ti->entered_destroy.link);
	ti->entered = NULL;
	ti->enabled = false;
}

static void
ti_entered_destroyed(struct wl_listener *listener, void *data)
{
	struct text_input *ti = container_of(listener, struct text_input, entered_destroy);

	/* the client knows its surface is gone: no leave */
	wl_list_remove(&ti->entered_destroy.link);
	ti->entered = NULL;
	ti->enabled = false;
}

static void
ti_enter(struct text_input *ti, struct weston_surface *surface)
{
	if (ti->entered == surface)
		return;
	ti_leave(ti);
	zwp_text_input_v3_send_enter(ti->resource, surface->resource);
	ti->entered = surface;
	ti->entered_destroy.notify = ti_entered_destroyed;
	wl_signal_add(&surface->destroy_signal, &ti->entered_destroy);
}

/* Enter the text input if its client has the seat's keyboard focus. */
static void
ti_follow_focus(struct text_input *ti)
{
	struct weston_surface *focus = seat_focus(ti->seat);

	if (focus && focus->resource &&
	    wl_resource_get_client(focus->resource) == wl_resource_get_client(ti->resource))
		ti_enter(ti, focus);
	else
		ti_leave(ti);
}

static void
ti_destroy_request(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
ti_enable(struct wl_client *client, struct wl_resource *resource)
{
	struct text_input *ti = wl_resource_get_user_data(resource);

	/* enable resets the state; requests after it in the same commit apply */
	ti->pending_enable = true;
	ti->pending_disable = false;
	ti->pending_purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL;
}

static void
ti_disable(struct wl_client *client, struct wl_resource *resource)
{
	struct text_input *ti = wl_resource_get_user_data(resource);

	ti->pending_disable = true;
	ti->pending_enable = false;
}

static void
ti_set_surrounding_text(struct wl_client *client, struct wl_resource *resource,
			const char *text, int32_t cursor, int32_t anchor)
{
	/* not used: the keyboard has no word prediction yet */
}

static void
ti_set_text_change_cause(struct wl_client *client, struct wl_resource *resource,
			 uint32_t cause)
{
}

static void
ti_set_content_type(struct wl_client *client, struct wl_resource *resource,
		    uint32_t hint, uint32_t purpose)
{
	struct text_input *ti = wl_resource_get_user_data(resource);

	ti->pending_purpose = purpose;
}

static void
ti_set_cursor_rectangle(struct wl_client *client, struct wl_resource *resource,
			int32_t x, int32_t y, int32_t width, int32_t height)
{
}

static void
ti_commit(struct wl_client *client, struct wl_resource *resource)
{
	struct text_input *ti = wl_resource_get_user_data(resource);
	bool shown = false;

	ti->commits++;
	if (ti->pending_enable && ti->entered) {
		ti->enabled = true;
		shown = true;
	} else if (ti->pending_disable) {
		ti->enabled = false;
	}
	ti->purpose = ti->pending_purpose;
	ti->pending_enable = ti->pending_disable = false;
	update_wanted(ti->shell, shown && active_text_input(ti->shell) == ti);
}

static const struct zwp_text_input_v3_interface text_input_implementation = {
	.destroy = ti_destroy_request,
	.enable = ti_enable,
	.disable = ti_disable,
	.set_surrounding_text = ti_set_surrounding_text,
	.set_text_change_cause = ti_set_text_change_cause,
	.set_content_type = ti_set_content_type,
	.set_cursor_rectangle = ti_set_cursor_rectangle,
	.commit = ti_commit,
};

static void
ti_resource_destroyed(struct wl_resource *resource)
{
	struct text_input *ti = wl_resource_get_user_data(resource);
	struct kiosk_shell *shell = ti->shell;

	if (ti->entered)
		wl_list_remove(&ti->entered_destroy.link);
	wl_list_remove(&ti->link);
	free(ti);
	update_wanted(shell, false);
}

static void
manager_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
manager_get_text_input(struct wl_client *client, struct wl_resource *resource,
		       uint32_t id, struct wl_resource *seat_resource)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);
	struct text_input *ti = zalloc(sizeof *ti);

	if (!ti) {
		wl_client_post_no_memory(client);
		return;
	}
	ti->resource = wl_resource_create(client, &zwp_text_input_v3_interface,
					  wl_resource_get_version(resource), id);
	if (!ti->resource) {
		free(ti);
		wl_client_post_no_memory(client);
		return;
	}
	ti->shell = shell;
	ti->seat = wl_resource_get_user_data(seat_resource); /* NULL: inert seat */
	wl_resource_set_implementation(ti->resource, &text_input_implementation, ti,
				       ti_resource_destroyed);
	wl_list_insert(&shell->tantraos_text_inputs, &ti->link);
	ti_follow_focus(ti);
}

static const struct zwp_text_input_manager_v3_interface manager_implementation = {
	.destroy = manager_destroy,
	.get_text_input = manager_get_text_input,
};

static void
bind_manager(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource =
		wl_resource_create(client, &zwp_text_input_manager_v3_interface, 1, id);

	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_implementation, data, NULL);
}

/* ---------- keyboard focus ---------- */

static void
kbd_focus_changed(struct wl_listener *listener, void *data)
{
	struct kbd_seat *ks = container_of(listener, struct kbd_seat, focus_listener);
	struct text_input *ti;

	wl_list_for_each(ti, &ks->shell->tantraos_text_inputs, link) {
		if (ti->seat == ks->seat)
			ti_follow_focus(ti);
	}
	update_wanted(ks->shell, false);
}

static void
kbd_seat_watch_keyboard(struct kbd_seat *ks)
{
	struct weston_keyboard *keyboard = weston_seat_get_keyboard(ks->seat);

	if (!keyboard || keyboard == ks->keyboard)
		return;
	if (ks->keyboard)
		wl_list_remove(&ks->focus_listener.link);
	ks->keyboard = keyboard;
	ks->focus_listener.notify = kbd_focus_changed;
	wl_signal_add(&keyboard->focus_signal, &ks->focus_listener);
}

static void
kbd_seat_caps_changed(struct wl_listener *listener, void *data)
{
	kbd_seat_watch_keyboard(container_of(listener, struct kbd_seat, caps_listener));
}

static void
kbd_seat_free(struct kbd_seat *ks)
{
	struct text_input *ti;

	wl_list_for_each(ti, &ks->shell->tantraos_text_inputs, link) {
		if (ti->seat == ks->seat)
			ti->seat = NULL;
	}
	if (ks->keyboard)
		wl_list_remove(&ks->focus_listener.link);
	wl_list_remove(&ks->caps_listener.link);
	wl_list_remove(&ks->destroy_listener.link);
	wl_list_remove(&ks->link);
	free(ks);
}

static void
kbd_seat_destroyed(struct wl_listener *listener, void *data)
{
	kbd_seat_free(container_of(listener, struct kbd_seat, destroy_listener));
}

static void
kbd_seat_add(struct kiosk_shell *shell, struct weston_seat *seat)
{
	struct kbd_seat *ks = zalloc(sizeof *ks);

	if (!ks)
		return;
	ks->shell = shell;
	ks->seat = seat;
	ks->caps_listener.notify = kbd_seat_caps_changed;
	wl_signal_add(&seat->updated_caps_signal, &ks->caps_listener);
	ks->destroy_listener.notify = kbd_seat_destroyed;
	wl_signal_add(&seat->destroy_signal, &ks->destroy_listener);
	wl_list_insert(&shell->tantraos_kbd_seats, &ks->link);
	kbd_seat_watch_keyboard(ks);
}

static void
seat_created(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_seat_created_listener);

	kbd_seat_add(shell, data);
}

/* ---------- typing ---------- */

static struct weston_seat *
keyboard_seat(struct kiosk_shell *shell)
{
	struct weston_seat *seat;

	wl_list_for_each(seat, &shell->compositor->seat_list, link) {
		if (weston_seat_get_keyboard(seat))
			return seat;
	}
	return NULL;
}

static const struct {
	uint32_t bit, key;
} modifier_keys[] = {
	{ TANTRAOS_SHELL_V1_MODIFIER_CTRL, KEY_LEFTCTRL },
	{ TANTRAOS_SHELL_V1_MODIFIER_ALT, KEY_LEFTALT },
	{ TANTRAOS_SHELL_V1_MODIFIER_SHIFT, KEY_LEFTSHIFT },
};

static void
press_key(struct weston_seat *seat, uint32_t key, bool down)
{
	struct timespec time;

	weston_compositor_get_time(&time);
	notify_key(seat, &time, key,
		   down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
		   STATE_UPDATE_AUTOMATIC);
}

/* Press and release key with the modifiers held, as a hardware keyboard. */
static void
type_key(struct kiosk_shell *shell, uint32_t key, uint32_t modifiers)
{
	struct weston_seat *seat = keyboard_seat(shell);

	if (!seat || key == 0 || key > KEY_MAX || shell->tantraos_locked)
		return;
	for (size_t i = 0; i < ARRAY_LENGTH(modifier_keys); i++)
		if (modifiers & modifier_keys[i].bit)
			press_key(seat, modifier_keys[i].key, true);
	press_key(seat, key, true);
	press_key(seat, key, false);
	for (size_t i = ARRAY_LENGTH(modifier_keys); i-- > 0;)
		if (modifiers & modifier_keys[i].bit)
			press_key(seat, modifier_keys[i].key, false);
}

/* The key (and whether Shift is needed) that types c with the US layout. */
static bool
us_key(char c, uint32_t *key, bool *shift)
{
	static const char row_q[] = "qwertyuiop", row_a[] = "asdfghjkl", row_z[] = "zxcvbnm";
	static const struct { char c, shifted; uint32_t key; } sym[] = {
		{ ' ', 0, KEY_SPACE }, { '\n', 0, KEY_ENTER }, { '\t', 0, KEY_TAB },
		{ '-', '_', KEY_MINUS }, { '=', '+', KEY_EQUAL },
		{ '[', '{', KEY_LEFTBRACE }, { ']', '}', KEY_RIGHTBRACE },
		{ ';', ':', KEY_SEMICOLON }, { '\'', '"', KEY_APOSTROPHE },
		{ '`', '~', KEY_GRAVE }, { '\\', '|', KEY_BACKSLASH },
		{ ',', '<', KEY_COMMA }, { '.', '>', KEY_DOT }, { '/', '?', KEY_SLASH },
		{ '1', '!', KEY_1 }, { '2', '@', KEY_2 }, { '3', '#', KEY_3 },
		{ '4', '$', KEY_4 }, { '5', '%', KEY_5 }, { '6', '^', KEY_6 },
		{ '7', '&', KEY_7 }, { '8', '*', KEY_8 }, { '9', '(', KEY_9 },
		{ '0', ')', KEY_0 },
	};
	char lower = c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
	const char *p;

	*shift = lower != c;
	if (lower >= 'a' && lower <= 'z') {
		if ((p = strchr(row_q, lower)))
			*key = KEY_Q + (p - row_q);
		else if ((p = strchr(row_a, lower)))
			*key = KEY_A + (p - row_a);
		else
			*key = KEY_Z + (strchr(row_z, lower) - row_z);
		return true;
	}
	for (size_t i = 0; i < ARRAY_LENGTH(sym); i++) {
		if (c == sym[i].c || (sym[i].shifted && c == sym[i].shifted)) {
			*key = sym[i].key;
			*shift = c == sym[i].shifted;
			return true;
		}
	}
	return false;
}

void
tantraos_shell_keyboard_text(struct kiosk_shell *shell, const char *text, uint32_t modifiers)
{
	struct text_input *ti = modifiers ? NULL : active_text_input(shell);

	if (ti) {
		zwp_text_input_v3_send_commit_string(ti->resource, text);
		zwp_text_input_v3_send_done(ti->resource, ti->commits);
		return;
	}
	for (const char *c = text; *c; c++) {
		uint32_t key;
		bool shift;

		if (us_key(*c, &key, &shift))
			type_key(shell, key, modifiers | (shift ? TANTRAOS_SHELL_V1_MODIFIER_SHIFT : 0));
	}
}

void
tantraos_shell_keyboard_key(struct kiosk_shell *shell, uint32_t key, uint32_t modifiers)
{
	type_key(shell, key, modifiers);
}

/* A phone's back button: KEY_BACK to the focused app (XF86Back in GTK). */
void
tantraos_shell_send_back_key(struct kiosk_shell *shell)
{
	struct weston_surface *focus = seat_focus(keyboard_seat(shell));
	char desc[128] = "nothing";

	if (focus && focus->get_label)
		focus->get_label(focus, desc, sizeof desc);
	weston_log("tantraos-shell: back key to %s\n", desc);
	type_key(shell, KEY_BACK, 0);
}

/* ---------- keyboard surface ---------- */

static struct weston_output *
first_output(struct kiosk_shell *shell)
{
	struct weston_output *output;

	wl_list_for_each(output, &shell->compositor->output_list, link)
		return output;
	return NULL;
}

static int
kbd_get_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "tantraos keyboard");
}

static void
kbd_set_height(struct kiosk_shell *shell, int32_t height)
{
	if (height == shell->tantraos_kbd_height)
		return;
	shell->tantraos_kbd_height = height;
	/* read by make test */
	weston_log("tantraos-shell: keyboard height %d\n", height);
	tantraos_shell_work_area_changed(shell);
}

static void
kbd_committed(struct weston_surface *surface, struct weston_coord_surface new_origin)
{
	struct kiosk_shell *shell = surface->committed_private;
	struct weston_output *output = first_output(shell);

	if (!weston_surface_has_content(surface)) {
		if (shell->tantraos_kbd_view) { /* hidden */
			weston_view_destroy(shell->tantraos_kbd_view);
			shell->tantraos_kbd_view = NULL;
			weston_surface_unmap(surface);
			kbd_set_height(shell, 0);
			weston_compositor_schedule_repaint(shell->compositor);
		}
		return;
	}
	if (!output)
		return;
	if (!shell->tantraos_kbd_view) {
		weston_surface_map(surface);
		shell->tantraos_kbd_view = weston_view_create(surface);
		if (!shell->tantraos_kbd_view)
			return;
		weston_view_move_to_layer(shell->tantraos_kbd_view,
					  &shell->tantraos_kbd_layer.view_list);
	}
	tantraos_shell_keyboard_place(shell);
	kbd_set_height(shell, surface->height);
	weston_compositor_schedule_repaint(shell->compositor);
}

/* The keyboard sits at the bottom, on the navigation bar if there is one. */
void
tantraos_shell_keyboard_place(struct kiosk_shell *shell)
{
	struct weston_output *output = first_output(shell);
	struct weston_coord_global pos;

	if (!output || !shell->tantraos_kbd_view)
		return;
	pos = output->pos;
	pos.c.y += output->height - shell->tantraos_kbd_surface->height - shell->tantraos_nav_height;
	weston_view_set_position(shell->tantraos_kbd_view, pos);
	weston_compositor_schedule_repaint(shell->compositor);
}

static void
kbd_destroyed(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_kbd_destroy_listener);

	wl_list_remove(&listener->link);
	shell->tantraos_kbd_surface = NULL;
	shell->tantraos_kbd_view = NULL; /* destroyed with the surface */
	kbd_set_height(shell, 0);
}

void
tantraos_shell_set_keyboard_surface(struct kiosk_shell *shell, struct wl_resource *resource,
				    struct weston_surface *surface)
{
	if (surface->committed) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_ROLE,
				       "surface already has a role");
		return;
	}
	if (shell->tantraos_kbd_surface) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_KEYBOARD_EXISTS,
				       "a keyboard surface is already set");
		return;
	}
	surface->committed = kbd_committed;
	surface->committed_private = shell;
	weston_surface_set_label_func(surface, kbd_get_label);
	shell->tantraos_kbd_surface = surface;
	shell->tantraos_kbd_destroy_listener.notify = kbd_destroyed;
	wl_signal_add(&surface->destroy_signal, &shell->tantraos_kbd_destroy_listener);
}

/* ---------- set-up ---------- */

void
tantraos_shell_keyboard_init(struct kiosk_shell *shell)
{
	struct weston_compositor *ec = shell->compositor;
	struct weston_seat *seat;

	wl_list_init(&shell->tantraos_text_inputs);
	wl_list_init(&shell->tantraos_kbd_seats);
	weston_layer_init(&shell->tantraos_kbd_layer, ec);
	/* above apps, under the status bar and overlay (panel layer, UI) */
	weston_layer_set_position(&shell->tantraos_kbd_layer, WESTON_LAYER_POSITION_UI - 1);

	wl_list_for_each(seat, &ec->seat_list, link)
		kbd_seat_add(shell, seat);
	shell->tantraos_seat_created_listener.notify = seat_created;
	wl_signal_add(&ec->seat_created_signal, &shell->tantraos_seat_created_listener);

	if (!wl_global_create(ec->wl_display, &zwp_text_input_manager_v3_interface, 1,
			      shell, bind_manager))
		weston_log("tantraos-shell: cannot create zwp_text_input_manager_v3 global\n");
}

void
tantraos_shell_keyboard_fini(struct kiosk_shell *shell)
{
	struct kbd_seat *ks, *tmp;

	wl_list_remove(&shell->tantraos_seat_created_listener.link);
	wl_list_for_each_safe(ks, tmp, &shell->tantraos_kbd_seats, link)
		kbd_seat_free(ks);
	if (shell->tantraos_kbd_surface)
		wl_list_remove(&shell->tantraos_kbd_destroy_listener.link);
}
