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

# Do not touch input or Proton environment variables.  Steam Input settings
# and all PROTON_* variables are left exactly as configured by the user.

exec "$here/build/app/p5r-scaler" "$@"
