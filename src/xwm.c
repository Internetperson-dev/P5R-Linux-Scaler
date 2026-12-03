#define _POSIX_C_SOURCE 200809L

#include "xwm.h"

#include "steam_input.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/util/log.h>

struct p5r_xwm_window {
	struct wl_list link;
	struct p5r_xwm *xwm;
	Window id;
	uint64_t serial;
	uint32_t app_id;
	uint32_t input_focus;
	int width, height;
	bool mapped;
	bool override_redirect;
	bool focusable;
};

static struct p5r_xwm_window *xwm_pick_app_window(struct p5r_xwm *xwm);

struct p5r_xwm {
	struct wl_event_loop *loop;
	struct wl_event_source *source;
	Display *dpy;
	Window root;
	Window wm_check;
	Window active;
	int screen;
	int root_width;
	int root_height;
	uint32_t fallback_app_id;
	uint32_t last_focused_app;
	uint64_t next_serial;
	struct p5r_steam_input *steam_input;
	struct wl_list windows;

	Atom wm_state;
	Atom net_supported;
	Atom net_supporting_wm_check;
	Atom net_active_window;
	Atom net_client_list;
	Atom net_client_list_stacking;
	Atom net_wm_state;
	Atom net_wm_state_fullscreen;
	Atom net_wm_state_focused;
	Atom net_wm_state_hidden;
	Atom net_wm_state_skip_taskbar;
	Atom net_wm_state_skip_pager;
	Atom net_wm_name;
	Atom net_wm_pid;
	Atom net_wm_window_type;
	Atom net_wm_window_type_desktop;
	Atom net_wm_window_type_dock;
	Atom net_wm_window_type_toolbar;
	Atom net_wm_window_type_menu;
	Atom net_wm_window_type_utility;
	Atom net_wm_window_type_splash;
	Atom net_wm_window_type_dialog;
	Atom net_wm_window_type_normal;
	Atom steam_game;
	Atom steam_input_focus;
	Atom gamescope_pid;
	Atom gamescope_focusable_apps;
	Atom gamescope_focusable_windows;
	Atom gamescope_focused_app;
	Atom gamescope_focused_app_gfx;
	Atom gamescope_focused_window;
};

static int xwm_error_handler(Display *dpy, XErrorEvent *event) {
	char text[256];
	XGetErrorText(dpy, event->error_code, text, sizeof(text));
	wlr_log(WLR_DEBUG, "XWM ignored X error: %s (request %d, resource 0x%lx)",
		text, event->request_code, event->resourceid);
	return 0;
}

static struct p5r_xwm_window *xwm_find_window(struct p5r_xwm *xwm, Window id) {
	struct p5r_xwm_window *window;
	wl_list_for_each(window, &xwm->windows, link) {
		if (window->id == id) {
			return window;
		}
	}
	return NULL;
}

static bool xwm_read_cardinal(struct p5r_xwm *xwm, Window id, Atom property,
		uint32_t *value) {
	Atom actual = None;
	int format = 0;
	unsigned long count = 0, left = 0;
	unsigned char *data = NULL;

	if (XGetWindowProperty(xwm->dpy, id, property, 0, 1, False,
			AnyPropertyType, &actual, &format, &count, &left, &data)
			!= Success) {
		return false;
	}
	if (data == NULL || actual == None || format != 32 || count < 1) {
		if (data != NULL) {
			XFree(data);
		}
		return false;
	}

	/* Xlib returns 32-bit properties as an array of longs. */
	unsigned long raw = 0;
	memcpy(&raw, data, sizeof(raw));
	*value = (uint32_t)raw;
	XFree(data);
	return true;
}

static bool xwm_window_has_type(struct p5r_xwm *xwm, Window id,
		bool *skip) {
	Atom actual = None;
	int format = 0;
	unsigned long count = 0, left = 0;
	unsigned char *data = NULL;

	*skip = false;
	if (XGetWindowProperty(xwm->dpy, id, xwm->net_wm_window_type, 0, 16,
			False, XA_ATOM, &actual, &format, &count, &left, &data)
			!= Success) {
		return false;
	}
	if (data == NULL || actual != XA_ATOM || format != 32) {
		if (data != NULL) {
			XFree(data);
		}
		return false;
	}

	unsigned long *atoms = (unsigned long *)data;
	for (unsigned long i = 0; i < count; i++) {
		if (atoms[i] == xwm->net_wm_window_type_desktop ||
				atoms[i] == xwm->net_wm_window_type_dock ||
				atoms[i] == xwm->net_wm_window_type_toolbar ||
				atoms[i] == xwm->net_wm_window_type_menu) {
			*skip = true;
		}
	}
	XFree(data);
	return true;
}

