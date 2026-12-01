# p5r-linux-scaler

A tiny Wayland-native alternative to the one thing gamescope is doing for
Persona 5 Royal: render the game at **3840x2160** and downscale it to the
real **1920x1080** display with a single bilinear filter.

```
game / Xwayland  ->  3840x2160 logical output
                          |
                          |  GL_LINEAR downscale (wlroots scene)
                          v
                 1920x1080 nested Wayland surface
                          |
                          v
                     your Wayland session
```

The game is not aware that it is being scaled.  Xwayland is started rootful
with a 4K X screen (`-geometry 3840x2160`), so the game sees a genuine 4K
display and renders its HUD/text exactly as it does under
`gamescope -W 3840 -H 2160 -w 3840 -h 2160`.

This reproduces gamescope's default path rather than approximating it:

* gamescope's default `--filter` is `linear` (bilinear, no mipmaps).
* wlroots' scene renderer supports `output->scale < 1` and samples surfaces
  down into the output buffer with `GL_LINEAR`.
* The compositor pins the nested output's logical size to 3840x2160 while the
  real host window stays at the display's physical size.  For a 1080p host
  that means `scale = 0.5` and a 4K -> 1080p bilinear downscale.
* No FSR, no sharpening, no extra passes.  That is what makes the HUD look the
  way it does under gamescope.

## Status

Verified on this machine (GNOME 51 Wayland, NVIDIA RTX 3050, 1920x1080):

* nested fullscreen output: physical `1920x1080`, scale `0.5`,
  logical `3840x2160`
* rootful Xwayland: X screen `3840x2160`, RandR output `3840x2160`
* OpenGL direct rendering through Xwayland (NVIDIA GL 4.6)
* 3840x2160 X11 and Wayland/Vulkan clients render through the downscaler
* 1px checker detail at 4K averages to flat grey at 1080p, i.e. the output is
  bilinear-filtered rather than nearest-neighbour or 1:1 cropped
* clean exit when the game exits (also when the host window is closed, or if
  Xwayland dies unexpectedly)
* the game's exit status is propagated as the compositor's exit status
* Alt+Tab stays inside the nested window: the host sends
  `zwp_keyboard_shortcuts_inhibitor_v1.active`, and injected Alt+Tab keypresses
  arrive at the compositor instead of switching host windows
* a PS4 controller is reported as XInput slot 0 inside the game's Proton
  prefix when launched through the wrapper (checked with a small
  `XInputGetState` client in that prefix)

## Build

```sh
./scripts/build.sh
```

The script builds a patched wlroots 0.20 (Wayland backend + GLES2 renderer),
wayland-protocols 1.47, and the compositor into `build/prefix` and
`build/app`.  It needs `gcc`, `ninja`, `pkg-config`, `wayland-scanner`,
Xwayland, EGL/GLESv2 and the usual Wayland client/server development packages.

The wlroots changes live in `patches/`:

* `wlroots-0.20-nested-fullscreen.patch` adds
  `wlr_wl_output_set_fullscreen()`, since wlroots has no public API to put a
  nested output's xdg_toplevel into fullscreen.
* `wlroots-0.20-screencopy-xrgb.patch` makes shm screencopy prefer a 32-bit
  pixel format.  Some GLES drivers return 24-bit `GL_RGB` readbacks with mixed
  row orientation, which made `p5r-screenshot` captures unreliable.

## Usage

Directly:

```sh
./run-p5r-scaler.sh -- <command> [args...]
```

`<command>` runs once the X display is ready.  The compositor exits when that
command exits.  For example:

```sh
./run-p5r-scaler.sh -- vkcube
./run-p5r-scaler.sh -s 'xterm'
```

In Steam, set the game's launch options to:

```text
"/home/ram/Projects/p5r-linux-scaler/run-p5r-scaler.sh" -- %command%
```

Then launch the game normally.  Steam's `%command%` runs inside the private
4K Xwayland, so the game gets a 4K screen while the compositor's window is the
real 1080p display.

This machine uses the native Steam package (`/usr/bin/steam`); the wrapper
runs on the host before Proton starts, so Steam's Linux runtime container
inherits the compositor's temporary `DISPLAY` and Wayland socket.

Options:

```text
-W, --render-width N    internal render width  (default 3840)
-H, --render-height N   internal render height (default 2160)
-f, --fullscreen        fullscreen the nested window (default)
-w, --windowed          do not fullscreen the nested window
-x, --xwayland          start a rootful 4K Xwayland (default)
-X, --no-xwayland       do not start Xwayland (Wayland clients only)
-g, --grab-alt-tab      keep Alt+Tab inside the game (default)
-G, --no-grab-alt-tab   let the host compositor handle Alt+Tab
-s, --startup CMD       run CMD through /bin/sh once the display is ready
-h, --help              show help
```

`-W`/`-H` control the logical resolution the game sees.  The physical output
size still comes from the host window, so the scale is recomputed whenever the
window is resized.

There is deliberately no compositor quit shortcut: every key is forwarded to
the game.  Exit the game normally (the compositor then shuts down) or kill the
`p5r-scaler` process.

## Screenshots

`p5r-screenshot` captures one frame of the compositor's own **already
downscaled** output, so it contains exactly what the nested window shows and
nothing from the surrounding desktop.  Run it while the compositor is up, with
`WAYLAND_DISPLAY` pointing at the compositor's socket:

