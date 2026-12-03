#ifndef P5R_XWM_H
#define P5R_XWM_H

struct wl_event_loop;
struct p5r_xwm;

/*
 * Minimal X11 window-manager side channel for the nested Xwayland server.
 *
 * Gamescope does not forward gamepads itself: Steam Input owns the controller,
 * and Gamescope tells Steam which X11 window/app is focused.  Wine also treats
 * _NET_ACTIVE_WINDOW as foreground input, so focus has to be real rather than
 * left to a rootful Xwayland with no window manager.
 */
struct p5r_xwm *p5r_xwm_create(struct wl_event_loop *loop,
	const char *display_name);
void p5r_xwm_destroy(struct p5r_xwm *xwm);

#endif
