#ifndef P5R_GAMEPAD_H
#define P5R_GAMEPAD_H

struct wl_event_loop;
struct p5r_gamepad_forwarder;

/* Re-emit physical evdev gamepads as virtual devices that the nested game
 * session can read even when Steam Input ignores the physical controller. */
struct p5r_gamepad_forwarder *p5r_gamepad_forwarder_create(
	struct wl_event_loop *loop);
void p5r_gamepad_forwarder_destroy(struct p5r_gamepad_forwarder *forwarder);

#endif
