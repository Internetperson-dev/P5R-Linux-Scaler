#include <assert.h>
#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/wayland.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <xkbcommon/xkbcommon.h>

#include "gamepad.h"
#include "steam_input.h"
#include "xwm.h"

/* For brevity's sake, struct members are annotated where they are used. */
enum p5r_cursor_mode {
	P5R_CURSOR_PASSTHROUGH,
	P5R_CURSOR_MOVE,
	P5R_CURSOR_RESIZE,
};

struct p5r_pointer_constraint;

struct p5r_server {
	struct wl_display *wl_display;
	struct wlr_backend *backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;

	struct wlr_xdg_shell *xdg_shell;
	struct wl_listener new_xdg_toplevel;
	struct wl_listener new_xdg_popup;
	struct wl_list toplevels;

	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *cursor_mgr;
	struct wl_listener cursor_motion;
	struct wl_listener cursor_motion_absolute;
	struct wl_listener cursor_button;
	struct wl_listener cursor_axis;
	struct wl_listener cursor_frame;

	struct wlr_seat *seat;
	struct wl_listener new_input;
	struct wl_listener request_cursor;
	struct wl_listener pointer_focus_change;
	struct wl_listener request_set_selection;
	struct wlr_pointer_constraints_v1 *pointer_constraints;
	struct wlr_relative_pointer_manager_v1 *relative_pointer_manager;
	struct wl_listener new_constraint;
	struct p5r_pointer_constraint *active_constraint;
	struct wl_list keyboards;
	enum p5r_cursor_mode cursor_mode;
	struct p5r_toplevel *grabbed_toplevel;
	double grab_x, grab_y;
	struct wlr_box grab_geobox;
	uint32_t resize_edges;

	struct wlr_output_layout *output_layout;
	struct wl_list outputs;
	struct wl_listener new_output;

	/* p5r-linux-scaler */
	int render_width, render_height;
	bool fullscreen;
	bool launch_xwayland;
	struct p5r_gamepad_forwarder *gamepad_forwarder;
	struct p5r_xwm *xwm;
	struct p5r_steam_input *steam_input;
	const char *startup_cmd;
	char **cmd_argv;
	int cmd_argc;
	struct wl_event_source *xwayland_source;
	const char *wayland_display_name;
	pid_t xwayland_pid;
	pid_t startup_pid;
	int exit_status;
};

struct p5r_pointer_constraint {
	struct p5r_server *server;
	struct wlr_pointer_constraint_v1 *constraint;
	struct wl_listener set_region;
	struct wl_listener destroy;
};

struct p5r_output {
	struct wl_list link;
	struct p5r_server *server;
	struct wlr_output *wlr_output;
	struct wl_listener frame;
	struct wl_listener request_state;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wlr_scene_output *scene_output;
	struct wlr_output_layout_output *layout_output;
	bool adjusting_scale;
};

struct p5r_toplevel {
	struct wl_list link;
	struct p5r_server *server;
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_scene_tree *scene_tree;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
};

struct p5r_popup {
	struct wlr_xdg_popup *xdg_popup;
	struct wl_listener commit;
	struct wl_listener destroy;
};

struct p5r_keyboard {
	struct wl_list link;
	struct p5r_server *server;
	struct wlr_keyboard *wlr_keyboard;

	/* Set when a Tab press was swallowed because Alt was held, so the
	 * matching release is swallowed too. */
	bool swallow_tab_release;

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};

static void update_pointer_constraint(struct p5r_server *server);

static void focus_toplevel(struct p5r_toplevel *toplevel) {
	/* Note: this function only deals with keyboard focus. */
	if (toplevel == NULL) {
		return;
	}
	struct p5r_server *server = toplevel->server;
	struct wlr_seat *seat = server->seat;
	struct wlr_surface *prev_surface = seat->keyboard_state.focused_surface;
	struct wlr_surface *surface = toplevel->xdg_toplevel->base->surface;
	if (prev_surface == surface) {
		/* Don't re-focus an already focused surface. */
		return;
	}
	if (prev_surface) {
		/*
		 * Deactivate the previously focused surface. This lets the client know
		 * it no longer has focus and the client will repaint accordingly, e.g.
		 * stop displaying a caret.
		 */
		struct wlr_xdg_toplevel *prev_toplevel =
			wlr_xdg_toplevel_try_from_wlr_surface(prev_surface);
		if (prev_toplevel != NULL) {
			wlr_xdg_toplevel_set_activated(prev_toplevel, false);
		}
	}
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
	/* Move the toplevel to the front */
	wlr_scene_node_raise_to_top(&toplevel->scene_tree->node);
	wl_list_remove(&toplevel->link);
	wl_list_insert(&server->toplevels, &toplevel->link);
	/* Activate the new surface */
	wlr_xdg_toplevel_set_activated(toplevel->xdg_toplevel, true);
	/*
	 * Tell the seat to have the keyboard enter this surface. wlroots will keep
	 * track of this and automatically send key events to the appropriate
	 * clients without additional work on your part.
	 */
	if (keyboard != NULL) {
		wlr_seat_keyboard_notify_enter(seat, surface,
			keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
	}

	update_pointer_constraint(server);
}

static void keyboard_handle_modifiers(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a modifier key, such as shift or alt, is
	 * pressed. We simply communicate this to the client. */
	struct p5r_keyboard *keyboard =
		wl_container_of(listener, keyboard, modifiers);
	/*
	 * A seat can only have one keyboard, but this is a limitation of the
	 * Wayland protocol - not wlroots. We assign all connected keyboards to the
	 * same seat. You can swap out the underlying wlr_keyboard like this and
	 * wlr_seat handles this transparently.
	 */
	wlr_seat_set_keyboard(keyboard->server->seat, keyboard->wlr_keyboard);
	/* Send modifiers to the client. */
	wlr_seat_keyboard_notify_modifiers(keyboard->server->seat,
		&keyboard->wlr_keyboard->modifiers);
}

static void keyboard_handle_key(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a key is pressed or released. */
	struct p5r_keyboard *keyboard =
		wl_container_of(listener, keyboard, key);
	struct p5r_server *server = keyboard->server;
	struct wlr_keyboard_key_event *event = data;
	struct wlr_seat *seat = server->seat;

	/* Pass keys through.  The compositor deliberately reserves no
	 * shortcuts: Alt+Escape and game/mod hotkeys must reach the client
	 * unchanged.  Quit by exiting the game (or killing this process)
	 * instead.
	 *
	 * Alt+Tab is the exception.  The host compositor handles it as usual
	 * and normally never forwards the chord, but if a host does send it,
	 * drop Tab while Alt is held so the game never sees Alt+Tab. */
	if (event->keycode == KEY_TAB) {
		if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
			keyboard->swallow_tab_release =
				(keyboard->wlr_keyboard->modifiers.depressed &
					WLR_MODIFIER_ALT) != 0;
			if (keyboard->swallow_tab_release) {
				return;
			}
		} else if (keyboard->swallow_tab_release) {
			keyboard->swallow_tab_release = false;
			return;
		}
	}

	wlr_seat_set_keyboard(seat, keyboard->wlr_keyboard);
	wlr_seat_keyboard_notify_key(seat, event->time_msec,
		event->keycode, event->state);
}

static void keyboard_handle_destroy(struct wl_listener *listener, void *data) {
	/* This event is raised by the keyboard base wlr_input_device to signal
	 * the destruction of the wlr_keyboard. It will no longer receive events
	 * and should be destroyed.
	 */
	struct p5r_keyboard *keyboard =
		wl_container_of(listener, keyboard, destroy);
	wl_list_remove(&keyboard->modifiers.link);
	wl_list_remove(&keyboard->key.link);
	wl_list_remove(&keyboard->destroy.link);
	wl_list_remove(&keyboard->link);
	free(keyboard);
}

