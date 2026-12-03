#define _POSIX_C_SOURCE 200809L

#include "steam_input.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <wayland-server-core.h>
#include <wlr/util/log.h>

/* Steam's pseudo-app for the Desktop controller layout. */
#define STEAM_DESKTOP_APP_ID 413080u

/* Re-pin once after the window has settled: Steam can overwrite an early pin
 * when it notices a focus change of its own. */
#define STEAM_REPIN_DELAY_MS 3000

struct p5r_steam_input {
	struct wl_event_source *repin;
	char *host_display;
	char *host_wayland_display;
	char *host_current_desktop;
	uint32_t app_id;
	bool pinned;
};

static void set_or_unset(const char *name, const char *value) {
	if (value != NULL) {
		setenv(name, value, 1);
	} else {
		unsetenv(name);
	}
}

static bool wait_for_child(pid_t pid, int timeout_ms) {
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

/*
 * Ask the running Steam client to pin its controller layout to app_id.
 *
 * The helper is launched in the host session's environment, not the nested
 * one, and without Steam's overlay preload: from inside a Steam-launched
 * process those make the URL miss the running client.  The game's own
 * environment is never modified.
 */
static void spawn_force_input_app(struct p5r_steam_input *input,
		uint32_t app_id, bool wait) {
	char url[64];
	snprintf(url, sizeof(url), "steam://forceinputappid/%u", app_id);

	pid_t pid = fork();
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "could not pin Steam Input to app %u",
			app_id);
		return;
	}
	if (pid == 0) {
		set_or_unset("DISPLAY", input->host_display);
		set_or_unset("WAYLAND_DISPLAY", input->host_wayland_display);
		set_or_unset("XDG_CURRENT_DESKTOP", input->host_current_desktop);

		unsetenv("LD_PRELOAD");
		unsetenv("LD_LIBRARY_PATH");
		unsetenv("STEAM_GAME_DISPLAY_0");
		unsetenv("STEAM_MULTIPLE_XWAYLANDS");
		unsetenv("GAMESCOPE_WAYLAND_DISPLAY");

		execlp("steam", "steam", url, (char *)NULL);
		execl("/usr/bin/steam", "steam", url, (char *)NULL);
		perror("steam");
		_exit(127);
	}

	input->pinned = true;
	wlr_log(WLR_INFO, "asked Steam Input to use app %u", app_id);

	if (wait && !wait_for_child(pid, 500)) {
		kill(pid, SIGTERM);
	}
}

static int handle_repin(void *data) {
	struct p5r_steam_input *input = data;
	if (input->app_id != 0) {
		spawn_force_input_app(input, input->app_id, false);
	}
	return 0;
}

struct p5r_steam_input *p5r_steam_input_create(struct wl_event_loop *loop) {
	const char *game_id = getenv("SteamGameId");
	const char *app_id = getenv("SteamAppId");
	bool launched_by_steam =
		(game_id != NULL && game_id[0] != '\0') ||
		(app_id != NULL && app_id[0] != '\0');
	if (!launched_by_steam) {
		return NULL;
	}

	struct p5r_steam_input *input = calloc(1, sizeof(*input));
	if (input == NULL) {
		return NULL;
	}

	const char *display = getenv("DISPLAY");
	const char *wayland_display = getenv("WAYLAND_DISPLAY");
	const char *current_desktop = getenv("XDG_CURRENT_DESKTOP");
	input->host_display = display != NULL ? strdup(display) : NULL;
	input->host_wayland_display =
		wayland_display != NULL ? strdup(wayland_display) : NULL;
	input->host_current_desktop =
		current_desktop != NULL ? strdup(current_desktop) : NULL;

	input->repin = wl_event_loop_add_timer(loop, handle_repin, input);
	if (input->repin == NULL) {
		wlr_log(WLR_ERROR,
			"could not create Steam Input re-pin timer; pinning once");
	}

	return input;
}

void p5r_steam_input_set_app(struct p5r_steam_input *input, uint32_t app_id) {
	if (input == NULL) {
		return;
	}
	if (app_id == 0) {
		input->app_id = 0;
		return;
	}
	if (app_id == input->app_id) {
		return;
	}

	input->app_id = app_id;
	spawn_force_input_app(input, app_id, false);
	if (input->repin != NULL) {
		wl_event_source_timer_update(input->repin, STEAM_REPIN_DELAY_MS);
	}
}

void p5r_steam_input_destroy(struct p5r_steam_input *input) {
	if (input == NULL) {
		return;
	}

	if (input->repin != NULL) {
		wl_event_source_remove(input->repin);
		input->repin = NULL;
	}

	/* Leaving the game pin in place would keep the game layout active after
	 * the compositor exits; restoring the Desktop pseudo-app switches back
	 * immediately even on Wayland, where a bare app id 0 is not re-read. */
	if (input->pinned) {
		spawn_force_input_app(input, STEAM_DESKTOP_APP_ID, true);
	}

	free(input->host_display);
	free(input->host_wayland_display);
	free(input->host_current_desktop);
	free(input);
}