static void xwm_update_window(struct p5r_xwm *xwm,
		struct p5r_xwm_window *window) {
	XWindowAttributes attributes;
	if (!XGetWindowAttributes(xwm->dpy, window->id, &attributes)) {
		return;
	}

	window->width = attributes.width;
	window->height = attributes.height;
	window->override_redirect = attributes.override_redirect;

	window->app_id = 0;
	window->input_focus = 0;
	uint32_t tagged_app_id = 0;
	xwm_read_cardinal(xwm, window->id, xwm->steam_game, &tagged_app_id);
	xwm_read_cardinal(xwm, window->id, xwm->steam_input_focus,
		&window->input_focus);
	/* Steam normally tags the game window with STEAM_GAME.  Inside a nested
	 * Xwayland it may not reach it, so fall back to the app id Steam put in
	 * our environment.  Gamescope uses this identity for controller focus. */
	window->app_id = tagged_app_id != 0 ?
		tagged_app_id : xwm->fallback_app_id;

	bool skip_type = false;
	xwm_window_has_type(xwm, window->id, &skip_type);
	/* Wine makes fullscreen game windows override-redirect when it does not
	 * consider them manageable, so keep those when Steam has tagged them with
	 * an app id.  Untagged override-redirect windows are menus/tooltips. */
	window->focusable = window->mapped && !skip_type &&
		attributes.class == InputOutput &&
		window->width > 1 && window->height > 1 &&
		(!window->override_redirect || tagged_app_id != 0 ||
			window->input_focus != 0);
}

static struct p5r_xwm_window *xwm_add_window(struct p5r_xwm *xwm,
		Window id) {
	struct p5r_xwm_window *window = xwm_find_window(xwm, id);
	if (window != NULL) {
		return window;
	}

	XWindowAttributes attributes;
	if (!XGetWindowAttributes(xwm->dpy, id, &attributes) ||
			attributes.class == InputOnly) {
		return NULL;
	}

	window = calloc(1, sizeof(*window));
	if (window == NULL) {
		return NULL;
	}
	window->xwm = xwm;
	window->id = id;
	window->serial = ++xwm->next_serial;
	window->mapped = attributes.map_state == IsViewable;

	XSelectInput(xwm->dpy, id,
		PropertyChangeMask | FocusChangeMask | StructureNotifyMask);

	wl_list_insert(&xwm->windows, &window->link);
	xwm_update_window(xwm, window);
	return window;
}

static void xwm_remove_window(struct p5r_xwm *xwm,
		struct p5r_xwm_window *window) {
	wl_list_remove(&window->link);
	if (xwm->active == window->id) {
		xwm->active = None;
	}
	free(window);
}

static void xwm_set_state_atom(struct p5r_xwm *xwm, Window id, Atom state,
		bool enabled) {
	Atom actual = None;
	int format = 0;
	unsigned long count = 0, left = 0;
	unsigned char *data = NULL;
	unsigned long values[64];
	unsigned long new_count = 0;
	bool present = false;

	if (XGetWindowProperty(xwm->dpy, id, xwm->net_wm_state, 0, 64, False,
			XA_ATOM, &actual, &format, &count, &left, &data) == Success &&
			data != NULL && actual == XA_ATOM && format == 32) {
		unsigned long *atoms = (unsigned long *)data;
		for (unsigned long i = 0; i < count && new_count < 64; i++) {
			if (atoms[i] == state) {
				present = true;
				if (!enabled) {
					continue;
				}
			}
			values[new_count++] = atoms[i];
		}
	}
	if (data != NULL) {
		XFree(data);
	}

	if (enabled && !present && new_count < 64) {
		values[new_count++] = state;
	}
	if (enabled == present) {
		return;
	}

	XChangeProperty(xwm->dpy, id, xwm->net_wm_state, XA_ATOM, 32,
		PropModeReplace, (unsigned char *)values, new_count);
}

