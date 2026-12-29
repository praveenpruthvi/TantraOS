/*
 * Copyright © 2026 TantraOS contributors
 * SPDX-License-Identifier: MIT
 *
 * tantraos-shell-v1: the private protocol between tantraos-shell and the home
 * screen (protocol/tantraos-shell-v1.xml). The shell announces app windows to
 * the home screen, which draws the app switcher, and the home screen asks the
 * shell to switch to or close a window.
 *
 * A "window" is a mapped toplevel with no parent that is not the home screen.
 * kiosk-shell.c calls the tantraos_shell_surface_*() hooks below when a
 * surface is committed, activated or removed.
 *
 * The home screen also gives the shell its status bar surface. The bar sits
 * in a panel layer above apps; apps are sized to the "work area" below it,
 * while the home screen keeps the whole screen and shows through the bar.
 */

#include "config.h"

#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libweston/libweston.h>
#include <libweston/desktop.h>

#include "kiosk-shell.h"
#include "shared/helpers.h"
#include <libweston/shell-utils.h>
#include "tantraos-shell-v1-server-protocol.h"

#define HOME_EXE "/usr/bin/tantraos-home"
#define CLOSE_GRACE_MS 3000   /* time an app gets to close before it is ended */

static bool
is_home(struct kiosk_shell_surface *shsurf)
{
	const char *app_id = weston_desktop_surface_get_app_id(shsurf->desktop_surface);

	return app_id && strcmp(app_id, TANTRAOS_HOME_APP_ID) == 0;
}

static struct kiosk_shell_surface *
root_of(struct kiosk_shell_surface *shsurf)
{
	while (shsurf->parent)
		shsurf = shsurf->parent;
	return shsurf;
}

static const char *
str_or_empty(const char *s)
{
	return s ? s : "";
}

static bool
str_changed(const char *old, const char *cur)
{
	return strcmp(str_or_empty(old), str_or_empty(cur)) != 0;
}

static void
replace_str(char **dst, const char *src)
{
	free(*dst);
	*dst = strdup(str_or_empty(src));
}

/* ---------- events to the home screen ---------- */

static void
send_added(struct wl_resource *resource, struct kiosk_shell_surface *shsurf)
{
	tantraos_shell_v1_send_window_added(resource, shsurf->tantraos_id,
					    str_or_empty(shsurf->tantraos_app_id),
					    str_or_empty(shsurf->tantraos_title));
}

static void
send_focused(struct kiosk_shell *shell, uint32_t id)
{
	struct wl_resource *resource;

	if (shell->tantraos_focused_id == id)
		return;
	shell->tantraos_focused_id = id;
	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_window_focused(resource, id);
}

void
tantraos_shell_send_home(struct kiosk_shell *shell)
{
	struct wl_resource *resource;

	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_home(resource);
}

void
tantraos_shell_send_power_menu(struct kiosk_shell *shell)
{
	struct wl_resource *resource;

	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_power_menu(resource);
}

void
tantraos_shell_send_volume_key(struct kiosk_shell *shell, int32_t step)
{
	struct wl_resource *resource;

	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_volume_key(resource, step);
}

void
tantraos_shell_send_show_switcher(struct kiosk_shell *shell)
{
	struct wl_resource *resource;

	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_show_switcher(resource);
}

/* ---------- hooks called from kiosk-shell.c ---------- */

static void
forget(struct kiosk_shell_surface *shsurf)
{
	struct kiosk_shell *shell = shsurf->shell;
	struct wl_resource *resource;

	if (shsurf->tantraos_kill_timer) {
		wl_event_source_remove(shsurf->tantraos_kill_timer);
		shsurf->tantraos_kill_timer = NULL;
	}
	if (!shsurf->tantraos_id)
		return;

	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_window_removed(resource, shsurf->tantraos_id);
	if (shell->tantraos_focused_id == shsurf->tantraos_id)
		shell->tantraos_focused_id = UINT32_MAX;

	shsurf->tantraos_id = 0;
	free(shsurf->tantraos_app_id);
	free(shsurf->tantraos_title);
	shsurf->tantraos_app_id = NULL;
	shsurf->tantraos_title = NULL;
}