static void server_new_keyboard(struct p5r_server *server,
		struct wlr_input_device *device) {
	struct wlr_keyboard *wlr_keyboard = wlr_keyboard_from_input_device(device);

	struct p5r_keyboard *keyboard = calloc(1, sizeof(*keyboard));
	keyboard->server = server;
	keyboard->wlr_keyboard = wlr_keyboard;

	/* We need to prepare an XKB keymap and assign it to the keyboard. This
	 * assumes the defaults (e.g. layout = "us"). */
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, NULL,
		XKB_KEYMAP_COMPILE_NO_FLAGS);

	wlr_keyboard_set_keymap(wlr_keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	wlr_keyboard_set_repeat_info(wlr_keyboard, 25, 600);

	/* Here we set up listeners for keyboard events. */
	keyboard->modifiers.notify = keyboard_handle_modifiers;
	wl_signal_add(&wlr_keyboard->events.modifiers, &keyboard->modifiers);
	keyboard->key.notify = keyboard_handle_key;
	wl_signal_add(&wlr_keyboard->events.key, &keyboard->key);
	keyboard->destroy.notify = keyboard_handle_destroy;
	wl_signal_add(&device->events.destroy, &keyboard->destroy);

	wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);

	/* And add the keyboard to our list of keyboards */
	wl_list_insert(&server->keyboards, &keyboard->link);
}

static void server_new_pointer(struct p5r_server *server,
		struct wlr_input_device *device) {
	/* We don't do anything special with pointers. All of our pointer handling
	 * is proxied through wlr_cursor. On another compositor, you might take this
	 * opportunity to do libinput configuration on the device to set
	 * acceleration, etc. */
	wlr_cursor_attach_input_device(server->cursor, device);
}

static void server_new_input(struct wl_listener *listener, void *data) {
	/* This event is raised by the backend when a new input device becomes
	 * available. */
	struct p5r_server *server =
		wl_container_of(listener, server, new_input);
	struct wlr_input_device *device = data;
	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		server_new_keyboard(server, device);
		break;
	case WLR_INPUT_DEVICE_POINTER:
		server_new_pointer(server, device);
		break;
	default:
		break;
	}
	/* We need to let the wlr_seat know what our capabilities are, which is
	 * communiciated to the client. In TinyWL we always have a cursor, even if
	 * there are no pointer devices, so we always include that capability. */
	uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
	if (!wl_list_empty(&server->keyboards)) {
		caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	}
	wlr_seat_set_capabilities(server->seat, caps);
}

static void seat_request_cursor(struct wl_listener *listener, void *data) {
	struct p5r_server *server = wl_container_of(
			listener, server, request_cursor);
	/* This event is raised by the seat when a client provides a cursor image */
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	struct wlr_seat_client *focused_client =
		server->seat->pointer_state.focused_client;
	/* This can be sent by any client, so we check to make sure this one is
	 * actually has pointer focus first. */
	if (focused_client == event->seat_client) {
		/* Once we've vetted the client, we can tell the cursor to use the
		 * provided surface as the cursor image. It will set the hardware cursor
		 * on the output that it's currently on and continue to do so as the
		 * cursor moves between outputs. */
		wlr_cursor_set_surface(server->cursor, event->surface,
				event->hotspot_x, event->hotspot_y);
	}
}

static void seat_pointer_focus_change(struct wl_listener *listener, void *data) {
	struct p5r_server *server = wl_container_of(
			listener, server, pointer_focus_change);
	/* This event is raised when the pointer focus is changed, including when the
	 * client is closed. We set the cursor image to its default if target surface
	 * is NULL */
	struct wlr_seat_pointer_focus_change_event *event = data;
	if (event->new_surface == NULL) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
	}
	update_pointer_constraint(server);
}

