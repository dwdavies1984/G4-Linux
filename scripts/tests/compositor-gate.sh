#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The gate before a g4-compositor build goes to a real Mac (in the forge VM): the lock
# screen, unlocking and the saver show (compositor-lock.sh); what's on the screen is
# each window's own picture (compositor-truth.sh), as the build stands and with frames
# paced as on the GeForce FX; Activity Monitor stays right through tabs, resizing,
# minimising and desktops (compositor-activity.sh); the overview's keys
# (compositor-keys.sh); and the cube by hand, Control on the desktop and Control-Option
# anywhere (compositor-cube.sh); screenshots show the windows, also just after the screen
# wakes (compositor-scrot.sh); a window its program fades shows what's under it, kept up
# to date (compositor-fade.sh); at rest nothing wakes, and a frame that never ends is still
# ended by the watchdog (compositor-rest.sh); a wobbly window leaves nothing behind
# (compositor-wobbly.sh); a dragged window is drawn where g4-wm says it's going
# (_G4_MOVE_TO, compositor-moveto.sh); a screen larger than the chip can composite (two
# displays side by side) isn't drawn as garbage (compositor-screen-limits.sh); a window
# opening never shows the wallpaper inside its frame, a slow GTK program's included
# (compositor-firstframe.sh); a list scrolled by copying is one frame a step, not two
# (compositor-late.sh). Frames keep
# coming with a refresh that never does
# (G4_FAKE_DEAD_VBLANK=1). Exits 0 only if all pass.
#   scripts/tests/compositor-gate.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
fail=0
run() { echo "== $*"; "$@" 2>&1 | grep -v "dbus-daemon\|portal"; local e=${PIPESTATUS[0]}; echo "   exit $e"; [ $e = 0 ] || fail=1; }
run scripts/tests/compositor-lock.sh "$SRC"
run scripts/tests/compositor-lock.sh "$SRC" G4_PACE=33
run scripts/tests/compositor-lock.sh "$SRC" BYPASS=1
run scripts/tests/compositor-bypass.sh "$SRC"
run scripts/tests/compositor-screensize.sh "$SRC"
run scripts/tests/compositor-screen-limits.sh "$SRC"
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=33
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=150
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=33 EFFECTS=1
run scripts/tests/compositor-truth.sh "$SRC" G4_FAKE_DEAD_VBLANK=1
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=33 OVERLAP=1
run scripts/tests/compositor-activity.sh "$SRC"
run scripts/tests/compositor-activity.sh "$SRC" G4_PACE=33
run scripts/tests/compositor-keys.sh "$SRC"
run scripts/tests/compositor-cube.sh "$SRC"
run scripts/tests/compositor-scrot.sh "$SRC"
run scripts/tests/compositor-fade.sh "$SRC"
run scripts/tests/compositor-rest.sh "$SRC"
run scripts/tests/compositor-wobbly.sh "$SRC"
run scripts/tests/compositor-moveto.sh "$SRC"
run scripts/tests/compositor-glass.sh "$SRC"
run scripts/tests/compositor-firstframe.sh "$SRC" APPS=calculator
run scripts/tests/compositor-late.sh "$SRC"
[ $fail = 0 ] && echo "GATE: passed" || echo "GATE: FAILED"
exit $fail