/* Announce the surface, or its changes, if it counts as a window. */
void
tantraos_shell_surface_committed(struct kiosk_shell_surface *shsurf)
{
	struct kiosk_shell *shell = shsurf->shell;
	struct weston_desktop_surface *dsurf = shsurf->desktop_surface;
	struct weston_surface *surface = weston_desktop_surface_get_surface(dsurf);
	const char *app_id = weston_desktop_surface_get_app_id(dsurf);
	const char *title = weston_desktop_surface_get_title(dsurf);
	struct wl_resource *resource;

	if (!weston_surface_is_mapped(surface) || shsurf->parent || is_home(shsurf)) {
		forget(shsurf);
		return;
	}

	if (!shsurf->tantraos_id) {
		shsurf->tantraos_id = shell->tantraos_next_id++;
		if (shell->tantraos_next_id == 0 || shell->tantraos_next_id == UINT32_MAX)
			shell->tantraos_next_id = 1;
		replace_str(&shsurf->tantraos_app_id, app_id);
		replace_str(&shsurf->tantraos_title, title);
		wl_resource_for_each(resource, &shell->tantraos_resources)
			send_added(resource, shsurf);
		/* weston may have activated it before it was mapped, when it had
		 * no id to report: report the focus now, after window_added */
		if (weston_desktop_surface_get_activated(dsurf))
			send_focused(shell, shsurf->tantraos_id);
		{
			struct weston_coord_global pos =
				weston_view_get_pos_offset_global(shsurf->view);

			struct timespec ts;
			pid_t pid = 0;

			/* read by make test (M1.5: apps start below the status bar)
			 * and the D2 spike: pid and time since boot of the first
			 * frame give an app's start time with /proc/<pid>/stat */
			clock_gettime(CLOCK_BOOTTIME, &ts);
			wl_client_get_credentials(wl_resource_get_client(surface->resource),
						  &pid, NULL, NULL);
			weston_log("tantraos-shell: window %u app_id=%s size=%dx%d pos=%d,%d pid=%d boot_ms=%lld\n",
				   shsurf->tantraos_id, shsurf->tantraos_app_id,
				   surface->width, surface->height,
				   (int)pos.c.x, (int)pos.c.y, (int)pid,
				   (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
		}
		return;
	}

	if (str_changed(shsurf->tantraos_app_id, app_id) ||
	    str_changed(shsurf->tantraos_title, title)) {
		replace_str(&shsurf->tantraos_app_id, app_id);
		replace_str(&shsurf->tantraos_title, title);
		wl_resource_for_each(resource, &shell->tantraos_resources)
			tantraos_shell_v1_send_window_changed(resource, shsurf->tantraos_id,
							      shsurf->tantraos_app_id,
							      shsurf->tantraos_title);
	}
}

void
tantraos_shell_surface_activated(struct kiosk_shell_surface *shsurf)
{
	struct kiosk_shell_surface *root = root_of(shsurf);

	if (is_home(root)) {
		send_focused(shsurf->shell, 0);
		return;
	}
	if (!root->tantraos_id)
		tantraos_shell_surface_committed(root);
	if (root->tantraos_id)
		send_focused(shsurf->shell, root->tantraos_id);
}

void
tantraos_shell_surface_removed(struct kiosk_shell_surface *shsurf)
{
	forget(shsurf);
}

/* ---------- status bar and work area ---------- */

/* Where a window goes on an output: all of it for the home screen, the part
 * between the status bar and the navigation bar (and keyboard) for apps. */
struct weston_geometry
tantraos_shell_work_area(struct kiosk_shell_surface *shsurf, struct weston_output *output)
{
	struct weston_geometry area = {
		.x = output->pos.c.x, .y = output->pos.c.y,
		.width = output->width, .height = output->height,
	};
	int32_t bar = shsurf->shell->tantraos_bar_height;
	int32_t kbd = shsurf->shell->tantraos_kbd_height;
	int32_t nav = shsurf->shell->tantraos_nav_height;

	if (is_home(root_of(shsurf)))
		return area;
	if (bar > 0 && bar < output->height) {
		area.y += bar;
		area.height -= bar;
	}
	if (nav > 0 && nav < area.height - 100)
		area.height -= nav;
	/* the on-screen keyboard covers the bottom: apps end above it */
	if (kbd > 0 && kbd < area.height - 100)
		area.height -= kbd;
	return area;
}

/* Like weston_shell_utils_center_on_output(), but in the work area, and a
 * window taller than the area starts at its top rather than under the bar. */
void
tantraos_shell_center_view(struct kiosk_shell_surface *shsurf, struct weston_output *output)
{
	struct weston_geometry area;
	struct weston_coord_global pos;
	int32_t surf_x, surf_y, width, height;

	if (!output) {
		pos.c = weston_coord(0, 0);
		weston_view_set_position(shsurf->view, pos);
		return;
	}
	area = tantraos_shell_work_area(shsurf, output);
	weston_shell_utils_subsurfaces_boundingbox(shsurf->view->surface, &surf_x, &surf_y,
						   &width, &height);
	pos.c.x = area.x + (area.width - width) / 2 - surf_x / 2;
	pos.c.y = area.y + (area.height - height) / 2 - surf_y / 2;
	if (height > area.height)
		pos.c.y = area.y - surf_y;
	weston_view_set_position(shsurf->view, pos);
}

/* The bar's or keyboard's height changed: resize and move every app window. */
void
tantraos_shell_work_area_changed(struct kiosk_shell *shell)
{
	struct weston_layer *layers[] = { &shell->normal_layer, &shell->inactive_layer };
	struct weston_view *view;

	for (size_t i = 0; i < ARRAY_LENGTH(layers); i++) {
		wl_list_for_each(view, &layers[i]->view_list.link, layer_link.link) {
			struct kiosk_shell_surface *shsurf = get_kiosk_shell_surface(view->surface);

			if (shsurf)
				kiosk_shell_surface_reconfigure_for_output(shsurf);
		}
	}
	weston_compositor_schedule_repaint(shell->compositor);
}

static struct weston_output *
first_output(struct kiosk_shell *shell)
{
	struct weston_output *output;

	wl_list_for_each(output, &shell->compositor->output_list, link)
		return output;
	return NULL;
}

static int
bar_get_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "tantraos status bar");
}

