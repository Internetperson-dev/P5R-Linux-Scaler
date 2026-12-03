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

# By default, leave Steam Input and all PROTON_* variables exactly as the
# user configured them.  Steam Input can be unreliable for a nested window
# because Steam matches controller configs to the focused host window, but
# some setups/games prefer it.  Set P5R_USE_NATIVE_INPUT=1 to bypass Steam
# Input and let Proton talk to the controller directly.
if [ "${P5R_USE_NATIVE_INPUT:-0}" = "1" ]; then
	export PROTON_NO_STEAMINPUT=1
fi

exec "$here/build/app/p5r-scaler" "$@"
