#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <unistd.h>
#include <wayland-server-core.h>

#include <wlr/util/log.h>

#include "gamepad.h"

#define VIRTUAL_SUFFIX " (p5r-scaler)"

struct controller_model {
	uint16_t vendor;
	uint16_t product;
	const char *name;
};

/* Used for logging and for giving the virtual device a recognisable name.
 * The virtual device keeps the physical controller's real VID/PID so SDL,
 * Proton and Steam Input apply the correct buttons and mappings. */
static const struct controller_model controller_models[] = {
	/* PlayStation */
	{0x054c, 0x05c4, "DualShock 4"},
	{0x054c, 0x09cc, "DualShock 4 (Rev. 2)"},
	{0x054c, 0x0ba0, "DualShock 4 (USB receiver)"},
	{0x054c, 0x0ce6, "DualSense"},
	{0x054c, 0x0df2, "DualSense Edge"},

	/* Xbox */
	{0x045e, 0x028e, "Xbox 360 Controller"},
	{0x045e, 0x0291, "Xbox 360 Wireless Receiver"},
	{0x045e, 0x02ea, "Xbox One Controller"},
	{0x045e, 0x02fd, "Xbox One S Controller"},
	{0x045e, 0x0b12, "Xbox Series X|S Controller"},
	{0x045e, 0x0b13, "Xbox Series X|S Controller"},

	/* Nintendo */
	{0x057e, 0x0306, "Wii U Pro Controller"},
	{0x057e, 0x0330, "Nintendo Switch Pro Controller"},
	{0x057e, 0x2009, "Joy-Con (L)"},
	{0x057e, 0x200a, "Joy-Con (R)"},
	{0x057e, 0x200e, "Joy-Con (L/R)"},
	{0x057e, 0x2069, "Nintendo Switch 2 Pro Controller"},
};

struct gamepad_device {
	struct wl_event_source *source;
	char path[280];
	int src_fd;
	int uinput_fd;
	struct wl_list link;
};

struct p5r_gamepad_forwarder {
	struct wl_event_loop *loop;
	struct wl_list devices;
	int inotify_fd;
	struct wl_event_source *inotify_source;
	bool steam_pad_active;
};

static bool bit_is_set(const unsigned char *bits, unsigned int bit) {
	return (bits[bit / 8] >> (bit % 8)) & 1;
}

static bool is_gamepad(int fd) {
	unsigned char keys[(KEY_MAX + 7) / 8] = {0};
	unsigned char abs_bits[(ABS_MAX + 7) / 8] = {0};

	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0) {
		return false;
	}
	if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) < 0) {
		return false;
	}

	bool has_gamepad_button = bit_is_set(keys, BTN_GAMEPAD) ||
		bit_is_set(keys, BTN_JOYSTICK);
	bool has_axes = bit_is_set(abs_bits, ABS_X) &&
		bit_is_set(abs_bits, ABS_Y);
	return has_gamepad_button && has_axes;
}

static bool is_our_device(const char *name) {
	return strstr(name, "p5r-scaler") != NULL;
}

static bool is_steam_virtual_pad(const char *name, const char *phys,
		const struct input_id *id) {
	/* Steam Input creates virtual Xbox pads named "Microsoft X-Box 360 pad N".
	 * Forwarding them would duplicate/loop controller input. */
	if (strncmp(name, "Microsoft X-Box 360 pad ", 24) == 0 &&
			name[24] >= '0' && name[24] <= '9') {
		return true;
	}
	if (phys != NULL && strstr(phys, "steam") != NULL) {
		return true;
	}
	return id->vendor == 0x28de && id->product == 0x11ff;
}

