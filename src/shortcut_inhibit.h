#ifndef P5R_SHORTCUT_INHIBIT_H
#define P5R_SHORTCUT_INHIBIT_H

#include <stdbool.h>

struct wl_display;
struct wlr_output;
struct p5r_shortcut_inhibit;

/*
 * Ask the host compositor to stop processing its own keyboard shortcuts
 * (Alt+Tab, Super, ...) while the nested output window has focus.  Key events
 * are then delivered to the nested compositor and forwarded to the game, so
 * Alt+Tab no longer switches away from the game window.
 *
 * remote_display is the wlroots Wayland backend's connection to the host.
 * Returns NULL when the host does not expose the protocol.
 */
struct p5r_shortcut_inhibit *p5r_shortcut_inhibit_create(
	struct wl_display *remote_display);

/*
 * Create an inhibitor for the host surface backing a nested output.  Returns
 * an opaque handle, or NULL if the host does not support it.
 */
void *p5r_shortcut_inhibit_output(struct p5r_shortcut_inhibit *inhibit,
	struct wlr_output *output);

/* Release a handle returned by p5r_shortcut_inhibit_output(). */
void p5r_shortcut_inhibit_release(void *handle);

/* Destroy the manager and release every inhibitor it still owns. */
void p5r_shortcut_inhibit_destroy(struct p5r_shortcut_inhibit *inhibit);

#endif
