# P5R-Linux-Scaler

An AI-written alternative to using Gamescope to upsample Persona 5 Royal.

Why? Persona 5 Royal looks better upsampled through Gamescope / the Linux
compositor side:

<img width="1920" height="1080" alt="Pasted image 20260906135725" src="https://github.com/user-attachments/assets/67bd0dde-cf4d-4b93-a782-e7f037bdf6e6" />

<img width="1920" height="1080" alt="Pasted image 20260906131128" src="https://github.com/user-attachments/assets/683ca269-7e29-477a-a14c-a85f55a6fba8" />

Compare 1080P on your system to Gamescope's 4K option.

```sh
gamescope -e -W 3840 -H 2160 -w 3840 -h 2160 -f --force-grab-cursor
```

Gamescope has its issues such as clunky use flag options, a black screen when loading the game through Gamescope using Steam's launch options (As of 2026-12-01), and Gamescope often having stability issues when updating.


* Alt+Tab is kept inside the game by default, which also avoids the focus-loss
  crash in the [P5R Enhanced](https://www.patreon.com/huutaiii/posts/p5r-enhanced-fsr-157194073)
  upscaler mod.
Controlers should be plugged in before starting the game (To do, see if this isa P5R-Linux-Scaler issue and if so fix it)

## How it works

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

The game is not aware that it is being scaled. Xwayland is started rootful
with a 4K X screen (`-geometry 3840x2160`), so the game sees a genuine 4K
display and renders its HUD/text exactly as it does under
`gamescope -W 3840 -H 2160 -w 3840 -h 2160`.

This reproduces Gamescope's default path rather than approximating it:

* Gamescope's default `--filter` is `linear` (bilinear, no mipmaps).
* wlroots' scene renderer supports `output->scale < 1` and samples surfaces
  down into the output buffer with `GL_LINEAR`.
* The compositor pins the nested output's logical size to 3840x2160 while the
  real host window stays at the display's physical size. For a 1080p host that
  means `scale = 0.5` and a 4K -> 1080p bilinear downscale.
* No FSR, no sharpening, no extra passes. That is what makes the HUD look the
  way it does under Gamescope.

Verified on the development machine (GNOME 51 Wayland, NVIDIA RTX 3050,
1920x1080):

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

## Install

You need a **Wayland session** (GNOME, KDE Plasma, Sway, ...), a compiler and
the Wayland/EGL development headers. Xwayland is required for Proton games.
Everything is built inside the checkout; nothing is installed system-wide.

### Dependencies

Arch Linux / CachyOS:

```sh
sudo pacman -S --needed base-devel git python ninja pkgconf curl \
    wayland wayland-protocols libdrm mesa libglvnd xorg-xwayland \
    libxkbcommon pixman
```

Debian / Ubuntu:

```sh
sudo apt install build-essential git python3-venv ninja-build pkg-config \
    curl patch libwayland-dev wayland-protocols libdrm-dev libegl-dev \
    libgles-dev libgbm-dev libxkbcommon-dev libpixman-1-dev libx11-dev \
    xwayland
```

Fedora:

```sh
sudo dnf install gcc git python3-virtualenv ninja-build pkgconf-pkg-config \
    curl patch wayland-devel wayland-protocols-devel libdrm-devel \
    mesa-libEGL-devel mesa-libGLES-devel mesa-libgbm-devel \
    libxkbcommon-devel pixman-devel libX11-devel xorg-x11-server-Xwayland
```

### Build

```sh
git clone https://github.com/Internetperson-dev/P5R-Linux-Scaler.git
cd P5R-Linux-Scaler
./scripts/build.sh
```

An example Persona 5 Royal launch option would be: 

`PROTON_LOG=1 PROTON_DISABLE_HIDRAW=1 W"/home/user/Projects/p5r-linux-scaler/run-p5r-scaler.sh" -- %command%`