static bool read_device_identity(int fd, char *name, size_t name_size,
		char *phys, size_t phys_size, struct input_id *id) {
	memset(name, 0, name_size);
	memset(phys, 0, phys_size);
	memset(id, 0, sizeof(*id));
	if (ioctl(fd, EVIOCGNAME(name_size), name) < 0 ||
			ioctl(fd, EVIOCGID, id) < 0) {
		return false;
	}
	/* Some controllers, including the DualShock 4, do not expose a
	 * physical path.  It is only useful for identifying Steam's virtual
	 * pads, so treat it as optional rather than dropping the gamepad. */
	if (ioctl(fd, EVIOCGPHYS(phys_size), phys) < 0) {
		memset(phys, 0, phys_size);
	}
	return true;
}

static bool steam_virtual_pad_present(void) {
	DIR *dir = opendir("/dev/input");
	if (dir == NULL) {
		return false;
	}

	bool present = false;
	struct dirent *entry;
	while (!present && (entry = readdir(dir)) != NULL) {
		if (strncmp(entry->d_name, "event", 5) != 0) {
			continue;
		}
		char path[280];
		snprintf(path, sizeof(path), "/dev/input/%s", entry->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			continue;
		}
		if (is_gamepad(fd)) {
			char name[128];
			char phys[128];
			struct input_id id;
			if (read_device_identity(fd, name, sizeof(name), phys,
					sizeof(phys), &id)) {
				present = is_steam_virtual_pad(name, phys, &id);
			}
		}
		close(fd);
	}
	closedir(dir);
	return present;
}

static const char *controller_model_name(uint16_t vendor, uint16_t product) {
	for (size_t i = 0; i < sizeof(controller_models) /
			sizeof(controller_models[0]); ++i) {
		if (controller_models[i].vendor == vendor &&
				controller_models[i].product == product) {
			return controller_models[i].name;
		}
	}
	return NULL;
}

static int create_uinput_device(int src_fd, const struct input_id *id,
		const char *name) {
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		wlr_log_errno(WLR_ERROR, "cannot open /dev/uinput");
		return -1;
	}

	const int events[] = {EV_SYN, EV_KEY, EV_ABS};
	for (size_t i = 0; i < sizeof(events) / sizeof(events[0]); ++i) {
		if (ioctl(fd, UI_SET_EVBIT, events[i]) < 0) {
			wlr_log_errno(WLR_ERROR, "UI_SET_EVBIT failed");
			close(fd);
			return -1;
		}
	}

	unsigned char keys[(KEY_MAX + 7) / 8] = {0};
	unsigned char abs_bits[(ABS_MAX + 7) / 8] = {0};
	ioctl(src_fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(src_fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits);

	for (unsigned int code = 0; code < KEY_MAX; ++code) {
		if (bit_is_set(keys, code) &&
				ioctl(fd, UI_SET_KEYBIT, code) < 0) {
			wlr_log_errno(WLR_ERROR, "UI_SET_KEYBIT %u failed", code);
		}
	}

	for (unsigned int code = 0; code < ABS_MAX; ++code) {
		if (!bit_is_set(abs_bits, code)) {
			continue;
		}
		if (ioctl(fd, UI_SET_ABSBIT, code) < 0) {
			wlr_log_errno(WLR_ERROR, "UI_SET_ABSBIT %u failed", code);
			continue;
		}
		struct uinput_abs_setup setup = {0};
		setup.code = code;
		if (ioctl(src_fd, EVIOCGABS(code), &setup.absinfo) < 0) {
			wlr_log_errno(WLR_ERROR, "EVIOCGABS %u failed", code);
			continue;
		}
		if (ioctl(fd, UI_ABS_SETUP, &setup) < 0) {
			wlr_log_errno(WLR_ERROR, "UI_ABS_SETUP %u failed", code);
		}
	}

	struct uinput_setup setup = {0};
	/* Keep the original identity. If a DualShock 4 arrives as 054c:05c4,
	 * Proton and SDL see 054c:05c4 on the nested side too. */
	setup.id = *id;
	snprintf(setup.name, sizeof(setup.name), "%s%s", name, VIRTUAL_SUFFIX);
	if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 ||
			ioctl(fd, UI_DEV_CREATE) < 0) {
		wlr_log_errno(WLR_ERROR, "cannot create virtual gamepad");
		close(fd);
		return -1;
	}

	return fd;
}