static void seat_request_set_selection(struct wl_listener *listener, void *data) {
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in p5r we always honor
	 */
	struct p5r_server *server = wl_container_of(
			listener, server, request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(server->seat, event->source, event->serial);
}

static struct p5r_toplevel *desktop_toplevel_at(
		struct p5r_server *server, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy) {
	/* This returns the topmost node in the scene at the given layout coords.
	 * We only care about surface nodes as we are specifically looking for a
	 * surface in the surface tree of a p5r_toplevel. */
	struct wlr_scene_node *node = wlr_scene_node_at(
		&server->scene->tree.node, lx, ly, sx, sy);
	if (node == NULL || node->type != WLR_SCENE_NODE_BUFFER) {
		return NULL;
	}
	struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
	struct wlr_scene_surface *scene_surface =
		wlr_scene_surface_try_from_buffer(scene_buffer);
	if (!scene_surface) {
		return NULL;
	}

	*surface = scene_surface->surface;
	/* Find the node corresponding to the p5r_toplevel at the root of this
	 * surface tree, it is the only one for which we set the data field. */
	struct wlr_scene_tree *tree = node->parent;
	while (tree != NULL && tree->node.data == NULL) {
		tree = tree->node.parent;
	}
	return tree->node.data;
}

static void warp_to_constraint_hint(struct p5r_server *server,
		struct p5r_pointer_constraint *constraint) {
	struct wlr_pointer_constraint_v1 *wlr_constraint = constraint->constraint;
	if (wlr_constraint->type != WLR_POINTER_CONSTRAINT_V1_LOCKED ||
			!wlr_constraint->current.cursor_hint.enabled) {
		return;
	}

	wlr_seat_pointer_warp(server->seat,
		wlr_constraint->current.cursor_hint.x,
		wlr_constraint->current.cursor_hint.y);
}

static void deactivate_pointer_constraint(struct p5r_server *server) {
	struct p5r_pointer_constraint *constraint = server->active_constraint;
	if (constraint == NULL) {
		return;
	}

	server->active_constraint = NULL;
	wlr_pointer_constraint_v1_send_deactivated(constraint->constraint);
	wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
}

static void activate_pointer_constraint(struct p5r_server *server,
		struct p5r_pointer_constraint *constraint) {
	if (server->active_constraint == constraint) {
		return;
	}

	deactivate_pointer_constraint(server);
	server->active_constraint = constraint;
	if (constraint->constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
		wlr_cursor_unset_image(server->cursor);
		warp_to_constraint_hint(server, constraint);
	}
	wlr_pointer_constraint_v1_send_activated(constraint->constraint);
}

static void update_pointer_constraint(struct p5r_server *server) {
	struct wlr_surface *surface = server->seat->keyboard_state.focused_surface;
	if (surface == NULL) {
		surface = server->seat->pointer_state.focused_surface;
	}
	struct wlr_pointer_constraint_v1 *wlr_constraint =
		wlr_pointer_constraints_v1_constraint_for_surface(
			server->pointer_constraints, surface, server->seat);
	if (wlr_constraint == NULL) {
		deactivate_pointer_constraint(server);
		return;
	}

	activate_pointer_constraint(server, wlr_constraint->data);
}

static void handle_pointer_constraint_set_region(struct wl_listener *listener,
		void *data) {
	(void)data;
	struct p5r_pointer_constraint *constraint =
		wl_container_of(listener, constraint, set_region);
	if (constraint->server->active_constraint == constraint) {
		warp_to_constraint_hint(constraint->server, constraint);
	}
}

static void handle_pointer_constraint_destroy(struct wl_listener *listener,
		void *data) {
	(void)data;
	struct p5r_pointer_constraint *constraint =
		wl_container_of(listener, constraint, destroy);
	struct p5r_server *server = constraint->server;

	wl_list_remove(&constraint->set_region.link);
	wl_list_remove(&constraint->destroy.link);
	if (server->active_constraint == constraint) {
		server->active_constraint = NULL;
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
	}
	free(constraint);
}

static void handle_new_pointer_constraint(struct wl_listener *listener,
		void *data) {
	struct p5r_server *server =
		wl_container_of(listener, server, new_constraint);
	struct wlr_pointer_constraint_v1 *wlr_constraint = data;
	struct p5r_pointer_constraint *constraint =
		calloc(1, sizeof(*constraint));
	if (constraint == NULL) {
		return;
	}

	constraint->server = server;
	constraint->constraint = wlr_constraint;
	wlr_constraint->data = constraint;
	constraint->set_region.notify = handle_pointer_constraint_set_region;
	wl_signal_add(&wlr_constraint->events.set_region, &constraint->set_region);
	constraint->destroy.notify = handle_pointer_constraint_destroy;
	wl_signal_add(&wlr_constraint->events.destroy, &constraint->destroy);

	update_pointer_constraint(server);
}

static void reset_cursor_mode(struct p5r_server *server) {
	/* Reset the cursor mode to passthrough. */
	server->cursor_mode = P5R_CURSOR_PASSTHROUGH;
	server->grabbed_toplevel = NULL;
}

static void process_cursor_move(struct p5r_server *server) {
	/* Move the grabbed toplevel to the new position. */
	struct p5r_toplevel *toplevel = server->grabbed_toplevel;
	wlr_scene_node_set_position(&toplevel->scene_tree->node,
		server->cursor->x - server->grab_x,
		server->cursor->y - server->grab_y);
}

static void process_cursor_resize(struct p5r_server *server) {
	/*
	 * Resizing the grabbed toplevel can be a little bit complicated, because we
	 * could be resizing from any corner or edge. This not only resizes the
	 * toplevel on one or two axes, but can also move the toplevel if you resize
	 * from the top or left edges (or top-left corner).
	 *
	 * Note that some shortcuts are taken here. In a more fleshed-out
	 * compositor, you'd wait for the client to prepare a buffer at the new
	 * size, then commit any movement that was prepared.
	 */
	struct p5r_toplevel *toplevel = server->grabbed_toplevel;
	double border_x = server->cursor->x - server->grab_x;
	double border_y = server->cursor->y - server->grab_y;
	int new_left = server->grab_geobox.x;
	int new_right = server->grab_geobox.x + server->grab_geobox.width;
	int new_top = server->grab_geobox.y;
	int new_bottom = server->grab_geobox.y + server->grab_geobox.height;

	if (server->resize_edges & WLR_EDGE_TOP) {
		new_top = border_y;
		if (new_top >= new_bottom) {
			new_top = new_bottom - 1;
		}
	} else if (server->resize_edges & WLR_EDGE_BOTTOM) {
		new_bottom = border_y;
		if (new_bottom <= new_top) {
			new_bottom = new_top + 1;
		}
	}
	if (server->resize_edges & WLR_EDGE_LEFT) {
		new_left = border_x;
		if (new_left >= new_right) {
			new_left = new_right - 1;
		}
	} else if (server->resize_edges & WLR_EDGE_RIGHT) {
		new_right = border_x;
		if (new_right <= new_left) {
			new_right = new_left + 1;
		}
	}

	struct wlr_box *geo_box = &toplevel->xdg_toplevel->base->geometry;
	wlr_scene_node_set_position(&toplevel->scene_tree->node,
		new_left - geo_box->x, new_top - geo_box->y);

	int new_width = new_right - new_left;
	int new_height = new_bottom - new_top;
	wlr_xdg_toplevel_set_size(toplevel->xdg_toplevel, new_width, new_height);
}

static void process_cursor_motion(struct p5r_server *server, uint32_t time,
		struct wlr_input_device *device, double dx, double dy) {
	/* If the mode is non-passthrough, delegate to those functions. */
	if (server->cursor_mode == P5R_CURSOR_MOVE) {
		process_cursor_move(server);
		return;
	} else if (server->cursor_mode == P5R_CURSOR_RESIZE) {
		process_cursor_resize(server);
		return;
	}

	struct wlr_seat *seat = server->seat;
	struct p5r_pointer_constraint *active = server->active_constraint;
	struct wlr_pointer_constraint_v1 *constraint =
		active != NULL ? active->constraint : NULL;

	if (constraint != NULL &&
			constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
		/* Locked pointers must not move the visible cursor. The relative
		 * pointer event was already sent by the caller. */
		return;
	}

	if (constraint != NULL &&
			constraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED &&
			!pixman_region32_empty(&constraint->region)) {
		double sx = seat->pointer_state.sx;
		double sy = seat->pointer_state.sy;
		double confined_x, confined_y;
		if (!wlr_region_confine(&constraint->region, sx, sy,
				sx + dx, sy + dy, &confined_x, &confined_y)) {
			wlr_seat_pointer_notify_frame(seat);
			return;
		}
		dx = confined_x - sx;
		dy = confined_y - sy;
	}

	/* Otherwise, find the toplevel under the pointer and send the event along. */
	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct p5r_toplevel *toplevel = desktop_toplevel_at(server,
			server->cursor->x + dx, server->cursor->y + dy, &surface, &sx, &sy);
	if (!toplevel) {
		/* If there's no toplevel under the cursor, set the cursor image to a
		 * default. This is what makes the cursor image appear when you move it
		 * around the screen, not over any toplevels. */
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
	}
	wlr_cursor_move(server->cursor, device, dx, dy);
	if (surface) {
		/*
		 * Send pointer enter and motion events.
		 *
		 * The enter event gives the surface "pointer focus", which is distinct
		 * from keyboard focus. You get pointer focus by moving the pointer over
		 * a window.
		 *
		 * Note that wlroots will avoid sending duplicate enter/motion events if
		 * the surface has already has pointer focus or if the client is already
		 * aware of the coordinates passed.
		 */
		wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
		wlr_seat_pointer_notify_motion(seat, time, sx, sy);
	} else {
		/* Clear pointer focus so future button events and such are not sent to
		 * the last client to have the cursor over it. */
		wlr_seat_pointer_clear_focus(seat);
	}
}

static void server_cursor_motion(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits a _relative_
	 * pointer motion event (i.e. a delta) */
	struct p5r_server *server =
		wl_container_of(listener, server, cursor_motion);
	struct wlr_pointer_motion_event *event = data;
	/* Relative motion is independent of pointer constraints. Xwayland uses it
	 * for raw mouse input even while it confines the cursor to a clipping
	 * window, which is how Wine implements captured mouse look in games. */
	wlr_relative_pointer_manager_v1_send_relative_motion(
		server->relative_pointer_manager, server->seat,
		(uint64_t)event->time_msec * 1000,
		event->delta_x, event->delta_y,
		event->unaccel_dx, event->unaccel_dy);
	/* The cursor doesn't move unless we tell it to. The cursor automatically
	 * handles constraining the motion to the output layout, as well as any
	 * special configuration applied for the specific input device which
	 * generated the event. You can pass NULL for the device if you want to move
	 * the cursor around without any input. */
	process_cursor_motion(server, event->time_msec, &event->pointer->base,
		event->delta_x, event->delta_y);
}

static void server_cursor_motion_absolute(
		struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits an _absolute_
	 * motion event, from 0..1 on each axis. This happens, for example, when
	 * wlroots is running under a Wayland window rather than KMS+DRM, and you
	 * move the mouse over the window. You could enter the window from any edge,
	 * so we have to warp the mouse there. There is also some hardware which
	 * emits these events. */
	struct p5r_server *server =
		wl_container_of(listener, server, cursor_motion_absolute);
	struct wlr_pointer_motion_absolute_event *event = data;
	wlr_cursor_warp_absolute(server->cursor, &event->pointer->base, event->x,
		event->y);
	process_cursor_motion(server, event->time_msec, &event->pointer->base,
		0, 0);
}

static void server_cursor_button(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits a button
	 * event. */
	struct p5r_server *server =
		wl_container_of(listener, server, cursor_button);
	struct wlr_pointer_button_event *event = data;
	/* Notify the client with pointer focus that a button press has occurred */
	wlr_seat_pointer_notify_button(server->seat,
			event->time_msec, event->button, event->state);
	if (event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		/* If you released any buttons, we exit interactive move/resize mode. */
		reset_cursor_mode(server);
	} else {
		/* Focus that client if the button was _pressed_ */
		double sx, sy;
		struct wlr_surface *surface = NULL;
		struct p5r_toplevel *toplevel = desktop_toplevel_at(server,
				server->cursor->x, server->cursor->y, &surface, &sx, &sy);
		focus_toplevel(toplevel);
	}
}

static void server_cursor_axis(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits an axis event,
	 * for example when you move the scroll wheel. */
	struct p5r_server *server =
		wl_container_of(listener, server, cursor_axis);
	struct wlr_pointer_axis_event *event = data;
	/* Notify the client with pointer focus of the axis event. */
	wlr_seat_pointer_notify_axis(server->seat,
			event->time_msec, event->orientation, event->delta,
			event->delta_discrete, event->source, event->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits an frame
	 * event. Frame events are sent after regular pointer events to group
	 * multiple events together. For instance, two axis events may happen at the
	 * same time, in which case a frame event won't be sent in between. */
	struct p5r_server *server =
		wl_container_of(listener, server, cursor_frame);
	/* Notify the client with pointer focus of the frame event. */
	wlr_seat_pointer_notify_frame(server->seat);
}

static void output_frame(struct wl_listener *listener, void *data) {
	/* This function is called every time an output is ready to display a frame,
	 * generally at the output's refresh rate (e.g. 60Hz). */
	struct p5r_output *output = wl_container_of(listener, output, frame);
	struct wlr_scene *scene = output->server->scene;

	struct wlr_scene_output *scene_output = wlr_scene_get_scene_output(
		scene, output->wlr_output);

	/* Screencopy reads the frame that is committed in response to its
	 * request.  With damage tracking, that forced frame can reuse a buffer
	 * whose untouched regions hold an older frame.  A full damage pass keeps
	 * captured frames self-consistent (and is cheap for a fullscreen game). */
	if (getenv("P5R_SCALER_FULL_DAMAGE") != NULL) {
		wlr_damage_ring_add_whole(&scene_output->damage_ring);
	}

	/* Render the scene if needed and commit the output */
	wlr_scene_output_commit(scene_output, NULL);

	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(scene_output, &now);
}

static void output_request_state(struct wl_listener *listener, void *data) {
	/* This function is called when the backend requests a new state for
	 * the output. For example, Wayland and X11 backends request a new mode
	 * when the output window is resized. */
	struct p5r_output *output = wl_container_of(listener, output, request_state);
	const struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(output->wlr_output, event->state);
}

/*
 * Keep the logical size of the nested output pinned to render_width x
 * render_height.  The host window is smaller than that, so the output scale
 * becomes < 1 and wlroots' scene renderer samples the clients' buffers down
 * into the real surface.  This is the same single-pass linear downscale that
 * gamescope performs by default.
 */
static void output_update_scale(struct p5r_output *output) {
	struct p5r_server *server = output->server;
	struct wlr_output *wlr_output = output->wlr_output;

	if (output->adjusting_scale || server->render_width <= 0 ||
			server->render_height <= 0 ||
			wlr_output->width <= 0 || wlr_output->height <= 0) {
		return;
	}

	float scale_x = (float)wlr_output->width / (float)server->render_width;
	float scale_y = (float)wlr_output->height / (float)server->render_height;
	float scale = scale_x < scale_y ? scale_x : scale_y;
	if (scale <= 0.0f) {
		return;
	}
	if (fabsf(wlr_output->scale - scale) < 0.001f) {
		return;
	}

	wlr_log(WLR_INFO, "output %s: %dx%d at scale %.4f (logical %dx%d)",
		wlr_output->name, wlr_output->width, wlr_output->height, scale,
		(int)lroundf(wlr_output->width / scale),
		(int)lroundf(wlr_output->height / scale));

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_scale(&state, scale);
	output->adjusting_scale = true;
	wlr_output_commit_state(wlr_output, &state);
	output->adjusting_scale = false;
	wlr_output_state_finish(&state);
}

static void output_handle_commit(struct wl_listener *listener, void *data) {
	struct p5r_output *output = wl_container_of(listener, output, commit);
	struct wlr_output_event_commit *event = data;

	/* Only the physical window size matters here. Ignore our own scale
	 * commits, otherwise this would recurse. */
	if (!(event->state->committed & WLR_OUTPUT_STATE_MODE)) {
		return;
	}
	output_update_scale(output);
}

static void output_destroy(struct wl_listener *listener, void *data) {
	struct p5r_output *output = wl_container_of(listener, output, destroy);
	struct p5r_server *server = output->server;

	wl_list_remove(&output->frame.link);
	wl_list_remove(&output->request_state.link);
	wl_list_remove(&output->commit.link);
	wl_list_remove(&output->destroy.link);
	wl_list_remove(&output->link);
	free(output);

	/* The host closed our window (or the output went away). There is
	 * nothing left to render to, so exit. */
	if (wl_list_empty(&server->outputs)) {
		wlr_log(WLR_INFO, "no outputs left, shutting down");
		wl_display_terminate(server->wl_display);
	}
}

static void server_new_output(struct wl_listener *listener, void *data) {
	/* This event is raised by the backend when a new output (aka a display or
	 * monitor) becomes available. */
	struct p5r_server *server =
		wl_container_of(listener, server, new_output);
	struct wlr_output *wlr_output = data;

	/* Configures the output created by the backend to use our allocator
	 * and our renderer. Must be done once, before committing the output */
	wlr_output_init_render(wlr_output, server->allocator, server->renderer);

	/* The output may be disabled, switch it on. */
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);

	/* Some backends don't have modes. DRM+KMS does, and we need to set a mode
	 * before we can use the output. The mode is a tuple of (width, height,
	 * refresh rate), and each monitor supports only a specific set of modes. We
	 * just pick the monitor's preferred mode, a more sophisticated compositor
	 * would let the user configure it. */
	struct wlr_output_mode *mode = wlr_output_preferred_mode(wlr_output);
	if (mode != NULL) {
		wlr_output_state_set_mode(&state, mode);
	}

	/* Atomically applies the new output state. */
	wlr_output_commit_state(wlr_output, &state);
	wlr_output_state_finish(&state);

	/* Allocates and configures our state for this output */
	struct p5r_output *output = calloc(1, sizeof(*output));
	output->wlr_output = wlr_output;
	output->server = server;

	/* Sets up a listener for the frame event. */
	output->frame.notify = output_frame;
	wl_signal_add(&wlr_output->events.frame, &output->frame);

	/* Sets up a listener for the state request event. */
	output->request_state.notify = output_request_state;
	wl_signal_add(&wlr_output->events.request_state, &output->request_state);

	/* Recompute the output scale whenever the nested window changes size. */
	output->commit.notify = output_handle_commit;
	wl_signal_add(&wlr_output->events.commit, &output->commit);

	/* Sets up a listener for the destroy event. */
	output->destroy.notify = output_destroy;
	wl_signal_add(&wlr_output->events.destroy, &output->destroy);

	wl_list_insert(&server->outputs, &output->link);

	/* Adds this to the output layout. The add_auto function arranges outputs
	 * from left-to-right in the order they appear. A more sophisticated
	 * compositor would let the user configure the arrangement of outputs in the
	 * layout.
	 *
	 * The output layout utility automatically adds a wl_output global to the
	 * display, which Wayland clients can see to find out information about the
	 * output (such as DPI, scale factor, manufacturer, etc).
	 */
	struct wlr_output_layout_output *l_output = wlr_output_layout_add_auto(server->output_layout,
		wlr_output);
	struct wlr_scene_output *scene_output = wlr_scene_output_create(server->scene, wlr_output);
	wlr_scene_output_layout_add_output(server->scene_layout, l_output, scene_output);
	output->layout_output = l_output;
	output->scene_output = scene_output;

	if (wlr_output_is_wl(wlr_output)) {
		wlr_wl_output_set_title(wlr_output, "p5r-linux-scaler");
		wlr_wl_output_set_app_id(wlr_output, "p5r-linux-scaler");
	}

	/* Pin the logical size to the requested render size. */
	output_update_scale(output);

	/* If the host accepts it, take over the whole screen. The logical size
	 * stays at the render size thanks to output_update_scale(). */
	if (server->fullscreen && wlr_output_is_wl(wlr_output)) {
		wlr_wl_output_set_fullscreen(wlr_output, true);
	}
}

static void xdg_toplevel_map(struct wl_listener *listener, void *data) {
	/* Called when the surface is mapped, or ready to display on-screen. */
	struct p5r_toplevel *toplevel = wl_container_of(listener, toplevel, map);

	wl_list_insert(&toplevel->server->toplevels, &toplevel->link);

	struct wlr_box *geo = &toplevel->xdg_toplevel->base->geometry;
	wlr_log(WLR_INFO, "toplevel mapped at %dx%d", geo->width, geo->height);

	focus_toplevel(toplevel);
}

static void xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
	/* Called when the surface is unmapped, and should no longer be shown. */
	struct p5r_toplevel *toplevel = wl_container_of(listener, toplevel, unmap);

	/* Reset the cursor mode if the grabbed toplevel was unmapped. */
	if (toplevel == toplevel->server->grabbed_toplevel) {
		reset_cursor_mode(toplevel->server);
	}

	wl_list_remove(&toplevel->link);
}