static void
bar_committed(struct weston_surface *surface, struct weston_coord_surface new_origin)
{
	struct kiosk_shell *shell = surface->committed_private;
	struct weston_output *output = first_output(shell);
	int32_t height;

	if (!output || !weston_surface_has_content(surface))
		return;

	if (!shell->tantraos_bar_view) {
		weston_surface_map(surface);
		shell->tantraos_bar_view = weston_view_create(surface);
		if (!shell->tantraos_bar_view)
			return;
		weston_view_move_to_layer(shell->tantraos_bar_view,
					  &shell->tantraos_panel_layer.view_list);
		weston_log("tantraos-shell: status bar %dx%d\n", surface->width, surface->height);
	}
	weston_view_set_position(shell->tantraos_bar_view, output->pos);

	height = surface->height;
	if (height != shell->tantraos_bar_height) {
		shell->tantraos_bar_height = height;
		tantraos_shell_work_area_changed(shell);
	}
}

static void
bar_destroyed(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_bar_destroy_listener);

	wl_list_remove(&listener->link);
	shell->tantraos_bar_surface = NULL;
	shell->tantraos_bar_view = NULL; /* destroyed with the surface */
	if (shell->tantraos_bar_height) {
		shell->tantraos_bar_height = 0;
		tantraos_shell_work_area_changed(shell);
	}
}

/* ---------- navigation bar ---------- */