static void device_destroy(struct gamepad_device *device) {
	if (device->source != NULL) {
		wl_event_source_remove(device->source);
	}
	if (device->uinput_fd >= 0) {
		ioctl(device->uinput_fd, UI_DEV_DESTROY);
		close(device->uinput_fd);
	}
	if (device->src_fd >= 0) {
		close(device->src_fd);
	}
	wl_list_remove(&device->link);
	free(device);
}

static int device_readable(int fd, uint32_t mask, void *data) {
	(void)fd;
	(void)mask;
	struct gamepad_device *device = data;
	struct input_event events[32];

	for (;;) {
		ssize_t count = read(device->src_fd, events, sizeof(events));
		if (count == 0) {
			device_destroy(device);
			return 0;
		}
		if (count < 0) {
			if (errno == EAGAIN || errno == EINTR) {
				return 0;
			}
			wlr_log_errno(WLR_INFO, "gamepad %s disconnected",
				device->path);
			device_destroy(device);
			return 0;
		}

		size_t n = (size_t)count / sizeof(events[0]);
		for (size_t i = 0; i < n; ++i) {
			struct input_event event = events[i];
			if (event.type != EV_KEY && event.type != EV_ABS &&
					event.type != EV_SYN) {
				continue;
			}
			if (write(device->uinput_fd, &event, sizeof(event)) !=
					sizeof(event)) {
				wlr_log_errno(WLR_INFO,
					"failed to forward gamepad event");
				device_destroy(device);
				return 0;
			}
		}
	}
}

static bool device_already_tracked(struct p5r_gamepad_forwarder *forwarder,
		const char *path) {
	struct gamepad_device *device;
	wl_list_for_each(device, &forwarder->devices, link) {
		if (strcmp(device->path, path) == 0) {
			return true;
		}
	}
	return false;
}

static void add_device(struct p5r_gamepad_forwarder *forwarder,
		const char *path) {
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0 || !is_gamepad(fd)) {
		if (fd >= 0) {
			close(fd);
		}
		return;
	}

	char name[128] = {0};
	char phys[128] = {0};
	struct input_id id = {0};
	if (!read_device_identity(fd, name, sizeof(name), phys, sizeof(phys),
			&id)) {
		close(fd);
		return;
	}

	if (is_our_device(name) || is_steam_virtual_pad(name, phys, &id)) {
		close(fd);
		return;
	}

	int uinput_fd = create_uinput_device(fd, &id, name);
	if (uinput_fd < 0) {
		close(fd);
		return;
	}

	struct gamepad_device *device = calloc(1, sizeof(*device));
	if (device == NULL) {
		ioctl(uinput_fd, UI_DEV_DESTROY);
		close(uinput_fd);
		close(fd);
		return;
	}
	snprintf(device->path, sizeof(device->path), "%s", path);
	device->src_fd = fd;
	device->uinput_fd = uinput_fd;
	device->source = wl_event_loop_add_fd(forwarder->loop, fd,
		WL_EVENT_READABLE, device_readable, device);
	if (device->source == NULL) {
		device_destroy(device);
		return;
	}
	wl_list_insert(&forwarder->devices, &device->link);

	const char *model = controller_model_name(id.vendor, id.product);
	wlr_log(WLR_INFO,
		"forwarding %s (%04x:%04x) from %s as a virtual controller",
		model != NULL ? model : name, id.vendor, id.product, path);
}

