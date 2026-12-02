#!/bin/sh
# Wrapper for launching a game through p5r-scaler.
#
# Steam launch options:
#   "/path/to/run-p5r-scaler.sh" -- %command%
#
# The binary carries an $ORIGIN-relative RUNPATH to build/prefix/lib, so no
# LD_LIBRARY_PATH is needed (and none is leaked into the game's environment).
set -eu

self=$(readlink -f -- "$0")
here=$(dirname -- "$self")

# Steam works out which game a controller config belongs to from the focused
# host window.  The game runs inside the nested compositor, so the host only
# ever sees p5r-scaler's window; Steam Input can end up activating the Steam
# client's own config (or nothing at all) instead of the game's.  Do not rely
# on it: let Proton talk to the physical controller directly.  Wine maps
# DualShock/DualSense hidraw devices to XInput, which is what P5R uses.
# Set P5R_USE_STEAM_INPUT=1 to keep Steam Input in charge instead.
#
# Everything else is left exactly as the user configured it, including
# PROTON_DISABLE_HIDRAW (some games need it).
if [ "${P5R_USE_STEAM_INPUT:-0}" != "1" ]; then
	export PROTON_NO_STEAMINPUT=1
fi

exec "$here/build/app/p5r-scaler" "$@"