static void xwm_apply_focus(struct p5r_xwm *xwm, Window target) {
	if (target != None) {
		struct p5r_xwm_window *window = xwm_find_window(xwm, target);
		if (window != NULL) {
			xwm_update_window(xwm, window);
		}
	}

	if (target == xwm->active) {
		return;
	}

	if (xwm->active != None) {
		xwm_set_state_atom(xwm, xwm->active, xwm->net_wm_state_focused,
			false);
	}

	xwm->active = target;
	if (target != None) {
		XRaiseWindow(xwm->dpy, target);
		XSetInputFocus(xwm->dpy, target, RevertToParent, CurrentTime);
		xwm_set_state_atom(xwm, target, xwm->net_wm_state_focused, true);
	} else {
		XSetInputFocus(xwm->dpy, xwm->root, RevertToPointerRoot,
			CurrentTime);
	}
}

static void xwm_update_root_properties(struct p5r_xwm *xwm,
		struct p5r_xwm_window *focus, struct p5r_xwm_window *app) {
	unsigned long active_window = focus != NULL ? focus->id : None;
	unsigned long focused_app = focus != NULL ? focus->app_id : 0;
	unsigned long focused_window = focus != NULL ? focus->id : 0;
	unsigned long *client_list;
	unsigned long *focusable_apps;
	unsigned long *focusable_windows;
	size_t client_count = 0;
	size_t app_count = 0;
	size_t window_count = 0;

	struct p5r_xwm_window *window;
	wl_list_for_each(window, &xwm->windows, link) {
		if (!window->override_redirect) {
			client_count++;
		}
		if (window->focusable && window->app_id != 0) {
			app_count++;
		}
		if (window->focusable) {
			window_count++;
		}
	}

	client_list = calloc(client_count > 0 ? client_count : 1,
		sizeof(*client_list));
	focusable_apps = calloc(app_count > 0 ? app_count : 1,
		sizeof(*focusable_apps));
	focusable_windows = calloc(window_count > 0 ? window_count : 1,
		sizeof(*focusable_windows) * 3);
	if (client_list == NULL || focusable_apps == NULL ||
			focusable_windows == NULL) {
		free(client_list);
		free(focusable_apps);
		free(focusable_windows);
		return;
	}

	size_t client_index = 0;
	size_t window_index = 0;
	size_t app_index = 0;
	wl_list_for_each(window, &xwm->windows, link) {
		if (!window->override_redirect) {
			client_list[client_index++] = window->id;
		}
		if (!window->focusable) {
			continue;
		}

		bool seen = false;
		for (size_t i = 0; i < app_index; i++) {
			if (focusable_apps[i] == window->app_id) {
				seen = true;
				break;
			}
		}
		if (window->app_id != 0 && !seen) {
			focusable_apps[app_index++] = window->app_id;
		}

		uint32_t pid = 0;
		xwm_read_cardinal(xwm, window->id, xwm->net_wm_pid, &pid);
		focusable_windows[window_index++] = window->id;
		focusable_windows[window_index++] = window->app_id;
		focusable_windows[window_index++] = pid;
	}

	/* Keep the app identity available while a helper window (for example a
	 * Wine dialog or the Steam overlay) temporarily owns keyboard focus. */
	if (focused_app == 0 && app != NULL) {
		focused_app = app->app_id;
	}
	if (focused_window == 0 && app != NULL) {
		focused_window = app->id;
	}

	XChangeProperty(xwm->dpy, xwm->root, xwm->net_active_window,
		XA_WINDOW, 32, PropModeReplace,
		(unsigned char *)&active_window, 1);
	XChangeProperty(xwm->dpy, xwm->root, xwm->net_client_list,
		XA_WINDOW, 32, PropModeReplace,
		(unsigned char *)client_list, client_count);
	XChangeProperty(xwm->dpy, xwm->root, xwm->net_client_list_stacking,
		XA_WINDOW, 32, PropModeReplace,
		(unsigned char *)client_list, client_count);

	XChangeProperty(xwm->dpy, xwm->root, xwm->gamescope_focusable_apps,
		XA_CARDINAL, 32, PropModeReplace,
		(unsigned char *)focusable_apps, app_index);
	XChangeProperty(xwm->dpy, xwm->root, xwm->gamescope_focusable_windows,
		XA_CARDINAL, 32, PropModeReplace,
		(unsigned char *)focusable_windows, window_index);
	XChangeProperty(xwm->dpy, xwm->root, xwm->gamescope_focused_app,
		XA_CARDINAL, 32, PropModeReplace,
		(unsigned char *)&focused_app, focused_app != 0 ? 1 : 0);
	XChangeProperty(xwm->dpy, xwm->root, xwm->gamescope_focused_app_gfx,
		XA_CARDINAL, 32, PropModeReplace,
		(unsigned char *)&focused_app, focused_app != 0 ? 1 : 0);
	XChangeProperty(xwm->dpy, xwm->root, xwm->gamescope_focused_window,
		XA_CARDINAL, 32, PropModeReplace,
		(unsigned char *)&focused_window, 1);

	free(client_list);
	free(focusable_apps);
	free(focusable_windows);
}