static void xdg_toplevel_commit(struct wl_listener *listener, void *data) {
	/* Called when a new surface state is committed. */
	struct p5r_toplevel *toplevel = wl_container_of(listener, toplevel, commit);

	if (toplevel->xdg_toplevel->base->initial_commit) {
		/* When an xdg_surface performs an initial commit, the compositor must
		 * reply with a configure so the client can map the surface. p5r
		 * configures the xdg_toplevel with 0,0 size to let the client pick the
		 * dimensions itself. */
		wlr_xdg_toplevel_set_size(toplevel->xdg_toplevel, 0, 0);
	}
}

static void xdg_toplevel_destroy(struct wl_listener *listener, void *data) {
	/* Called when the xdg_toplevel is destroyed. */
	struct p5r_toplevel *toplevel = wl_container_of(listener, toplevel, destroy);

	wl_list_remove(&toplevel->map.link);
	wl_list_remove(&toplevel->unmap.link);
	wl_list_remove(&toplevel->commit.link);
	wl_list_remove(&toplevel->destroy.link);
	wl_list_remove(&toplevel->request_move.link);
	wl_list_remove(&toplevel->request_resize.link);
	wl_list_remove(&toplevel->request_maximize.link);
	wl_list_remove(&toplevel->request_fullscreen.link);

	free(toplevel);
}

