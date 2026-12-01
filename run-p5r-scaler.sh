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

exec "$here/build/app/p5r-scaler" "$@"