static struct p5r_xwm_window *xwm_pick_focus(struct p5r_xwm *xwm) {
	struct p5r_xwm_window *best_input = NULL;
	struct p5r_xwm_window *best_any = NULL;

	struct p5r_xwm_window *window;
	wl_list_for_each(window, &xwm->windows, link) {
		if (!window->focusable) {
			continue;
		}
		if (window->input_focus != 0 &&
				(best_input == NULL || window->serial > best_input->serial)) {
			best_input = window;
		}
		if (best_any == NULL || window->serial > best_any->serial) {
			best_any = window;
		}
	}

	/* Gamescope treats STEAM_INPUT_FOCUS as an explicit request from Steam
	 * for the interactive overlay to own input.  Otherwise focus follows the
	 * newest mapped client window, which covers the game and Wine dialogs. */
	if (best_input != NULL) {
		return best_input;
	}
	return best_any;
}

static struct p5r_xwm_window *xwm_pick_app_window(struct p5r_xwm *xwm) {
	struct p5r_xwm_window *best_app = NULL;

	struct p5r_xwm_window *window;
	wl_list_for_each(window, &xwm->windows, link) {
		if (!window->focusable || window->app_id == 0) {
			continue;
		}
		if (best_app == NULL || window->serial > best_app->serial) {
			best_app = window;
		}
	}
	return best_app;
}

static void xwm_update_focus(struct p5r_xwm *xwm) {
	struct p5r_xwm_window *focus = xwm_pick_focus(xwm);
	struct p5r_xwm_window *app = xwm_pick_app_window(xwm);
	struct p5r_xwm_window *identity = app != NULL ? app : focus;
	uint32_t app_id = identity != NULL ? identity->app_id : 0;
	if (app_id != xwm->last_focused_app) {
		if (app_id != 0) {
			wlr_log(WLR_INFO, "XWM focused app %u", app_id);
		}
		xwm->last_focused_app = app_id;
	}
	/* Steam runs on the host display and cannot see this nested window's
	 * focus, so pin its input layout to the focused app while the window is
	 * there.  The pin is released when the compositor exits. */
	p5r_steam_input_set_app(xwm->steam_input, app_id);
	xwm_apply_focus(xwm, focus != NULL ? focus->id : None);
	xwm_update_root_properties(xwm, focus, app);
	XFlush(xwm->dpy);
}

static void xwm_handle_map_request(struct p5r_xwm *xwm, Window id) {
	struct p5r_xwm_window *window = xwm_add_window(xwm, id);
	if (window == NULL) {
		return;
	}
	XMapWindow(xwm->dpy, id);
	window->mapped = true;
	xwm_update_window(xwm, window);
	xwm_update_focus(xwm);
}

