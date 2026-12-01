/*
 * p5r-screenshot: capture one frame of the compositor's own output.
 *
 * Run it with WAYLAND_DISPLAY pointing at the p5r-scaler socket.  It asks the
 * compositor for the *downscaled* output (1920x1080 on a 1080p host), so the
 * file contains exactly what the nested window shows and nothing from the
 * surrounding desktop.
 *
 * Output is a binary PPM (P6) so the tool has no image-library dependency.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>

#include "wlr-screencopy-unstable-v1-protocol.h"

struct screenshot {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_shm *shm;
	struct wl_output *output;
	struct zwlr_screencopy_manager_v1 *manager;

	struct zwlr_screencopy_frame_v1 *frame;
	struct wl_buffer *buffer;
	uint8_t *data;
	size_t data_size;
	uint32_t width, height, stride, format;
	bool y_invert;
	/* Optional manual row flip for compilers/drivers that return a
	 * bottom-up image without setting the Y_INVERT flag. */
	bool flip;
	bool have_frame_info;
	bool done;
	bool failed;
};

static int create_shm_file(size_t size) {
	int fd = memfd_create("p5r-screenshot", MFD_CLOEXEC);
	if (fd < 0) {
		return -1;
	}
	if (ftruncate(fd, (off_t)size) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static bool write_ppm(const char *path, const struct screenshot *shot) {
	/* Both XRGB8888 and ARGB8888 are 0xAARRGGBB in memory on little-endian
	 * hosts, i.e. bytes B, G, R, A.  The two formats below are the common
	 * alternatives with the opposite channel order. */
	bool bgr;
	size_t bpp;
	switch (shot->format) {
	case WL_SHM_FORMAT_XRGB8888:
	case WL_SHM_FORMAT_ARGB8888:
		bgr = true;
		bpp = 4;
		break;
	case WL_SHM_FORMAT_XBGR8888:
	case WL_SHM_FORMAT_ABGR8888:
		bgr = false;
		bpp = 4;
		break;
	/* These two are packed 24-bit formats, not 4-byte XRGB. */
	case WL_SHM_FORMAT_BGR888:
		bgr = true;
		bpp = 3;
		break;
	case WL_SHM_FORMAT_RGB888:
		bgr = false;
		bpp = 3;
		break;
	default:
		fprintf(stderr, "p5r-screenshot: unsupported wl_shm format 0x%x\n",
			shot->format);
		return false;
	}

	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		fprintf(stderr, "p5r-screenshot: %s: %s\n", path, strerror(errno));
		return false;
	}
	if (fprintf(f, "P6\n%u %u\n255\n", shot->width, shot->height) < 0) {
		fclose(f);
		return false;
	}

	bool invert_rows = shot->flip || shot->y_invert;
	for (uint32_t y = 0; y < shot->height; y++) {
		uint32_t row = invert_rows ? shot->height - 1 - y : y;
		const uint8_t *src = shot->data + (size_t)row * shot->stride;
		for (uint32_t x = 0; x < shot->width; x++) {
			const uint8_t *p = src + (size_t)x * bpp;
			uint8_t rgb[3];
			rgb[0] = bgr ? p[2] : p[0];
			rgb[1] = p[1];
			rgb[2] = bgr ? p[0] : p[2];
			if (fwrite(rgb, sizeof(rgb), 1, f) != 1) {
				fclose(f);
				return false;
			}
		}
	}

	if (fclose(f) != 0) {
		fprintf(stderr, "p5r-screenshot: %s: %s\n", path, strerror(errno));
		return false;
	}
	return true;
}

static void frame_handle_buffer(void *data,
		struct zwlr_screencopy_frame_v1 *frame,
		uint32_t format, uint32_t width, uint32_t height, uint32_t stride) {
	struct screenshot *shot = data;
	shot->format = format;
	shot->width = width;
	shot->height = height;
	shot->stride = stride;
	shot->data_size = (size_t)stride * height;

	int fd = create_shm_file(shot->data_size);
	if (fd < 0) {
		fprintf(stderr, "p5r-screenshot: cannot create shm file: %s\n",
			strerror(errno));
		shot->failed = true;
		return;
	}
	shot->data = mmap(NULL, shot->data_size, PROT_READ | PROT_WRITE,
		MAP_SHARED, fd, 0);
	if (shot->data == MAP_FAILED) {
		shot->data = NULL;
		fprintf(stderr, "p5r-screenshot: mmap: %s\n", strerror(errno));
		close(fd);
		shot->failed = true;
		return;
	}

	struct wl_shm_pool *pool = wl_shm_create_pool(shot->shm, fd,
		(int32_t)shot->data_size);
	if (pool == NULL) {
		fprintf(stderr, "p5r-screenshot: cannot create shm pool\n");
		close(fd);
		shot->failed = true;
		return;
	}
	shot->buffer = wl_shm_pool_create_buffer(pool, 0, (int32_t)width,
		(int32_t)height, (int32_t)stride, format);
	wl_shm_pool_destroy(pool);
	close(fd);

	if (shot->buffer == NULL) {
		fprintf(stderr, "p5r-screenshot: cannot create wl_buffer\n");
		shot->failed = true;
		return;
	}

	shot->have_frame_info = true;
	zwlr_screencopy_frame_v1_copy(frame, shot->buffer);
	wl_display_flush(shot->display);
}

static void frame_handle_flags(void *data,
		struct zwlr_screencopy_frame_v1 *frame, uint32_t flags) {
	struct screenshot *shot = data;
	shot->y_invert = (flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
}

static void frame_handle_ready(void *data,
		struct zwlr_screencopy_frame_v1 *frame,
		uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec) {
	(void)frame;
	(void)tv_sec_hi;
	(void)tv_sec_lo;
	(void)tv_nsec;
	struct screenshot *shot = data;
	shot->done = true;
	wl_display_flush(shot->display);
}

static void frame_handle_failed(void *data,
		struct zwlr_screencopy_frame_v1 *frame) {
	(void)frame;
	struct screenshot *shot = data;
	shot->failed = true;
	wl_display_flush(shot->display);
}

static void frame_handle_damage(void *data,
		struct zwlr_screencopy_frame_v1 *frame,
		uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
	(void)data;
	(void)frame;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

static void frame_handle_linux_dmabuf(void *data,
		struct zwlr_screencopy_frame_v1 *frame,
		uint32_t format, uint32_t width, uint32_t height) {
	(void)data;
	(void)frame;
	(void)format;
	(void)width;
	(void)height;
}

static void frame_handle_buffer_done(void *data,
		struct zwlr_screencopy_frame_v1 *frame) {
	(void)data;
	(void)frame;
}

static const struct zwlr_screencopy_frame_v1_listener frame_listener = {
	.buffer = frame_handle_buffer,
	.flags = frame_handle_flags,
	.ready = frame_handle_ready,
	.failed = frame_handle_failed,
	.damage = frame_handle_damage,
	.linux_dmabuf = frame_handle_linux_dmabuf,
	.buffer_done = frame_handle_buffer_done,
};

static void registry_handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct screenshot *shot = data;

	if (strcmp(interface, wl_shm_interface.name) == 0) {
		shot->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wl_output_interface.name) == 0) {
		if (shot->output == NULL) {
			shot->output = wl_registry_bind(registry, name,
				&wl_output_interface, 1);
		}
	} else if (strcmp(interface, zwlr_screencopy_manager_v1_interface.name) == 0) {
		/* Version 1 always offers a wl_shm buffer; no buffer_done needed. */
		shot->manager = wl_registry_bind(registry, name,
			&zwlr_screencopy_manager_v1_interface, 1);
	}
	(void)version;
}

static void registry_handle_global_remove(void *data,
		struct wl_registry *registry, uint32_t name) {
	(void)data;
	(void)registry;
	(void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_handle_global,
	.global_remove = registry_handle_global_remove,
};

int main(int argc, char *argv[]) {
	const char *path = "/tmp/p5r-screenshot.ppm";
	struct screenshot shot = {0};

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-n") == 0 ||
				strcmp(argv[i], "--no-flip") == 0) {
			shot.flip = false;
		} else if (strcmp(argv[i], "-f") == 0 ||
				strcmp(argv[i], "--flip") == 0) {
			shot.flip = true;
		} else if (strcmp(argv[i], "-h") == 0 ||
				strcmp(argv[i], "--help") == 0) {
			printf("usage: %s [-f|--flip] [OUTPUT.ppm]\n", argv[0]);
			return 0;
		} else if (argv[i][0] == '-') {
			fprintf(stderr, "%s: unknown option %s\n", argv[0], argv[i]);
			return 2;
		} else {
			path = argv[i];
		}
	}

	shot.display = wl_display_connect(NULL);
	if (shot.display == NULL) {
		fprintf(stderr, "p5r-screenshot: cannot connect to Wayland display "
			"(WAYLAND_DISPLAY=%s)\n", getenv("WAYLAND_DISPLAY") ?: "(unset)");
		return 1;
	}
	shot.registry = wl_display_get_registry(shot.display);
	wl_registry_add_listener(shot.registry, &registry_listener, &shot);
	if (wl_display_roundtrip(shot.display) < 0) {
		fprintf(stderr, "p5r-screenshot: registry roundtrip failed\n");
		return 1;
	}

	if (shot.shm == NULL || shot.output == NULL || shot.manager == NULL) {
		fprintf(stderr, "p5r-screenshot: compositor is missing %s%s%s\n",
			shot.shm == NULL ? "wl_shm " : "",
			shot.output == NULL ? "wl_output " : "",
			shot.manager == NULL ? "wlr-screencopy " : "");
		return 1;
	}

	shot.frame = zwlr_screencopy_manager_v1_capture_output(shot.manager, 0,
		shot.output);
	zwlr_screencopy_frame_v1_add_listener(shot.frame, &frame_listener, &shot);
	wl_display_flush(shot.display);

	while (!shot.done && !shot.failed) {
		if (wl_display_dispatch(shot.display) < 0) {
			fprintf(stderr, "p5r-screenshot: Wayland connection lost\n");
			return 1;
		}
	}

	int ret = 1;
	if (shot.done && shot.have_frame_info && shot.data != NULL) {
		if (write_ppm(path, &shot)) {
			printf("%s\n", path);
			ret = 0;
		}
	} else {
		fprintf(stderr, "p5r-screenshot: frame capture failed\n");
	}

	zwlr_screencopy_frame_v1_destroy(shot.frame);
	zwlr_screencopy_manager_v1_destroy(shot.manager);
	wl_buffer_destroy(shot.buffer);
	wl_output_destroy(shot.output);
	wl_shm_destroy(shot.shm);
	wl_registry_destroy(shot.registry);
	wl_display_disconnect(shot.display);
	if (shot.data != NULL) {
		munmap(shot.data, shot.data_size);
	}
	return ret;
}