static void begin_interactive(struct p5r_toplevel *toplevel,
		enum p5r_cursor_mode mode, uint32_t edges) {
	/* This function sets up an interactive move or resize operation, where the
	 * compositor stops propagating pointer events to clients and instead
	 * consumes them itself, to move or resize windows. */
	struct p5r_server *server = toplevel->server;

	server->grabbed_toplevel = toplevel;
	server->cursor_mode = mode;

	if (mode == P5R_CURSOR_MOVE) {
		server->grab_x = server->cursor->x - toplevel->scene_tree->node.x;
		server->grab_y = server->cursor->y - toplevel->scene_tree->node.y;
	} else {
		struct wlr_box *geo_box = &toplevel->xdg_toplevel->base->geometry;

		double border_x = (toplevel->scene_tree->node.x + geo_box->x) +
			((edges & WLR_EDGE_RIGHT) ? geo_box->width : 0);
		double border_y = (toplevel->scene_tree->node.y + geo_box->y) +
			((edges & WLR_EDGE_BOTTOM) ? geo_box->height : 0);
		server->grab_x = server->cursor->x - border_x;
		server->grab_y = server->cursor->y - border_y;

		server->grab_geobox = *geo_box;
		server->grab_geobox.x += toplevel->scene_tree->node.x;
		server->grab_geobox.y += toplevel->scene_tree->node.y;

		server->resize_edges = edges;
	}
}

static void xdg_toplevel_request_move(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a client would like to begin an interactive
	 * move, typically because the user clicked on their client-side
	 * decorations. Note that a more sophisticated compositor should check the
	 * provided serial against a list of button press serials sent to this
	 * client, to prevent the client from requesting this whenever they want. */
	struct p5r_toplevel *toplevel = wl_container_of(listener, toplevel, request_move);
	begin_interactive(toplevel, P5R_CURSOR_MOVE, 0);
}

static void xdg_toplevel_request_resize(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a client would like to begin an interactive
	 * resize, typically because the user clicked on their client-side
	 * decorations. Note that a more sophisticated compositor should check the
	 * provided serial against a list of button press serials sent to this
	 * client, to prevent the client from requesting this whenever they want. */
	struct wlr_xdg_toplevel_resize_event *event = data;
	struct p5r_toplevel *toplevel = wl_container_of(listener, toplevel, request_resize);
	begin_interactive(toplevel, P5R_CURSOR_RESIZE, event->edges);
}

static void xdg_toplevel_request_maximize(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a client would like to maximize itself,
	 * typically because the user clicked on the maximize button on client-side
	 * decorations. p5r doesn't support maximization, but to conform to
	 * xdg-shell protocol we still must send a configure.
	 * wlr_xdg_surface_schedule_configure() is used to send an empty reply.
	 * However, if the request was sent before an initial commit, we don't do
	 * anything and let the client finish the initial surface setup. */
	struct p5r_toplevel *toplevel =
		wl_container_of(listener, toplevel, request_maximize);
	if (toplevel->xdg_toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(toplevel->xdg_toplevel->base);
	}
}

static void xdg_toplevel_request_fullscreen(
		struct wl_listener *listener, void *data) {
	/* Just as with request_maximize, we must send a configure here. */
	struct p5r_toplevel *toplevel =
		wl_container_of(listener, toplevel, request_fullscreen);
	if (toplevel->xdg_toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(toplevel->xdg_toplevel->base);
	}
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
	/* This event is raised when a client creates a new toplevel (application window). */
	struct p5r_server *server = wl_container_of(listener, server, new_xdg_toplevel);
	struct wlr_xdg_toplevel *xdg_toplevel = data;

	/* Allocate a p5r_toplevel for this surface */
	struct p5r_toplevel *toplevel = calloc(1, sizeof(*toplevel));
	toplevel->server = server;
	toplevel->xdg_toplevel = xdg_toplevel;
	toplevel->scene_tree =
		wlr_scene_xdg_surface_create(&toplevel->server->scene->tree, xdg_toplevel->base);
	toplevel->scene_tree->node.data = toplevel;
	xdg_toplevel->base->data = toplevel->scene_tree;

	/* Listen to the various events it can emit */
	toplevel->map.notify = xdg_toplevel_map;
	wl_signal_add(&xdg_toplevel->base->surface->events.map, &toplevel->map);
	toplevel->unmap.notify = xdg_toplevel_unmap;
	wl_signal_add(&xdg_toplevel->base->surface->events.unmap, &toplevel->unmap);
	toplevel->commit.notify = xdg_toplevel_commit;
	wl_signal_add(&xdg_toplevel->base->surface->events.commit, &toplevel->commit);

	toplevel->destroy.notify = xdg_toplevel_destroy;
	wl_signal_add(&xdg_toplevel->events.destroy, &toplevel->destroy);

	/* cotd */
	toplevel->request_move.notify = xdg_toplevel_request_move;
	wl_signal_add(&xdg_toplevel->events.request_move, &toplevel->request_move);
	toplevel->request_resize.notify = xdg_toplevel_request_resize;
	wl_signal_add(&xdg_toplevel->events.request_resize, &toplevel->request_resize);
	toplevel->request_maximize.notify = xdg_toplevel_request_maximize;
	wl_signal_add(&xdg_toplevel->events.request_maximize, &toplevel->request_maximize);
	toplevel->request_fullscreen.notify = xdg_toplevel_request_fullscreen;
	wl_signal_add(&xdg_toplevel->events.request_fullscreen, &toplevel->request_fullscreen);
}

static void xdg_popup_commit(struct wl_listener *listener, void *data) {
	/* Called when a new surface state is committed. */
	struct p5r_popup *popup = wl_container_of(listener, popup, commit);

	if (popup->xdg_popup->base->initial_commit) {
		/* When an xdg_surface performs an initial commit, the compositor must
		 * reply with a configure so the client can map the surface.
		 * p5r sends an empty configure. A more sophisticated compositor
		 * might change an xdg_popup's geometry to ensure it's not positioned
		 * off-screen, for example. */
		wlr_xdg_surface_schedule_configure(popup->xdg_popup->base);
	}
}