static struct weston_seat *
first_seat(struct kiosk_shell *shell);

static int
nav_get_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "tantraos navigation bar");
}

static void
nav_set_height(struct kiosk_shell *shell, int32_t height)
{
	if (height == shell->tantraos_nav_height)
		return;
	shell->tantraos_nav_height = height;
	/* read by make test */
	weston_log("tantraos-shell: navigation bar height %d\n", height);
	tantraos_shell_keyboard_place(shell);
	tantraos_shell_work_area_changed(shell);
}

static void
nav_committed(struct weston_surface *surface, struct weston_coord_surface new_origin)
{
	struct kiosk_shell *shell = surface->committed_private;
	struct weston_output *output = first_output(shell);
	struct weston_coord_global pos;

	if (!weston_surface_has_content(surface)) {
		if (shell->tantraos_nav_view) { /* hidden: gesture navigation */
			weston_view_destroy(shell->tantraos_nav_view);
			shell->tantraos_nav_view = NULL;
			weston_surface_unmap(surface);
			nav_set_height(shell, 0);
			weston_compositor_schedule_repaint(shell->compositor);
		}
		return;
	}
	if (!output)
		return;
	if (!shell->tantraos_nav_view) {
		weston_surface_map(surface);
		shell->tantraos_nav_view = weston_view_create(surface);
		if (!shell->tantraos_nav_view)
			return;
		weston_view_move_to_layer(shell->tantraos_nav_view,
					  &shell->tantraos_panel_layer.view_list);
	}
	pos = output->pos;
	pos.c.y += output->height - surface->height;
	weston_view_set_position(shell->tantraos_nav_view, pos);
	nav_set_height(shell, surface->height);
	weston_compositor_schedule_repaint(shell->compositor);
}

static void
nav_destroyed(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_nav_destroy_listener);

	wl_list_remove(&listener->link);
	shell->tantraos_nav_surface = NULL;
	shell->tantraos_nav_view = NULL; /* destroyed with the surface */
	nav_set_height(shell, 0);
}

static void
handle_set_nav_bar(struct wl_client *client, struct wl_resource *resource,
		   struct wl_resource *surface_resource)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface = wl_resource_get_user_data(surface_resource);

	if (surface->committed) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_ROLE,
				       "surface already has a role");
		return;
	}
	if (shell->tantraos_nav_surface) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_NAV_BAR_EXISTS,
				       "a navigation bar is already set");
		return;
	}
	surface->committed = nav_committed;
	surface->committed_private = shell;
	weston_surface_set_label_func(surface, nav_get_label);
	shell->tantraos_nav_surface = surface;
	shell->tantraos_nav_destroy_listener.notify = nav_destroyed;
	wl_signal_add(&surface->destroy_signal, &shell->tantraos_nav_destroy_listener);
}

/* ---------- back ---------- */

/* The back gesture: the home screen decides (it may have its keyboard or
 * panel to close) and sends send_back for the app. Without a home screen
 * the app gets the key straight away. */
void
tantraos_shell_back(struct kiosk_shell *shell)
{
	struct wl_resource *resource;

	if (tantraos_shell_is_locked(shell))
		return;
	weston_log("tantraos-shell: back\n"); /* read by make test */
	if (wl_list_empty(&shell->tantraos_resources)) {
		tantraos_shell_send_back_key(shell);
		return;
	}
	wl_resource_for_each(resource, &shell->tantraos_resources)
		tantraos_shell_v1_send_back(resource);
}

static void
handle_send_back(struct wl_client *client, struct wl_resource *resource)
{
	tantraos_shell_send_back_key(wl_resource_get_user_data(resource));
}

/* An app asked to be minimized (TantraOS apps do on Back at their first
 * page): there is nowhere else to put it, so go home; it keeps running. */