static void xwm_handle_configure_request(struct p5r_xwm *xwm,
		XConfigureRequestEvent *event) {
	XWindowChanges changes = {
		.x = event->x,
		.y = event->y,
		.width = event->width,
		.height = event->height,
		.border_width = event->border_width,
		.sibling = event->above,
		.stack_mode = event->detail,
	};

	struct p5r_xwm_window *window = xwm_find_window(xwm, event->window);
	if (window != NULL) {
		unsigned long *state = NULL;
		Atom actual = None;
		int format = 0;
		unsigned long count = 0, left = 0;
		if (XGetWindowProperty(xwm->dpy, event->window, xwm->net_wm_state,
				0, 64, False, XA_ATOM, &actual, &format, &count, &left,
				(unsigned char **)&state) == Success && state != NULL) {
			for (unsigned long i = 0; i < count; i++) {
				if (state[i] == xwm->net_wm_state_fullscreen) {
					changes.x = 0;
					changes.y = 0;
					changes.width = xwm->root_width;
					changes.height = xwm->root_height;
					changes.border_width = 0;
					event->value_mask |= CWX | CWY | CWWidth | CWHeight |
						CWBorderWidth;
					break;
				}
			}
			XFree(state);
		}
	}

	XConfigureWindow(xwm->dpy, event->window, event->value_mask, &changes);
}

static void xwm_handle_client_message(struct p5r_xwm *xwm,
		XClientMessageEvent *event) {
	if (event->message_type == xwm->net_active_window) {
		struct p5r_xwm_window *window = xwm_add_window(xwm, event->window);
		if (window != NULL) {
			window->mapped = true;
			xwm_update_window(xwm, window);
			xwm_apply_focus(xwm, window->id);
			xwm_update_root_properties(xwm, window,
				xwm_pick_app_window(xwm));
			XFlush(xwm->dpy);
		}
	}
}

static void xwm_handle_property_notify(struct p5r_xwm *xwm,
		XPropertyEvent *event) {
	if (event->window == xwm->root) {
		return;
	}

	struct p5r_xwm_window *window = xwm_find_window(xwm, event->window);
	if (window == NULL) {
		return;
	}
	if (event->atom != xwm->steam_game &&
			event->atom != xwm->steam_input_focus &&
			event->atom != xwm->net_wm_window_type &&
			event->atom != xwm->net_wm_state) {
		return;
	}

	xwm_update_window(xwm, window);
	xwm_update_focus(xwm);
}

static int xwm_handle_fd(int fd, uint32_t mask, void *data) {
	(void)fd;
	(void)mask;
	struct p5r_xwm *xwm = data;

	while (XPending(xwm->dpy) > 0) {
		XEvent event;
		XNextEvent(xwm->dpy, &event);
		switch (event.type) {
		case MapRequest:
			xwm_handle_map_request(xwm, event.xmaprequest.window);
			break;
		case MapNotify: {
			struct p5r_xwm_window *window =
				xwm_add_window(xwm, event.xmap.window);
			if (window != NULL) {
				window->mapped = true;
				xwm_update_window(xwm, window);
				xwm_update_focus(xwm);
			}
			break;
		}
		case UnmapNotify: {
			struct p5r_xwm_window *window =
				xwm_find_window(xwm, event.xunmap.window);
			if (window != NULL) {
				window->mapped = false;
				xwm_update_window(xwm, window);
				xwm_update_focus(xwm);
			}
			break;
		}
		case DestroyNotify: {
			struct p5r_xwm_window *window =
				xwm_find_window(xwm, event.xdestroywindow.window);
			if (window != NULL) {
				xwm_remove_window(xwm, window);
				xwm_update_focus(xwm);
			}
			break;
		}
		case ConfigureRequest:
			xwm_handle_configure_request(xwm, &event.xconfigurerequest);
			break;
		case ConfigureNotify: {
			struct p5r_xwm_window *window =
				xwm_find_window(xwm, event.xconfigure.window);
			if (window != NULL) {
				window->width = event.xconfigure.width;
				window->height = event.xconfigure.height;
				xwm_update_window(xwm, window);
			}
			break;
		}
		case PropertyNotify:
			xwm_handle_property_notify(xwm, &event.xproperty);
			break;
		case ClientMessage:
			xwm_handle_client_message(xwm, &event.xclient);
			break;
		default:
			break;
		}
	}
	XFlush(xwm->dpy);
	return 0;
}

static Atom xwm_atom(struct p5r_xwm *xwm, const char *name) {
	return XInternAtom(xwm->dpy, name, False);
}

