#include <stdlib.h>
#include <string.h>

#include <wayland-client.h>
#include <wlr/backend/wayland.h>
#include <wlr/util/log.h>

#include "shortcut_inhibit.h"
#include "keyboard-shortcuts-inhibit-unstable-v1-protocol.h"

struct p5r_shortcut_inhibitor {
	struct wl_list link;
	struct zwp_keyboard_shortcuts_inhibitor_v1 *inhibitor;
};

struct p5r_shortcut_inhibit {
	struct wl_display *remote_display;
	struct wl_registry *registry;
	struct wl_seat *seat;
	struct zwp_keyboard_shortcuts_inhibit_manager_v1 *manager;
	struct wl_list inhibitors;
};

static void inhibitor_active(void *data,
		struct zwp_keyboard_shortcuts_inhibitor_v1 *inhibitor) {
	(void)inhibitor;
	(void)data;
	wlr_log(WLR_INFO, "keyboard shortcut grab active "
		"(Alt+Tab stays inside the game)");
}

static void inhibitor_inactive(void *data,
		struct zwp_keyboard_shortcuts_inhibitor_v1 *inhibitor) {
	(void)inhibitor;
	(void)data;
	wlr_log(WLR_INFO, "keyboard shortcut grab inactive "
		"(host is handling shortcuts again)");
}

static const struct zwp_keyboard_shortcuts_inhibitor_v1_listener
		inhibitor_listener = {
	.active = inhibitor_active,
	.inactive = inhibitor_inactive,
};

static void registry_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct p5r_shortcut_inhibit *inhibit = data;

	if (strcmp(interface, wl_seat_interface.name) == 0) {
		if (inhibit->seat == NULL) {
			uint32_t bind_version = version < 5 ? version : 5;
			inhibit->seat = wl_registry_bind(registry, name,
				&wl_seat_interface, bind_version);
		}
	} else if (strcmp(interface,
			zwp_keyboard_shortcuts_inhibit_manager_v1_interface.name) == 0) {
		inhibit->manager = wl_registry_bind(registry, name,
			&zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1);
	}
}

static void registry_global_remove(void *data, struct wl_registry *registry,
		uint32_t name) {
	(void)data;
	(void)registry;
	(void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

struct p5r_shortcut_inhibit *p5r_shortcut_inhibit_create(
		struct wl_display *remote_display) {
	struct p5r_shortcut_inhibit *inhibit = calloc(1, sizeof(*inhibit));
	if (inhibit == NULL) {
		return NULL;
	}

	inhibit->remote_display = remote_display;
	wl_list_init(&inhibit->inhibitors);

	inhibit->registry = wl_display_get_registry(remote_display);
	if (inhibit->registry == NULL) {
		free(inhibit);
		return NULL;
	}
	wl_registry_add_listener(inhibit->registry, &registry_listener, inhibit);

	if (wl_display_roundtrip(remote_display) < 0) {
		wlr_log(WLR_ERROR, "failed to query the host Wayland globals");
		p5r_shortcut_inhibit_destroy(inhibit);
		return NULL;
	}

	if (inhibit->manager == NULL || inhibit->seat == NULL) {
		wlr_log(WLR_INFO, "host compositor does not support "
			"keyboard-shortcuts-inhibit; Alt+Tab will switch away");
		p5r_shortcut_inhibit_destroy(inhibit);
		return NULL;
	}

	return inhibit;
}

void *p5r_shortcut_inhibit_output(struct p5r_shortcut_inhibit *inhibit,
		struct wlr_output *output) {
	if (inhibit == NULL || inhibit->manager == NULL ||
			inhibit->seat == NULL || !wlr_output_is_wl(output)) {
		return NULL;
	}

	struct wl_surface *surface = wlr_wl_output_get_surface(output);
	if (surface == NULL) {
		return NULL;
	}

	struct zwp_keyboard_shortcuts_inhibitor_v1 *inhibitor =
		zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(
			inhibit->manager, surface, inhibit->seat);
	if (inhibitor == NULL) {
		return NULL;
	}

	struct p5r_shortcut_inhibitor *handle = calloc(1, sizeof(*handle));
	if (handle == NULL) {
		zwp_keyboard_shortcuts_inhibitor_v1_destroy(inhibitor);
		return NULL;
	}

	handle->inhibitor = inhibitor;
	wl_list_insert(&inhibit->inhibitors, &handle->link);
	zwp_keyboard_shortcuts_inhibitor_v1_add_listener(inhibitor,
		&inhibitor_listener, handle);

	/* The host needs to see the request before it can map the window. */
	wl_display_flush(inhibit->remote_display);

	return handle;
}

void p5r_shortcut_inhibit_release(void *data) {
	struct p5r_shortcut_inhibitor *handle = data;
	if (handle == NULL) {
		return;
	}

	zwp_keyboard_shortcuts_inhibitor_v1_destroy(handle->inhibitor);
	wl_list_remove(&handle->link);
	free(handle);
}

void p5r_shortcut_inhibit_destroy(struct p5r_shortcut_inhibit *inhibit) {
	if (inhibit == NULL) {
		return;
	}

	struct p5r_shortcut_inhibitor *handle, *tmp;
	wl_list_for_each_safe(handle, tmp, &inhibit->inhibitors, link) {
		p5r_shortcut_inhibit_release(handle);
	}

	if (inhibit->manager != NULL) {
		zwp_keyboard_shortcuts_inhibit_manager_v1_destroy(inhibit->manager);
	}
	if (inhibit->seat != NULL) {
		wl_seat_destroy(inhibit->seat);
	}
	if (inhibit->registry != NULL) {
		wl_registry_destroy(inhibit->registry);
	}

	free(inhibit);
}