static void scan_devices(struct p5r_gamepad_forwarder *forwarder) {
	bool steam_pad = steam_virtual_pad_present();
	if (steam_pad != forwarder->steam_pad_active) {
		if (steam_pad) {
			wlr_log(WLR_INFO,
				"Steam virtual pad detected; not mirroring physical gamepads");
		} else {
			wlr_log(WLR_INFO,
				"no Steam virtual pad; mirroring physical gamepads");
		}
		forwarder->steam_pad_active = steam_pad;
	}

	if (steam_pad) {
		/* Steam Input created its own pad. Drop our mirrors so the game
		 * sees exactly one controller. */
		struct gamepad_device *device, *tmp;
		wl_list_for_each_safe(device, tmp, &forwarder->devices, link) {
			device_destroy(device);
		}
		return;
	}

	DIR *dir = opendir("/dev/input");
	if (dir == NULL) {
		return;
	}

	struct dirent *entry;
	while ((entry = readdir(dir)) != NULL) {
		if (strncmp(entry->d_name, "event", 5) != 0) {
			continue;
		}
		char path[280];
		snprintf(path, sizeof(path), "/dev/input/%s", entry->d_name);
		if (device_already_tracked(forwarder, path)) {
			continue;
		}
		add_device(forwarder, path);
	}
	closedir(dir);
}

static int input_dir_changed(int fd, uint32_t mask, void *data) {
	(void)mask;
	struct p5r_gamepad_forwarder *forwarder = data;
	char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));

	/* Drain everything queued.  A single rescan covers any number of
	 * device nodes appearing or disappearing at once. */
	for (;;) {
		ssize_t len = read(fd, buffer, sizeof(buffer));
		if (len < 0) {
			if (errno == EAGAIN || errno == EINTR) {
				break;
			}
			wlr_log_errno(WLR_ERROR,
				"cannot read /dev/input change events");
			return 0;
		}
		if (len == 0) {
			break;
		}
	}

	scan_devices(forwarder);
	return 0;
}

struct p5r_gamepad_forwarder *p5r_gamepad_forwarder_create(
		struct wl_event_loop *loop) {
	struct p5r_gamepad_forwarder *forwarder =
		calloc(1, sizeof(*forwarder));
	if (forwarder == NULL) {
		return NULL;
	}
	forwarder->loop = loop;
	forwarder->inotify_fd = -1;
	wl_list_init(&forwarder->devices);

	/* Watch the input directory instead of polling it.  A periodic scan
	 * opens every event node, which can add a small but regular hitch to
	 * frame pacing while a game is running. */
	forwarder->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (forwarder->inotify_fd < 0) {
		wlr_log_errno(WLR_INFO,
			"cannot watch /dev/input; gamepad hotplug disabled");
	} else if (inotify_add_watch(forwarder->inotify_fd, "/dev/input",
			IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
			IN_ATTRIB) < 0) {
		wlr_log_errno(WLR_INFO,
			"cannot watch /dev/input; gamepad hotplug disabled");
		close(forwarder->inotify_fd);
		forwarder->inotify_fd = -1;
	}

	scan_devices(forwarder);

	if (forwarder->inotify_fd >= 0) {
		forwarder->inotify_source = wl_event_loop_add_fd(loop,
			forwarder->inotify_fd, WL_EVENT_READABLE,
			input_dir_changed, forwarder);
		if (forwarder->inotify_source == NULL) {
			close(forwarder->inotify_fd);
			forwarder->inotify_fd = -1;
		}
	}

	return forwarder;
}

void p5r_gamepad_forwarder_destroy(struct p5r_gamepad_forwarder *forwarder) {
	if (forwarder == NULL) {
		return;
	}
	if (forwarder->inotify_source != NULL) {
		wl_event_source_remove(forwarder->inotify_source);
	}
	if (forwarder->inotify_fd >= 0) {
		close(forwarder->inotify_fd);
	}
	struct gamepad_device *device, *tmp;
	wl_list_for_each_safe(device, tmp, &forwarder->devices, link) {
		device_destroy(device);
	}
	free(forwarder);
}
