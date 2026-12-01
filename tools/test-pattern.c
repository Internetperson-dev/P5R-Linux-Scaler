/*
 * Small X11 test pattern for validating the 4K->1080p downscale.
 *
 * Draws a 3840x2160 window split into four solid quadrants, with a
 * high-frequency checkerboard band across the middle.  The left half of the
 * band has 1x1 checker cells and the right half has 2x2 cells.
 *
 * After a 2x linear downscale to 1080p the quadrants stay solid, the 1px half
 * becomes flat grey (a nearest-neighbour filter would keep hard dots), and
 * the 2px half becomes a 1px checker.  That distinguishes "bilinear" from
 * "nearest" and from "no scaling at all".
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static unsigned long rgb(int r, int g, int b) {
	return (unsigned long)r << 16 | (unsigned long)g << 8 | (unsigned long)b;
}

int main(int argc, char *argv[]) {
	int width = 3840, height = 2160;
	if (argc > 2) {
		width = atoi(argv[1]);
		height = atoi(argv[2]);
	}

	Display *dpy = XOpenDisplay(NULL);
	if (dpy == NULL) {
		fprintf(stderr, "cannot open display\n");
		return 1;
	}

	int screen = DefaultScreen(dpy);
	Visual *visual = DefaultVisual(dpy, screen);
	int depth = DefaultDepth(dpy, screen);

	Window win = XCreateSimpleWindow(dpy, RootWindow(dpy, screen),
		0, 0, width, height, 0, 0, 0);
	XSelectInput(dpy, win, ExposureMask | StructureNotifyMask);
	XMapWindow(dpy, win);

	XImage *img = XCreateImage(dpy, visual, depth, ZPixmap, 0, NULL,
		width, height, 32, 0);
	if (img == NULL) {
		fprintf(stderr, "cannot create image\n");
		return 1;
	}
	img->data = calloc((size_t)img->bytes_per_line, height);
	if (img->data == NULL) {
		fprintf(stderr, "out of memory\n");
		return 1;
	}

	unsigned long colors[4] = {
		rgb(255, 32, 32),   /* top-left: red */
		rgb(32, 255, 32),   /* top-right: green */
		rgb(32, 32, 255),   /* bottom-left: blue */
		rgb(255, 255, 255), /* bottom-right: white */
	};
	unsigned long black = rgb(0, 0, 0);

	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			int qx = x >= width / 2;
			int qy = y >= height / 2;
			unsigned long pixel = colors[qy * 2 + qx];

			if (y > height / 2 - 120 && y < height / 2 + 120) {
				int cell_size = x < width / 2 ? 1 : 2;
				int cell = ((x / cell_size) + (y / cell_size)) & 1;
				pixel = cell ? black : colors[3];
			}
			XPutPixel(img, x, y, pixel);
		}
	}

	/* P5R_TEST_ANIMATE keeps repainting so the compositor must regenerate
	 * every frame's damage.  Useful when checking screencopy/damage paths. */
	bool animate = getenv("P5R_TEST_ANIMATE") != NULL;

	for (;;) {
		if (animate) {
			while (XPending(dpy) > 0) {
				XEvent ev;
				XNextEvent(dpy, &ev);
				if (ev.type == KeyPress) {
					goto done;
				}
			}
			XPutImage(dpy, win, DefaultGC(dpy, screen), img,
				0, 0, 0, 0, width, height);
			XFlush(dpy);
			struct timespec delay = { .tv_nsec = 50000000 };
			nanosleep(&delay, NULL);
			continue;
		}

		XEvent ev;
		XNextEvent(dpy, &ev);
		if (ev.type == Expose) {
			XPutImage(dpy, win, DefaultGC(dpy, screen), img,
				0, 0, 0, 0, width, height);
		} else if (ev.type == KeyPress) {
			break;
		}
	}

done:
	img->data = NULL;
	XDestroyImage(img);
	XCloseDisplay(dpy);
	return 0;
}