static void xdg_popup_destroy(struct wl_listener *listener, void *data) {
	/* Called when the xdg_popup is destroyed. */
	struct p5r_popup *popup = wl_container_of(listener, popup, destroy);

	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->destroy.link);

	free(popup);
}

static void server_new_xdg_popup(struct wl_listener *listener, void *data) {
	/* This event is raised when a client creates a new popup. */
	struct wlr_xdg_popup *xdg_popup = data;

	struct p5r_popup *popup = calloc(1, sizeof(*popup));
	popup->xdg_popup = xdg_popup;

	/* We must add xdg popups to the scene graph so they get rendered. The
	 * wlroots scene graph provides a helper for this, but to use it we must
	 * provide the proper parent scene node of the xdg popup. To enable this,
	 * we always set the user data field of xdg_surfaces to the corresponding
	 * scene node. */
	struct wlr_xdg_surface *parent = wlr_xdg_surface_try_from_wlr_surface(xdg_popup->parent);
	assert(parent != NULL);
	struct wlr_scene_tree *parent_tree = parent->data;
	xdg_popup->base->data = wlr_scene_xdg_surface_create(parent_tree, xdg_popup->base);

	popup->commit.notify = xdg_popup_commit;
	wl_signal_add(&xdg_popup->base->surface->events.commit, &popup->commit);

	popup->destroy.notify = xdg_popup_destroy;
	wl_signal_add(&xdg_popup->events.destroy, &popup->destroy);
}

static bool is_env_assignment(const char *s) {
	const char *eq = strchr(s, '=');
	if (eq == NULL || eq == s) {
		return false;
	}
	for (const char *p = s; p < eq; p++) {
		bool alpha = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			*p == '_';
		bool digit = *p >= '0' && *p <= '9';
		if (!alpha && !(digit && p != s)) {
			return false;
		}
	}
	return true;
}

static void run_startup_command(struct p5r_server *server) {
	if (server->cmd_argc <= 0 && server->startup_cmd == NULL) {
		return;
	}

	pid_t pid = fork();
	if (pid == 0) {
		setpgid(0, 0);
		if (server->cmd_argc > 0) {
			int i = 0;
			while (i < server->cmd_argc &&
					is_env_assignment(server->cmd_argv[i])) {
				char *assignment = server->cmd_argv[i];
				char *eq = strchr(assignment, '=');
				*eq = '\0';
				setenv(assignment, eq + 1, 1);
				*eq = '=';
				i++;
			}
			if (i < server->cmd_argc) {
				execvp(server->cmd_argv[i], &server->cmd_argv[i]);
			}
		} else {
			execl("/bin/sh", "sh", "-c", server->startup_cmd, (char *)NULL);
		}
		_exit(127);
	}
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "failed to fork startup command");
		wl_display_terminate(server->wl_display);
		return;
	}

	setpgid(pid, pid);
	server->startup_pid = pid;
	wlr_log(WLR_INFO, "started startup command as pid %d", (int)pid);
}

static int handle_xwayland_ready(int fd, uint32_t mask, void *data) {
	struct p5r_server *server = data;
	char buf[64];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
			return 0;
		}
		wlr_log(WLR_ERROR, "Xwayland did not report a display number");
		goto fail;
	}
	buf[n] = '\0';

	int display = atoi(buf);
	if (display <= 0) {
		wlr_log(WLR_ERROR, "invalid Xwayland display number '%s'", buf);
		goto fail;
	}

	char display_str[32];
	snprintf(display_str, sizeof(display_str), ":%d", display);
	setenv("DISPLAY", display_str, true);

	/* Gamescope advertises the nested X display to Steam this way. Steam uses
	 * it to attach its overlay and Steam Input virtual controller to the game
	 * instead of to the parent session's Xwayland. Without this, Proton never
	 * sees a Steam controller even though the physical pad is present. */
	setenv("STEAM_GAME_DISPLAY_0", display_str, true);
	setenv("STEAM_MULTIPLE_XWAYLANDS", "1", false);
	setenv("XDG_CURRENT_DESKTOP", "gamescope", true);
	setenv("SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS", "0", false);
	setenv("XWAYLAND_FORCE_ENABLE_EXTRA_MODES", "1", false);
	if (server->wayland_display_name != NULL) {
		setenv("GAMESCOPE_WAYLAND_DISPLAY",
			server->wayland_display_name, true);
	}

	wlr_log(WLR_INFO, "Xwayland ready on DISPLAY=%s", display_str);

	/* Gamescope does not forward gamepads itself. It gives Steam Input and
	 * Wine a real X11 window-manager focus identity: _NET_ACTIVE_WINDOW,
	 * STEAM_GAME, STEAM_INPUT_FOCUS, and the GAMESCOPE_FOCUSED_* properties.
	 * Do the same before the game starts, otherwise rootful Xwayland has no
	 * WM and controller focus stays with the host. */
	server->xwm = p5r_xwm_create(
		wl_display_get_event_loop(server->wl_display), display_str);
	if (server->xwm == NULL) {
		wlr_log(WLR_ERROR, "continuing without an X11 window manager");
	} else {
		p5r_xwm_set_steam_input(server->xwm, server->steam_input);
	}

	run_startup_command(server);
	goto done;

fail:
	wl_display_terminate(server->wl_display);

done:
	wl_event_source_remove(server->xwayland_source);
	server->xwayland_source = NULL;
	close(fd);
	return 0;
}

static void spawn_xwayland(struct p5r_server *server) {
	int fds[2];
	if (pipe(fds) != 0) {
		wlr_log_errno(WLR_ERROR, "failed to create Xwayland pipe");
		wl_display_terminate(server->wl_display);
		return;
	}

	pid_t pid = fork();
	if (pid == 0) {
		close(fds[0]);

		char displayfd[16];
		snprintf(displayfd, sizeof(displayfd), "%d", fds[1]);
		char geometry[64];
		snprintf(geometry, sizeof(geometry), "%dx%d",
			server->render_width, server->render_height);

		/* Rootful Xwayland with -geometry gives us a fixed-size X screen
		 * that matches the render size.  (Without it Xwayland falls back
		 * to a 640x480 default window.)  The current mode is always the
		 * requested render size; see README for the extra RandR modes
		 * that Xwayland advertises in this mode. */
		execlp("Xwayland", "Xwayland",
			"-displayfd", displayfd,
			"-geometry", geometry,
			"-nolisten", "tcp",
			(char *)NULL);
		_exit(127);
	}
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "failed to fork Xwayland");
		close(fds[0]);
		close(fds[1]);
		wl_display_terminate(server->wl_display);
		return;
	}

	server->xwayland_pid = pid;
	close(fds[1]);

	server->xwayland_source = wl_event_loop_add_fd(
		wl_display_get_event_loop(server->wl_display),
		fds[0], WL_EVENT_READABLE, handle_xwayland_ready, server);
	if (server->xwayland_source == NULL) {
		wlr_log(WLR_ERROR, "failed to add Xwayland event source");
		close(fds[0]);
		wl_display_terminate(server->wl_display);
	}
}

static int handle_terminate_signal(int sig, void *data) {
	struct p5r_server *server = data;
	server->exit_status = 128 + sig;
	wl_display_terminate(server->wl_display);
	return 0;
}

/*
 * If Xwayland dies on its own (crash, or the last X client exits in some
 * configurations) there is nothing useful left to display, so shut down
 * instead of leaving an empty compositor running.
 */
static void set_exit_status(struct p5r_server *server, int status) {
	if (WIFEXITED(status)) {
		server->exit_status = WEXITSTATUS(status);
	} else if (WIFSIGNALED(status)) {
		server->exit_status = 128 + WTERMSIG(status);
	}
}

