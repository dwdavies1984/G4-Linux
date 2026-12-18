#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The desktop's effects, one at a time, and how each went, from g4-compositor's own
# timing. Runs on the Mac, as root, with the compositor started with --debug and its
# output in LOG (default /tmp/g4-compositor.log). Uses a test window of its own (an
# xterm, class FxTest) and XP, xpointer with its "activate" step (scripts/tests).
#
#   scripts/perf/effects.sh
#
# For each: the compositor's line for its run of frames ("Genie, minimising: 17
# frames in 0.51 s, 31.3 a second; the longest gap 35 ms, 0 late; ..."). The aim
# (docs/plan-27.md, section 4): 30 a second, none late. Other activity on the screen
# while it runs mixes into the numbers: run it with the Mac otherwise quiet.
L=${LOG:-/tmp/g4-compositor.log}
P=${XP:-/var/tmp/dock-test/xpointer}
A=${ASUSER:-/var/tmp/gpu/asuser.sh}
mark() { n=$(wc -l < "$L"); }
show() { sleep 2.3; echo "== $1"; tail -n +$((n+1)) "$L" | grep -E "a second; the longest|effects played" | sed 's/^g4-compositor: /   /'; }
# The pointer along the Dock and back, as a hand moves it (every 16 ms).
sweep="move 150 738"
for x in $(seq 160 6 870) $(seq 870 -6 160); do sweep="$sweep sleep 16 move $x 738"; done
mark; $A "$P $sweep sleep 300 move 512 300"; sleep 0.5; show "the Dock, the pointer along it and back"
mark; $A "xterm -geometry 70x20+250+150 -title fxtest -class FxTest >/dev/null 2>&1 &"; sleep 2; show "a window opening"
mark; $A "$P move 400 300 click sleep 300 key m super"; sleep 1.5; show "Genie: minimise"
mark; $A "$P activate FxTest"; sleep 1.5; show "Genie: restore"
mark; $A "$P key F9"; sleep 1.3; $A "$P key F9"; sleep 1; show "All Windows (F9), in and out"
mark; $A "$P move 20 11 click sleep 900 key Escape"; sleep 1; show "the G4 menu"
mark; $A "$P move 400 300 click sleep 300 key w super"; sleep 1.5; show "a window closing"
pgrep -f "class FxTest" >/dev/null && echo "(the test window is still open)"