```sh
WAYLAND_DISPLAY=wayland-1 ./build/app/p5r-screenshot /tmp/p5r.ppm
```

The output is a binary PPM (P6), which ImageMagick, GIMP, ffmpeg and PIL can
read directly.  On the same setup used for development, the capture matches a
host screenshot of the fullscreen window pixel for pixel, confirming that the
capture is not the part doing the scaling.

* `-f`, `--flip` forces a vertical flip if a driver returns a bottom-up image
  without setting the protocol's `Y_INVERT` flag.
* Set `P5R_SCALER_FULL_DAMAGE=1` on the compositor to force full-frame damage
  each frame.  This is only useful for consistent captures of animated content;
  normal play does not need it.

## Input

* Keyboard and mouse events are forwarded to Xwayland and the game.  Keyboard
  layout and pointer acceleration come from the host session.  Apart from the
  Alt+Tab grab below, the compositor reserves no shortcuts, so Alt+Escape,
  F-keys, mod hotkeys, etc. reach the game unchanged (unless the host
  compositor itself grabs them).
* Alt+Tab is grabbed so it cannot switch away from the game (enabled by
  default).  The compositor uses the host's
  `zwp_keyboard_shortcuts_inhibit_manager_v1` protocol: while the nested
  window has keyboard focus, GNOME stops processing its own shortcuts and
  forwards Alt+Tab to the compositor, which sends it to the game.  This avoids
  the focus-loss bugs that Alt-tabbing out and back can cause in P5R.  Use
  `-G`/`--no-grab-alt-tab` to restore the old behaviour where the host handles
  Alt+Tab.  When the host window loses keyboard focus, wlroots releases every
  held key, so the game does not keep a stuck Alt/Ctrl; when focus returns the
  game gets the keys again.
* Mouse motion, buttons and scroll are forwarded.  Host coordinates are mapped
  into the 3840x2160 logical screen (2x at 1080p), so clicks land where the
  game expects them.  Pointer lock/confinement and relative-pointer
  (`gamescope --force-grab-cursor`) are not implemented: the host cursor can
  reach the screen edges, which can affect mouse-look games.  P5R is
  controller-driven, so this does not matter for normal play.
* Controller input does not pass through the compositor: Proton reads the
  evdev/hidraw device directly, exactly as it does without it.  Connect the
  controller **before** launching P5R, because the game enumerates gamepads at
  startup.
* `run-p5r-scaler.sh` forces Proton's native controller path
  (`PROTON_NO_STEAMINPUT=1`) and clears any `PROTON_DISABLE_HIDRAW` override.
  Steam decides which per-game controller config is active from the focused
  host window, but the game runs inside the nested compositor, so the host
  only sees the p5r-scaler window.  Steam Input can therefore activate the
  Steam client's config (or none) instead of the game's.  Native input does
  not depend on that detection: Wine exposes DualShock/DualSense hidraw
  devices as XInput, which P5R supports.  Set `P5R_USE_STEAM_INPUT=1` in the
  environment to keep Steam Input in charge instead (useful for custom
  mappings, but the config may not activate while the game is nested).
* An old `PROTON_DISABLE_HIDRAW=1` launch option is not needed: this GE-Proton
  build maps Sony hidraw devices to XInput by default
  (`PROTON_SONY_AUTO_XINPUT=1`).  The wrapper clears it anyway, so a stale
  launch option cannot disable the native controller path.

## Notes / limitations

* A Wayland host compositor is required (the nested backend is wlroots'
  Wayland backend).  It does not take over DRM like a full gamescope session.
* The game must be an X11 application (Proton/DXVK) or a normal xdg-shell
  Wayland client.  P5R is D3D11 -> DXVK, so it uses the rootful Xwayland path.
* HDR, VRR, embedded/Steam integration and gamescope's input grabs are not
  implemented.  P5R is controller driven, so pointer grabs are not needed.
* Xwayland runs rootful with a fixed 3840x2160 screen.  In that mode it
  advertises extra fake RandR modes (5120x2880 is marked `+preferred`) even
  though the screen never actually changes size.  Keep the game at 3840x2160
  (P5R is already set to that from gamescope use); a game that creates a
  5120x2880 window would be cropped to the top-left 3840x2160.  Rootless
  Xwayland would avoid this, but needs full X11 window management here.
* Unlike gamescope, `-w` is a windowed-mode toggle; the render size is
  `-W`/`-H`.  The output size is always the host window size, so there is no
  separate `-w`/`-h` output resolution.
* Native Steam can launch games that live in another Steam library, including
  the Flatpak library.  If you run *Flatpak* Steam, its launch options execute
  inside the Flatpak sandbox; run this compositor from a host context instead
  (for example `flatpak-spawn --host`) so it can use the host Wayland session
  and host libraries.
* `tools/test-pattern.c` is a small X11 pattern generator (build target
  `p5r-test-pattern`) for checking the downscale: four solid quadrants plus a
  checkerboard band whose left half has 1px cells and right half 2px cells.
  After 4K -> 1080p the quadrants stay solid, the 1px half collapses to flat
  grey (bilinear; nearest-neighbour would keep hard dots), and the 2px half
  becomes a 1px checker.