/*
 * Reap any child that exited.  The startup command and Xwayland are the only
 * children we track; anything else (e.g. helpers spawned by the startup
 * command) is simply reaped.
 *
 * The startup command must be tracked with waitpid(), not with an inherited
 * pipe: Steam's steam-launch-wrapper marks every inherited fd close-on-exec
 * before exec'ing, which would make a pipe report EOF long before the game
 * actually exits.
 */
static int handle_child_exit(int sig, void *data) {
	struct p5r_server *server = data;

	for (;;) {
		int status = 0;
		pid_t pid = waitpid(-1, &status, WNOHANG);
		if (pid == 0) {
			break;
		}
		if (pid < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}

		if (pid == server->xwayland_pid) {
			server->xwayland_pid = -1;
			server->exit_status = 1;
			wlr_log(WLR_INFO, "Xwayland exited, shutting down");
			wl_display_terminate(server->wl_display);
		} else if (pid == server->startup_pid) {
			server->startup_pid = -1;
			set_exit_status(server, status);
			wlr_log(WLR_INFO, "startup command exited, shutting down");
			wl_display_terminate(server->wl_display);
		}
	}
	return 0;
}

static bool reap_with_timeout(pid_t pid, int timeout_ms) {
	struct timespec delay = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
	int iterations = timeout_ms / 10;
	for (int i = 0; i < iterations; i++) {
		pid_t ret = waitpid(pid, NULL, WNOHANG);
		if (ret == pid || (ret < 0 && errno == ECHILD)) {
			return true;
		}
		nanosleep(&delay, NULL);
	}
	return false;
}

static void shutdown_startup(struct p5r_server *server) {
	if (server->startup_pid <= 0) {
		return;
	}

	pid_t pid = server->startup_pid;
	server->startup_pid = -1;

	kill(-pid, SIGTERM);
	kill(pid, SIGTERM);
	if (!reap_with_timeout(pid, 1000)) {
		kill(-pid, SIGKILL);
		kill(pid, SIGKILL);
		reap_with_timeout(pid, 1000);
	}
}

static void shutdown_xwayland(struct p5r_server *server) {
	if (server->xwayland_pid <= 0) {
		return;
	}

	pid_t pid = server->xwayland_pid;
	server->xwayland_pid = -1;

	kill(pid, SIGTERM);
	if (!reap_with_timeout(pid, 500)) {
		kill(pid, SIGKILL);
		reap_with_timeout(pid, 500);
	}
}

static void usage(const char *argv0) {
	printf("Usage: %s [options]\n"
		"  -W, --render-width N    internal render width (default 3840)\n"
		"  -H, --render-height N   internal render height (default 2160)\n"
		"  -f, --fullscreen        fullscreen nested window (default)\n"
		"  -w, --windowed          do not fullscreen the nested window\n"
		"  -x, --xwayland          launch a rootful 4K Xwayland (default)\n"
		"  -X, --no-xwayland       do not launch Xwayland\n"
		"  -s, --startup CMD       command to run once the display is ready\n"
		"  -h, --help              show this help\n"
		"\n"
		"Any arguments after -- are run directly (without a shell) once the\n"
		"X display is ready.  The compositor exits when that command exits.\n", argv0);
}