void
tantraos_shell_surface_minimized(struct kiosk_shell_surface *shsurf)
{
	struct kiosk_shell *shell = shsurf->shell;

	if (is_home(root_of(shsurf)) || tantraos_shell_is_locked(shell))
		return;
	weston_log("tantraos-shell: minimized, going home\n");
	tantraos_shell_go_home(shell, first_seat(shell));
	tantraos_shell_send_home(shell);
}

/* ---------- overlay (notification banners and list) ---------- */

static int
overlay_get_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "tantraos overlay");
}

static void
overlay_committed(struct weston_surface *surface, struct weston_coord_surface new_origin)
{
	struct kiosk_shell *shell = surface->committed_private;
	struct weston_output *output = first_output(shell);

	if (!weston_surface_has_content(surface)) {
		if (shell->tantraos_overlay_view) { /* hidden */
			weston_view_destroy(shell->tantraos_overlay_view);
			shell->tantraos_overlay_view = NULL;
			weston_surface_unmap(surface);
			weston_compositor_schedule_repaint(shell->compositor);
		}
		return;
	}
	if (!output)
		return;
	if (!shell->tantraos_overlay_view) {
		weston_surface_map(surface);
		shell->tantraos_overlay_view = weston_view_create(surface);
		if (!shell->tantraos_overlay_view)
			return;
		/* the panel layer holds the status bar; this goes on top of it */
		weston_view_move_to_layer(shell->tantraos_overlay_view,
					  &shell->tantraos_panel_layer.view_list);
	}
	weston_view_set_position(shell->tantraos_overlay_view, output->pos);
	weston_compositor_schedule_repaint(shell->compositor);
}

static void
overlay_destroyed(struct wl_listener *listener, void *data)
{
	struct kiosk_shell *shell =
		container_of(listener, struct kiosk_shell, tantraos_overlay_destroy_listener);

	wl_list_remove(&listener->link);
	shell->tantraos_overlay_surface = NULL;
	shell->tantraos_overlay_view = NULL; /* destroyed with the surface */
}

static void
handle_set_overlay_surface(struct wl_client *client, struct wl_resource *resource,
			   struct wl_resource *surface_resource)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface = wl_resource_get_user_data(surface_resource);

	if (surface->committed) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_ROLE,
				       "surface already has a role");
		return;
	}
	if (shell->tantraos_overlay_surface) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_OVERLAY_EXISTS,
				       "an overlay surface is already set");
		return;
	}
	surface->committed = overlay_committed;
	surface->committed_private = shell;
	weston_surface_set_label_func(surface, overlay_get_label);
	shell->tantraos_overlay_surface = surface;
	shell->tantraos_overlay_destroy_listener.notify = overlay_destroyed;
	wl_signal_add(&surface->destroy_signal, &shell->tantraos_overlay_destroy_listener);
}

/* ---------- requests from the home screen ---------- */

static struct kiosk_shell_surface *
find_window(struct kiosk_shell *shell, uint32_t id)
{
	struct weston_layer *layers[] = { &shell->normal_layer, &shell->inactive_layer };
	struct weston_view *view;

	if (id == 0)
		return NULL;
	for (size_t i = 0; i < ARRAY_LENGTH(layers); i++) {
		wl_list_for_each(view, &layers[i]->view_list.link, layer_link.link) {
			struct kiosk_shell_surface *shsurf = get_kiosk_shell_surface(view->surface);

			if (shsurf && shsurf->tantraos_id == id)
				return shsurf;
		}
	}
	return NULL;
}

static struct weston_seat *
first_seat(struct kiosk_shell *shell)
{
	struct weston_seat *seat;

	wl_list_for_each(seat, &shell->compositor->seat_list, link)
		return seat;
	return NULL;
}

static void
handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
handle_activate_window(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);
	struct kiosk_shell_surface *shsurf = find_window(shell, id);
	struct weston_seat *seat = first_seat(shell);
	struct kiosk_shell_seat *kseat = seat ? get_kiosk_shell_seat(seat) : NULL;

	if (!shsurf || !kseat || tantraos_shell_is_locked(shell))
		return;
	kiosk_shell_surface_bring_to_front(shsurf, kseat);
	weston_compositor_schedule_repaint(shell->compositor);
}

