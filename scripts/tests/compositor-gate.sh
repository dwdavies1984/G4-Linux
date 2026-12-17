#!/bin/bash
# The gate before a g4-compositor build goes to a real Mac (in the forge VM): the lock
# screen, unlocking and the saver show (compositor-lock.sh); what's on the screen is
# each window's own picture (compositor-truth.sh), as the build stands and with frames
# paced as on the GeForce FX; Activity Monitor stays right through tabs, resizing,
# minimising and desktops (compositor-activity.sh); and the overview's keys
# (compositor-keys.sh). Exits 0 only if all pass.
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
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=33
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=150
run scripts/tests/compositor-truth.sh "$SRC" G4_PACE=33 EFFECTS=1
run scripts/tests/compositor-activity.sh "$SRC"
run scripts/tests/compositor-activity.sh "$SRC" G4_PACE=33
run scripts/tests/compositor-keys.sh "$SRC"
[ $fail = 0 ] && echo "GATE: passed" || echo "GATE: FAILED"
exit $fail