static bool xwm_setup_atoms(struct p5r_xwm *xwm) {
	xwm->wm_state = xwm_atom(xwm, "WM_STATE");
	xwm->net_supported = xwm_atom(xwm, "_NET_SUPPORTED");
	xwm->net_supporting_wm_check =
		xwm_atom(xwm, "_NET_SUPPORTING_WM_CHECK");
	xwm->net_active_window = xwm_atom(xwm, "_NET_ACTIVE_WINDOW");
	xwm->net_client_list = xwm_atom(xwm, "_NET_CLIENT_LIST");
	xwm->net_client_list_stacking =
		xwm_atom(xwm, "_NET_CLIENT_LIST_STACKING");
	xwm->net_wm_state = xwm_atom(xwm, "_NET_WM_STATE");
	xwm->net_wm_state_fullscreen =
		xwm_atom(xwm, "_NET_WM_STATE_FULLSCREEN");
	xwm->net_wm_state_focused = xwm_atom(xwm, "_NET_WM_STATE_FOCUSED");
	xwm->net_wm_state_hidden = xwm_atom(xwm, "_NET_WM_STATE_HIDDEN");
	xwm->net_wm_state_skip_taskbar =
		xwm_atom(xwm, "_NET_WM_STATE_SKIP_TASKBAR");
	xwm->net_wm_state_skip_pager =
		xwm_atom(xwm, "_NET_WM_STATE_SKIP_PAGER");
	xwm->net_wm_name = xwm_atom(xwm, "_NET_WM_NAME");
	xwm->net_wm_pid = xwm_atom(xwm, "_NET_WM_PID");
	xwm->net_wm_window_type = xwm_atom(xwm, "_NET_WM_WINDOW_TYPE");
	xwm->net_wm_window_type_desktop =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_DESKTOP");
	xwm->net_wm_window_type_dock =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_DOCK");
	xwm->net_wm_window_type_toolbar =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_TOOLBAR");
	xwm->net_wm_window_type_menu =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_MENU");
	xwm->net_wm_window_type_utility =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_UTILITY");
	xwm->net_wm_window_type_splash =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_SPLASH");
	xwm->net_wm_window_type_dialog =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_DIALOG");
	xwm->net_wm_window_type_normal =
		xwm_atom(xwm, "_NET_WM_WINDOW_TYPE_NORMAL");
	xwm->steam_game = xwm_atom(xwm, "STEAM_GAME");
	xwm->steam_input_focus = xwm_atom(xwm, "STEAM_INPUT_FOCUS");
	xwm->gamescope_pid = xwm_atom(xwm, "GAMESCOPE_PID");
	xwm->gamescope_focusable_apps =
		xwm_atom(xwm, "GAMESCOPE_FOCUSABLE_APPS");
	xwm->gamescope_focusable_windows =
		xwm_atom(xwm, "GAMESCOPE_FOCUSABLE_WINDOWS");
	xwm->gamescope_focused_app = xwm_atom(xwm, "GAMESCOPE_FOCUSED_APP");
	xwm->gamescope_focused_app_gfx =
		xwm_atom(xwm, "GAMESCOPE_FOCUSED_APP_GFX");
	xwm->gamescope_focused_window =
		xwm_atom(xwm, "GAMESCOPE_FOCUSED_WINDOW");
	return xwm->steam_game != None && xwm->steam_input_focus != None;
}

static void xwm_setup_root(struct p5r_xwm *xwm) {
	unsigned long supported[] = {
		xwm->net_active_window,
		xwm->net_client_list,
		xwm->net_client_list_stacking,
		xwm->net_wm_state,
		xwm->net_wm_state_fullscreen,
		xwm->net_wm_state_focused,
		xwm->net_wm_state_hidden,
		xwm->net_wm_state_skip_taskbar,
		xwm->net_wm_state_skip_pager,
		xwm->net_wm_name,
		xwm->net_wm_pid,
		xwm->net_wm_window_type,
	};

	XChangeProperty(xwm->dpy, xwm->root, xwm->net_supported, XA_ATOM, 32,
		PropModeReplace, (unsigned char *)supported,
		sizeof(supported) / sizeof(supported[0]));

	XChangeProperty(xwm->dpy, xwm->root, xwm->net_supporting_wm_check,
		XA_WINDOW, 32, PropModeReplace,
		(unsigned char *)&xwm->wm_check, 1);
	XChangeProperty(xwm->dpy, xwm->wm_check, xwm->net_supporting_wm_check,
		XA_WINDOW, 32, PropModeReplace,
		(unsigned char *)&xwm->wm_check, 1);

	unsigned long pid = (unsigned long)getpid();
	XChangeProperty(xwm->dpy, xwm->root, xwm->gamescope_pid,
		XA_CARDINAL, 32, PropModeReplace,
		(unsigned char *)&pid, 1);
}