/* The app did not close its window in time: end it, as a phone does when an
 * app is swiped away. Never signals the compositor itself or Xwayland. */
static int
kill_timer_fired(void *data)
{
	struct kiosk_shell_surface *shsurf = data;
	struct weston_desktop_client *dclient =
		weston_desktop_surface_get_client(shsurf->desktop_surface);
	struct wl_client *client = dclient ? weston_desktop_client_get_client(dclient) : NULL;
	pid_t pid = 0;

	wl_event_source_remove(shsurf->tantraos_kill_timer);
	shsurf->tantraos_kill_timer = NULL;

	if (!client)
		return 0;
	wl_client_get_credentials(client, &pid, NULL, NULL);
	if (pid > 1 && pid != getpid()) {
		weston_log("tantraos-shell: app %s (pid %d) did not close, ending it\n",
			   str_or_empty(shsurf->tantraos_app_id), (int)pid);
		kill(pid, SIGTERM);
	}
	return 0;
}

static void
handle_close_window(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);
	struct kiosk_shell_surface *shsurf = find_window(shell, id);
	struct wl_event_loop *loop;

	if (!shsurf)
		return;
	weston_desktop_surface_close(shsurf->desktop_surface);
	if (shsurf->tantraos_kill_timer)
		return;
	loop = wl_display_get_event_loop(shell->compositor->wl_display);
	shsurf->tantraos_kill_timer = wl_event_loop_add_timer(loop, kill_timer_fired, shsurf);
	if (shsurf->tantraos_kill_timer)
		wl_event_source_timer_update(shsurf->tantraos_kill_timer, CLOSE_GRACE_MS);
}

static void
handle_go_home(struct wl_client *client, struct wl_resource *resource)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);

	if (!tantraos_shell_is_locked(shell))
		tantraos_shell_go_home(shell, first_seat(shell));
}

static void
handle_set_lock_surface(struct wl_client *client, struct wl_resource *resource,
			struct wl_resource *surface_resource)
{
	tantraos_shell_set_lock_surface(wl_resource_get_user_data(resource), resource,
					wl_resource_get_user_data(surface_resource));
}

static void
handle_lock(struct wl_client *client, struct wl_resource *resource)
{
	tantraos_shell_lock(wl_resource_get_user_data(resource));
}

static void
handle_unlock(struct wl_client *client, struct wl_resource *resource)
{
	tantraos_shell_unlock(wl_resource_get_user_data(resource));
}

void
tantraos_shell_send_lock_state(struct kiosk_shell *shell)
{
	struct wl_resource *resource;

	wl_resource_for_each(resource, &shell->tantraos_resources) {
		if (shell->tantraos_locked)
			tantraos_shell_v1_send_locked(resource);
		else
			tantraos_shell_v1_send_unlocked(resource);
	}
}

static void
handle_set_status_bar(struct wl_client *client, struct wl_resource *resource,
		      struct wl_resource *surface_resource)
{
	struct kiosk_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface = wl_resource_get_user_data(surface_resource);

	if (surface->committed) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_ROLE,
				       "surface already has a role");
		return;
	}
	if (shell->tantraos_bar_surface) {
		wl_resource_post_error(resource, TANTRAOS_SHELL_V1_ERROR_STATUS_BAR_EXISTS,
				       "a status bar is already set");
		return;
	}
	surface->committed = bar_committed;
	surface->committed_private = shell;
	weston_surface_set_label_func(surface, bar_get_label);
	shell->tantraos_bar_surface = surface;
	shell->tantraos_bar_destroy_listener.notify = bar_destroyed;
	wl_signal_add(&surface->destroy_signal, &shell->tantraos_bar_destroy_listener);
}

static void
handle_set_keyboard_surface(struct wl_client *client, struct wl_resource *resource,
			    struct wl_resource *surface_resource)
{
	tantraos_shell_set_keyboard_surface(wl_resource_get_user_data(resource), resource,
					    wl_resource_get_user_data(surface_resource));
}

