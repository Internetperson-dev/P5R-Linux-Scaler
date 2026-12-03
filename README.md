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


* Alt+Tab behaves normally on the host: it switches windows as usual, but the
  game never receives the chord (it sees the same thing as if only Alt was
  pressed). That keeps the chord away from the
  [P5R Enhanced](https://www.patreon.com/huutaiii/posts/p5r-enhanced-fsr-157194073)
  upscaler mod. The compositor does not ask the desktop to inhibit shortcuts,
  so there is no "allow this app to inhibit shortcuts" prompt.
- Controllers should be plugged in before starting the game. Steam Input is
  left in charge when it is enabled for Persona 5 Royal. The host Steam client
  cannot see which window is focused inside a nested Wayland compositor, so
  the scaler also uses Steam's own focus pin
  (`steam://forceinputappid/<appid>`) for the launched game while its window
  is present, and restores the Desktop layout when the compositor exits. This
  changes no controller configuration or environment variables and leaves
  Steam Input enabled; it only tells Steam which app owns the controller.
  The compositor still advertises the nested display and a real X11
  window-manager focus identity (`_NET_ACTIVE_WINDOW`, `STEAM_GAME`,
  `STEAM_INPUT_FOCUS`, and Gamescope's `GAMESCOPE_FOCUSED_*` properties) for
  Wine, the overlay, and games that do not rely on the pin. If Steam Input is
  not driving the controller, the compositor mirrors the physical gamepad
  into the nested session and keeps its real identity, so PlayStation 4/5,
  Xbox 360/One/Series, Nintendo Switch Pro/Joy-Con, and Switch 2 Pro
  controllers are seen by the game with the correct VID/PID rather than as a
  generic Xbox pad. Steam's own virtual pads and the compositor's mirrors are
  skipped to avoid duplicates. The compositor also exports the same
  nested-display variables Gamescope uses (`STEAM_GAME_DISPLAY_0`,
  `STEAM_MULTIPLE_XWAYLANDS`, `GAMESCOPE_WAYLAND_DISPLAY`, and
  `XDG_CURRENT_DESKTOP=gamescope`).
- This is Wayland only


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

```text
PROTON_LOG=1 PROTON_DISABLE_HIDRAW=1 "/home/user/Projects/p5r-linux-scaler/run-p5r-scaler.sh" -- %command%
```

The wrapper does not touch input or Proton environment variables. Steam Input
settings and all `PROTON_*` variables pass through exactly as configured,
including `PROTON_DISABLE_HIDRAW`. The Steam Input layout pin described above
is performed by the compositor through Steam's own URL, only when Steam
launched the game.
