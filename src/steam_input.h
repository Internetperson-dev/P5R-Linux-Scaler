#ifndef P5R_STEAM_INPUT_H
#define P5R_STEAM_INPUT_H

#include <stdint.h>

struct wl_event_loop;
struct p5r_steam_input;

/*
 * Keep Steam Input on the game's controller configuration while the nested
 * game window is focused.
 *
 * Steam cannot see which window is focused inside a nested Wayland
 * compositor, so it falls back to its Desktop layout (app 413080).  Gamescope
 * avoids this by being the compositor Steam runs inside; in desktop mode the
 * supported workaround is Steam's own forceinputappid URL.  Pinning changes
 * no controller configuration and no environment variables, and the Desktop
 * layout is restored when the compositor exits.
 *
 * Returns NULL when the process was not launched by Steam.
 */
struct p5r_steam_input *p5r_steam_input_create(struct wl_event_loop *loop);
void p5r_steam_input_destroy(struct p5r_steam_input *input);

/*
 * Set the app whose layout should be active.  0 means there is currently no
 * game window; the pinned layout is left alone until the compositor exits.
 */
void p5r_steam_input_set_app(struct p5r_steam_input *input, uint32_t app_id);

#endif