void p5r_xwm_set_steam_input(struct p5r_xwm *xwm,
		struct p5r_steam_input *input) {
	if (xwm != NULL) {
		xwm->steam_input = input;
	}
}

struct p5r_xwm *p5r_xwm_create(struct wl_event_loop *loop,
		const char *display_name) {
	XSetErrorHandler(xwm_error_handler);

	Display *dpy = XOpenDisplay(display_name);
	if (dpy == NULL) {
		wlr_log(WLR_ERROR, "XWM could not open X display %s",
			display_name != NULL ? display_name : "(default)");
		return NULL;
	}

	struct p5r_xwm *xwm = calloc(1, sizeof(*xwm));
	if (xwm == NULL) {
		XCloseDisplay(dpy);
		return NULL;
	}
	xwm->loop = loop;
	xwm->dpy = dpy;
	xwm->screen = DefaultScreen(dpy);
	xwm->root = RootWindow(dpy, xwm->screen);
	xwm->root_width = DisplayWidth(dpy, xwm->screen);
	xwm->root_height = DisplayHeight(dpy, xwm->screen);
	wl_list_init(&xwm->windows);

	const char *steam_game = getenv("SteamGameId");
	if (steam_game == NULL || steam_game[0] == '\0') {
		steam_game = getenv("SteamAppId");
	}
	if (steam_game != NULL && steam_game[0] != '\0') {
		xwm->fallback_app_id = (uint32_t)strtoul(steam_game, NULL, 10);
	}

	if (!xwm_setup_atoms(xwm)) {
		wlr_log(WLR_ERROR, "XWM could not create its X atoms");
		XCloseDisplay(dpy);
		free(xwm);
		return NULL;
	}

	xwm->wm_check = XCreateSimpleWindow(dpy, xwm->root, 0, 0, 1, 1, 0,
		None, None);
	if (xwm->wm_check == None) {
		wlr_log(WLR_ERROR, "XWM could not create its WM check window");
		XCloseDisplay(dpy);
		free(xwm);
		return NULL;
	}
	XStoreName(dpy, xwm->wm_check, "p5r-scaler");

	XSelectInput(dpy, xwm->root,
		SubstructureRedirectMask | SubstructureNotifyMask |
		StructureNotifyMask | PropertyChangeMask | FocusChangeMask);

	xwm_setup_root(xwm);
	xwm_update_root_properties(xwm, NULL, NULL);
	XSync(dpy, False);

	xwm->source = wl_event_loop_add_fd(loop, ConnectionNumber(dpy),
		WL_EVENT_READABLE, xwm_handle_fd, xwm);
	if (xwm->source == NULL) {
		wlr_log(WLR_ERROR, "XWM could not add its X socket to the event loop");
		XDestroyWindow(dpy, xwm->wm_check);
		XCloseDisplay(dpy);
		free(xwm);
		return NULL;
	}

	wlr_log(WLR_INFO, "XWM ready on %s",
		display_name != NULL ? display_name : "(default)");
	return xwm;
}

void p5r_xwm_destroy(struct p5r_xwm *xwm) {
	if (xwm == NULL) {
		return;
	}

	if (xwm->source != NULL) {
		wl_event_source_remove(xwm->source);
		xwm->source = NULL;
	}

	struct p5r_xwm_window *window, *tmp;
	wl_list_for_each_safe(window, tmp, &xwm->windows, link) {
		xwm_remove_window(xwm, window);
	}

	if (xwm->wm_check != None) {
		XDestroyWindow(xwm->dpy, xwm->wm_check);
	}
	XCloseDisplay(xwm->dpy);
	free(xwm);
}
