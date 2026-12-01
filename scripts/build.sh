#!/bin/sh
# Build/install the patched wlroots and the p5r-scaler compositor.
#
# The first run needs network access for meson and wayland-protocols.
# Later runs are offline and only rebuild what changed.
set -eu

root=$(cd "$(dirname -- "$0")/.." && pwd)
prefix="$root/build/prefix"
wlsrc="$root/gamescope/subprojects/wlroots"
wpversion=1.47

export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:$prefix/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export CFLAGS="-I$prefix/include ${CFLAGS:-}"

meson_bin="$root/.venv/bin/meson"
if [ ! -x "$meson_bin" ]; then
	echo "==> Creating Python virtualenv with meson"
	python3 -m venv "$root/.venv"
	"$root/.venv/bin/pip" install meson
fi

if [ ! -d "$wlsrc" ]; then
	echo "wlroots source not found at $wlsrc" >&2
	echo "Expected the wlroots 0.20 source tree at that path." >&2
	exit 1
fi

if ! pkg-config --exists wayland-protocols ||
		[ "$(pkg-config --variable=pkgdatadir wayland-protocols)" != \
			"$prefix/share/wayland-protocols" ]; then
	echo "==> Building wayland-protocols $wpversion"
	mkdir -p "$root/build/src"
	wpsrc="$root/build/src/wayland-protocols-$wpversion"
	if [ ! -d "$wpsrc" ]; then
		curl -fL \
			"https://gitlab.freedesktop.org/wayland/wayland-protocols/-/archive/$wpversion/wayland-protocols-$wpversion.tar.gz" |
			tar xz -C "$root/build/src"
	fi
	setup_args="--prefix=$prefix -Dtests=false"
	if [ -f "$root/build/wp/build.ninja" ]; then
		"$meson_bin" setup --reconfigure $setup_args \
			"$root/build/wp" "$wpsrc"
	else
		"$meson_bin" setup $setup_args "$root/build/wp" "$wpsrc"
	fi
	ninja -C "$root/build/wp" install
fi

if ! grep -q wlr_wl_output_set_fullscreen \
		"$wlsrc/include/wlr/backend/wayland.h"; then
	echo "==> Applying nested-output fullscreen patch to wlroots"
	patch -d "$wlsrc" -p1 < \
		"$root/patches/wlroots-0.20-nested-fullscreen.patch"
fi

if ! grep -q "24-bit readback" "$wlsrc/types/wlr_screencopy_v1.c"; then
	echo "==> Applying 32-bit screencopy readback patch to wlroots"
	patch -d "$wlsrc" -p1 < \
		"$root/patches/wlroots-0.20-screencopy-xrgb.patch"
fi

echo "==> Building wlroots"
# auto_features=disabled + backends=auto builds only the always-on Wayland
# backend (headless/multi as well), skipping drm/libinput/x11.  Only the
# GLES2 renderer and the GBM allocator are needed for nested output.
wlr_args="-Drenderers=gles2 -Dbackends=auto -Dauto_features=disabled"
wlr_args="$wlr_args -Dallocators=gbm -Dsession=disabled -Dxwayland=disabled"
wlr_args="$wlr_args -Dcolor-management=disabled -Dlibliftoff=disabled"
wlr_args="$wlr_args -Dxcb-errors=disabled -Dexamples=false -Dwerror=false"
wlr_args="$wlr_args --buildtype=release --prefix=$prefix"
if [ -f "$wlsrc/build/build.ninja" ]; then
	"$meson_bin" setup --reconfigure $wlr_args "$wlsrc/build" "$wlsrc"
else
	"$meson_bin" setup $wlr_args "$wlsrc/build" "$wlsrc"
fi
ninja -C "$wlsrc/build" install

echo "==> Building p5r-scaler"
app_args="--buildtype=release --prefix=$prefix"
if [ -f "$root/build/app/build.ninja" ]; then
	"$meson_bin" setup --reconfigure $app_args "$root/build/app" "$root"
else
	"$meson_bin" setup $app_args "$root/build/app" "$root"
fi
ninja -C "$root/build/app"

echo "==> Done"
echo "Run it directly:   $root/run-p5r-scaler.sh -- <command>"
echo "Steam launch opt:  \"$root/run-p5r-scaler.sh\" -- %command%"