int main(int argc, char *argv[]) {
	wlr_log_init(WLR_INFO, NULL);

	const char *startup_cmd = NULL;
	int render_width = 3840;
	int render_height = 2160;
	bool fullscreen = true;
	bool launch_xwayland = true;

	static const struct option long_options[] = {
		{"render-width", required_argument, NULL, 'W'},
		{"render-height", required_argument, NULL, 'H'},
		{"fullscreen", no_argument, NULL, 'f'},
		{"windowed", no_argument, NULL, 'w'},
		{"xwayland", no_argument, NULL, 'x'},
		{"no-xwayland", no_argument, NULL, 'X'},
		{"startup", required_argument, NULL, 's'},
		{"help", no_argument, NULL, 'h'},
		{NULL, 0, NULL, 0},
	};

	int c;
	while ((c = getopt_long(argc, argv, "W:H:fwXxs:h", long_options, NULL)) != -1) {
		switch (c) {
		case 'W':
			render_width = atoi(optarg);
			break;
		case 'H':
			render_height = atoi(optarg);
			break;
		case 'f':
			fullscreen = true;
			break;
		case 'w':
			fullscreen = false;
			break;
		case 'x':
			launch_xwayland = true;
			break;
		case 'X':
			launch_xwayland = false;
			break;
		case 's':
			startup_cmd = optarg;
			break;
		case 'h':
			usage(argv[0]);
			return 0;
		default:
			usage(argv[0]);
			return 1;
		}
	}
	if (optind < argc && startup_cmd != NULL) {
		fprintf(stderr, "cannot use both -s and a trailing command\n");
		return 1;
	}
	if (render_width < 320 || render_height < 240) {
		fprintf(stderr, "invalid render size %dx%d\n", render_width, render_height);
		return 1;
	}

	struct p5r_server server = {0};
	server.render_width = render_width;
	server.render_height = render_height;
	server.fullscreen = fullscreen;
	server.launch_xwayland = launch_xwayland;
	server.startup_cmd = startup_cmd;
	if (optind < argc) {
		server.cmd_argv = &argv[optind];
		server.cmd_argc = argc - optind;
	}

	/* We are a nested Wayland compositor: run on top of the current Wayland
	 * session instead of trying to take over DRM devices. */
	setenv("WLR_BACKENDS", "wayland", 0);
	setenv("WLR_RENDERER", "gles2", 0);

	/* The Wayland display is managed by libwayland. It handles accepting
	 * clients from the Unix socket, managing Wayland globals, and so on. */
	server.wl_display = wl_display_create();
	struct wl_event_loop *event_loop = wl_display_get_event_loop(server.wl_display);
	wl_event_loop_add_signal(event_loop, SIGINT, handle_terminate_signal,
		&server);
	wl_event_loop_add_signal(event_loop, SIGTERM, handle_terminate_signal,
		&server);
	wl_event_loop_add_signal(event_loop, SIGCHLD, handle_child_exit, &server);
	/* The backend is a wlroots feature which abstracts the underlying input and
	 * output hardware. The autocreate option will choose the most suitable
	 * backend based on the current environment, such as opening an X11 window
	 * if an X11 server is running. */
	server.backend = wlr_backend_autocreate(wl_display_get_event_loop(server.wl_display), NULL);
	if (server.backend == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_backend");
		return 1;
	}

	/* Autocreates a renderer, either Pixman, GLES2 or Vulkan for us. The user
	 * can also specify a renderer using the WLR_RENDERER env var.
	 * The renderer is responsible for defining the various pixel formats it
	 * supports for shared memory, this configures that for clients. */
	server.renderer = wlr_renderer_autocreate(server.backend);
	if (server.renderer == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_renderer");
		return 1;
	}

	wlr_renderer_init_wl_display(server.renderer, server.wl_display);

	/* Autocreates an allocator for us.
	 * The allocator is the bridge between the renderer and the backend. It
	 * handles the buffer creation, allowing wlroots to render onto the
	 * screen */
	server.allocator = wlr_allocator_autocreate(server.backend,
		server.renderer);
	if (server.allocator == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_allocator");
		return 1;
	}

	/* This creates some hands-off wlroots interfaces. The compositor is
	 * necessary for clients to allocate surfaces, the subcompositor allows to
	 * assign the role of subsurfaces to surfaces and the data device manager
	 * handles the clipboard. Each of these wlroots interfaces has room for you
	 * to dig your fingers in and play with their behavior if you want. Note that
	 * the clients cannot set the selection directly without compositor approval,
	 * see the handling of the request_set_selection event below.*/
	wlr_compositor_create(server.wl_display, 5, server.renderer);
	wlr_subcompositor_create(server.wl_display);
	wlr_viewporter_create(server.wl_display);
	wlr_screencopy_manager_v1_create(server.wl_display);
	wlr_data_device_manager_create(server.wl_display);

	/* Creates an output layout, which a wlroots utility for working with an
	 * arrangement of screens in a physical layout. */
	server.output_layout = wlr_output_layout_create(server.wl_display);

	/* Configure a listener to be notified when new outputs are available on the
	 * backend. */
	wl_list_init(&server.outputs);
	server.new_output.notify = server_new_output;
	wl_signal_add(&server.backend->events.new_output, &server.new_output);

	/* Create a scene graph. This is a wlroots abstraction that handles all
	 * rendering and damage tracking. All the compositor author needs to do
	 * is add things that should be rendered to the scene graph at the proper
	 * positions and then call wlr_scene_output_commit() to render a frame if
	 * necessary.
	 */
	server.scene = wlr_scene_create();
	server.scene_layout = wlr_scene_attach_output_layout(server.scene, server.output_layout);

	/* Set up xdg-shell version 3. The xdg-shell is a Wayland protocol which is
	 * used for application windows. For more detail on shells, refer to
	 * https://drewdevault.com/2018/07/29/Wayland-shells.html.
	 */
	wl_list_init(&server.toplevels);
	server.xdg_shell = wlr_xdg_shell_create(server.wl_display, 3);
	server.new_xdg_toplevel.notify = server_new_xdg_toplevel;
	wl_signal_add(&server.xdg_shell->events.new_toplevel, &server.new_xdg_toplevel);
	server.new_xdg_popup.notify = server_new_xdg_popup;
	wl_signal_add(&server.xdg_shell->events.new_popup, &server.new_xdg_popup);

	/*
	 * Creates a cursor, which is a wlroots utility for tracking the cursor
	 * image shown on screen.
	 */
	server.cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(server.cursor, server.output_layout);

	/* Creates an xcursor manager, another wlroots utility which loads up
	 * Xcursor themes to source cursor images from and makes sure that cursor
	 * images are available at all scale factors on the screen (necessary for
	 * HiDPI support). */
	server.cursor_mgr = wlr_xcursor_manager_create(NULL, 24);

	/*
	 * wlr_cursor *only* displays an image on screen. It does not move around
	 * when the pointer moves. However, we can attach input devices to it, and
	 * it will generate aggregate events for all of them. In these events, we
	 * can choose how we want to process them, forwarding them to clients and
	 * moving the cursor around. More detail on this process is described in
	 * https://drewdevault.com/2018/07/17/Input-handling-in-wlroots.html.
	 *
	 * And more comments are sprinkled throughout the notify functions above.
	 */
	server.cursor_mode = P5R_CURSOR_PASSTHROUGH;
	server.cursor_motion.notify = server_cursor_motion;
	wl_signal_add(&server.cursor->events.motion, &server.cursor_motion);
	server.cursor_motion_absolute.notify = server_cursor_motion_absolute;
	wl_signal_add(&server.cursor->events.motion_absolute,
			&server.cursor_motion_absolute);
	server.cursor_button.notify = server_cursor_button;
	wl_signal_add(&server.cursor->events.button, &server.cursor_button);
	server.cursor_axis.notify = server_cursor_axis;
	wl_signal_add(&server.cursor->events.axis, &server.cursor_axis);
	server.cursor_frame.notify = server_cursor_frame;
	wl_signal_add(&server.cursor->events.frame, &server.cursor_frame);

	/*
	 * Configures a seat, which is a single "seat" at which a user sits and
	 * operates the computer. This conceptually includes up to one keyboard,
	 * pointer, touch, and drawing tablet device. We also rig up a listener to
	 * let us know when new input devices are available on the backend.
	 */
	wl_list_init(&server.keyboards);
	server.new_input.notify = server_new_input;
	wl_signal_add(&server.backend->events.new_input, &server.new_input);
	server.seat = wlr_seat_create(server.wl_display, "seat0");
	server.request_cursor.notify = seat_request_cursor;
	wl_signal_add(&server.seat->events.request_set_cursor,
			&server.request_cursor);
	server.pointer_focus_change.notify = seat_pointer_focus_change;
	wl_signal_add(&server.seat->pointer_state.events.focus_change,
			&server.pointer_focus_change);
	server.request_set_selection.notify = seat_request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection,
			&server.request_set_selection);

	/* Pointer lock/confinement and relative motion are how Wine/Xwayland
	 * implements captured mouse input in games. Without these protocols the
	 * game only sees absolute cursor positions and mouse look stops working. */
	server.relative_pointer_manager = wlr_relative_pointer_manager_v1_create(
		server.wl_display);
	server.pointer_constraints = wlr_pointer_constraints_v1_create(
		server.wl_display);
	server.new_constraint.notify = handle_new_pointer_constraint;
	wl_signal_add(&server.pointer_constraints->events.new_constraint,
			&server.new_constraint);

	/* Add a Unix socket to the Wayland display. */
	const char *socket = wl_display_add_socket_auto(server.wl_display);
	if (!socket) {
		wlr_backend_destroy(server.backend);
		wl_display_destroy(server.wl_display);
		return 1;
	}

	/* Start the backend. This will enumerate outputs and inputs, become the DRM
	 * master, etc */
	if (!wlr_backend_start(server.backend)) {
		wlr_backend_destroy(server.backend);
		wl_display_destroy(server.wl_display);
		return 1;
	}

	/* Mirror physical gamepads into virtual devices before the game starts,
	 * so Proton can read them through the nested session. */
	server.gamepad_forwarder = p5r_gamepad_forwarder_create(
		wl_display_get_event_loop(server.wl_display));

	/* Remember the host session's display environment before replacing it
	 * with our nested display.  Steam Input pinning has to talk to the Steam
	 * client on the host, not to a new client inside this compositor. */
	server.steam_input = p5r_steam_input_create(
		wl_display_get_event_loop(server.wl_display));

	/* Set the WAYLAND_DISPLAY environment variable to our socket. */
	server.wayland_display_name = socket;
	setenv("WAYLAND_DISPLAY", socket, true);

	/* Xwayland and the startup command must inherit both WAYLAND_DISPLAY and,
	 * once it is ready, DISPLAY. */
	if (server.launch_xwayland) {
		spawn_xwayland(&server);
	} else {
		run_startup_command(&server);
	}
	/* Run the Wayland event loop. This does not return until you exit the
	 * compositor. Starting the backend rigged up all of the necessary event
	 * loop configuration to listen to libinput events, DRM events, generate
	 * frame events at the refresh rate, and so on. */
	wlr_log(WLR_INFO, "Running Wayland compositor on WAYLAND_DISPLAY=%s",
			socket);
	wl_display_run(server.wl_display);


	/* Once wl_display_run returns, we destroy all clients then shut down the
	 * server. Closing the Wayland connection usually makes Xwayland exit by
	 * itself; the child cleanup below is just a safety net. */
	p5r_xwm_destroy(server.xwm);
	server.xwm = NULL;
	p5r_steam_input_destroy(server.steam_input);
	server.steam_input = NULL;
	wl_display_destroy_clients(server.wl_display);
	shutdown_startup(&server);
	shutdown_xwayland(&server);

	wl_list_remove(&server.new_xdg_toplevel.link);
	wl_list_remove(&server.new_xdg_popup.link);

	wl_list_remove(&server.cursor_motion.link);
	wl_list_remove(&server.cursor_motion_absolute.link);
	wl_list_remove(&server.cursor_button.link);
	wl_list_remove(&server.cursor_axis.link);
	wl_list_remove(&server.cursor_frame.link);

	wl_list_remove(&server.new_input.link);
	wl_list_remove(&server.request_cursor.link);
	wl_list_remove(&server.pointer_focus_change.link);
	wl_list_remove(&server.request_set_selection.link);
	wl_list_remove(&server.new_constraint.link);

	wl_list_remove(&server.new_output.link);

	p5r_gamepad_forwarder_destroy(server.gamepad_forwarder);
	server.gamepad_forwarder = NULL;

	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_xcursor_manager_destroy(server.cursor_mgr);
	wlr_cursor_destroy(server.cursor);
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	wl_display_destroy(server.wl_display);
	return server.exit_status;
}