static void
handle_keyboard_text(struct wl_client *client, struct wl_resource *resource,
		     const char *text, uint32_t modifiers)
{
	tantraos_shell_keyboard_text(wl_resource_get_user_data(resource), text, modifiers);
}

static void
handle_keyboard_key(struct wl_client *client, struct wl_resource *resource,
		    uint32_t key, uint32_t modifiers)
{
	tantraos_shell_keyboard_key(wl_resource_get_user_data(resource), key, modifiers);
}

static const struct tantraos_shell_v1_interface shell_implementation = {
	.destroy = handle_destroy,
	.activate_window = handle_activate_window,
	.close_window = handle_close_window,
	.go_home = handle_go_home,
	.set_status_bar = handle_set_status_bar,
	.set_overlay_surface = handle_set_overlay_surface,
	.set_lock_surface = handle_set_lock_surface,
	.lock = handle_lock,
	.unlock = handle_unlock,
	.set_keyboard_surface = handle_set_keyboard_surface,
	.keyboard_text = handle_keyboard_text,
	.keyboard_key = handle_keyboard_key,
	.set_nav_bar = handle_set_nav_bar,
	.send_back = handle_send_back,
};

/* ---------- binding ---------- */

/* Only the home screen binary may use this protocol. */
static bool
client_is_home(struct wl_client *client)
{
	char link[64], exe[PATH_MAX];
	pid_t pid = 0;
	ssize_t n;

	wl_client_get_credentials(client, &pid, NULL, NULL);
	if (pid <= 0)
		return false;
	snprintf(link, sizeof link, "/proc/%d/exe", (int)pid);
	n = readlink(link, exe, sizeof exe - 1);
	if (n < 0)
		return false;
	exe[n] = '\0';
	return strcmp(exe, HOME_EXE) == 0;
}

static void
unbind(struct wl_resource *resource)
{
	wl_list_remove(wl_resource_get_link(resource));
}

static void
bind_shell(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct kiosk_shell *shell = data;
	struct weston_layer *layers[] = { &shell->normal_layer, &shell->inactive_layer };
	struct wl_resource *resource;
	struct weston_view *view;

	resource = wl_resource_create(client, &tantraos_shell_v1_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	if (!client_is_home(client)) {
		wl_resource_post_error(resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
				       "tantraos_shell_v1 is only for " HOME_EXE);
		return;
	}
	wl_resource_set_implementation(resource, &shell_implementation, shell, unbind);
	wl_list_insert(&shell->tantraos_resources, wl_resource_get_link(resource));

	for (size_t i = 0; i < ARRAY_LENGTH(layers); i++) {
		wl_list_for_each_reverse(view, &layers[i]->view_list.link, layer_link.link) {
			struct kiosk_shell_surface *shsurf = get_kiosk_shell_surface(view->surface);

			if (shsurf && shsurf->tantraos_id)
				send_added(resource, shsurf);
		}
	}
	if (shell->tantraos_focused_id != UINT32_MAX)
		tantraos_shell_v1_send_window_focused(resource, shell->tantraos_focused_id);
	if (shell->tantraos_locked)
		tantraos_shell_v1_send_locked(resource);
	tantraos_shell_send_keyboard_wanted(shell, resource);
}

void
tantraos_shell_protocol_init(struct kiosk_shell *shell)
{
	wl_list_init(&shell->tantraos_resources);
	shell->tantraos_next_id = 1;
	shell->tantraos_focused_id = UINT32_MAX;
	weston_layer_init(&shell->tantraos_panel_layer, shell->compositor);
	weston_layer_set_position(&shell->tantraos_panel_layer, WESTON_LAYER_POSITION_UI);
	if (!wl_global_create(shell->compositor->wl_display, &tantraos_shell_v1_interface,
			      1, shell, bind_shell))
		weston_log("tantraos-shell: cannot create tantraos_shell_v1 global\n");
}
