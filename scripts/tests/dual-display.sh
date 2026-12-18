#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Two displays (forge VM): the menu bar and the Dock on the main display (and Launchpad,
# Search, the Dock's stacks and the screenshot toolbar with it, wherever it sits), the
# wallpaper on each, g4-wm's work area per display, and all of them following when Displays
# makes another display the main one or the displays are swapped round. Xorg's dummy driver gives two real
# RandR outputs (Xvfb takes no RandR monitors, and GTK no longer reads Xinerama). This tree's
# g4-shell, g4-wm and System Settings are built for the VM, reading G4 Linux's data from the
# build root.
#   scripts/tests/dual-display.sh
set -u
cd "$(dirname "$0")/../.."
BR=$(ls -d /home/*/work/buildroot-ppc | head -1)
T=$(mktemp -d /tmp/dual-display.XXXXXX); trap 'rm -rf $T' EXIT
mkdir -p $T/shell && cp shell/*.h $T/shell/
sed "s|#define DATA \"/usr/share/g4linux\"|#define DATA \"$BR/usr/share/g4linux\"|" shell/g4-shell.c > $T/shell/g4-shell.c
gcc -O1 -std=gnu11 -w -o $T/g4-shell $T/shell/g4-shell.c $(pkg-config --cflags --libs gtk+-3.0 alsa x11 xcomposite xext xrandr) -lm || exit 2
cp -r apps/wm $T/wm && (cd $T/wm && make -s clean && make -s g4-wm) >/dev/null 2>&1 || exit 2
cp -r apps/settings $T/settings && (cd $T/settings && make -s clean && make -s g4-settings) >/dev/null 2>&1 || exit 2
out=$(python3 scripts/tests/dual-display/shell_dualhead.py $T/g4-shell $T/wm/g4-wm 2>&1
      python3 scripts/tests/dual-display/shell_dualhead_live.py $T/g4-shell $T/wm/g4-wm $T/settings/g4-settings 2>&1
      python3 scripts/tests/dual-display/shell_popups.py $T/g4-shell $T/wm/g4-wm 2>&1)
echo "$out" | grep -E "^(ok|FAIL|==|[0-9]+ failed)"
! echo "$out" | grep -q "^FAIL"
