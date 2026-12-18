#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Open each of G4 Linux's programs in the live preview (scripts/preview.sh),
# wait for its window, photograph it, and close it. A program whose window
# never appears is a failure. Runs inside the forge VM, with the preview up:
#
#   bin/forge run scripts/tests/apps-smoke.sh [NAME...]     default: all of them
#
# Screenshots go to out/screens/apps/NAME.png, a summary to out/logs/apps-smoke.log.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"
P=scripts/preview.sh
X() { DISPLAY=:1 xdotool "$@"; }

# A PDF to open: any the system has.
PDF=$(cd "$HOME/work/preview/root" 2>/dev/null && find usr/share/doc -name '*.pdf' 2>/dev/null | head -n 1)
# NAME|COMMAND|WINDOW CLASS to wait for|seconds to allow (emulation is slow)
APPS='browser|g4-browser https://www.gentoo.org|g4-browser|240
vlc|vlc|vlc|180
music|g4-music|g4-music|120
torrents|qbittorrent|qbittorrent|180
files|g4-files|g4-files|60
terminal|g4-terminal|g4-terminal|60
editor|g4-text|g4-text|60
pictures|g4-pictures /usr/share/g4linux/wallpapers/AltiVec.jpg|g4-pictures|60
pdf|mupdf /PDF_FILE|mupdf|60
netsurf|netsurf-gtk3|netsurf-gtk3|120
calculator|g4-calculator|g4-calculator|60
archive|g4-archive|g4-archive|60
claude|g4-terminal --title=Claude --role=claude -x claude-g4|g4-terminal|60
chat|g4-terminal --title=WeeChat --role=weechat -x weechat|g4-terminal|60
geany|geany|geany|90
store|env G4_STORE_OFFLINE=1 g4-store|g4-store|120
help|g4-help|g4-help|120'
# (mpv isn't here: under the emulator its threads race for X resource IDs and X
# refuses its window (BadIDChoice on CreateCursor). It plays on real Macs.)
APPS=${APPS//\/PDF_FILE//$PDF}

mkdir -p out/screens/apps out/logs
: > out/logs/apps-smoke.log
pass=0; fail=0
while IFS='|' read -r name cmd class wait; do
  [ $# -gt 0 ] && ! printf '%s\n' "$@" | grep -qx "$name" && continue
  before=$(DISPLAY=:1 xdotool search --onlyvisible --class "$class" 2>/dev/null | sort)
  $P run $cmd
  win=""
  for ((i = 0; i < wait; i += 3)); do
    sleep 3
    win=$(comm -13 <(echo "$before") <(DISPLAY=:1 xdotool search --onlyvisible --class "$class" 2>/dev/null | sort) | head -n 1)
    [ -n "$win" ] && break
  done
  if [ -n "$win" ]; then
    sleep 6     # let it finish drawing
    $P shot "apps/$name" >/dev/null
    echo "PASS $name (window after ${i}s)" | tee -a out/logs/apps-smoke.log
    pass=$((pass + 1))
    X windowclose "$win" 2>/dev/null || X windowkill "$win" 2>/dev/null
    sleep 3
  else
    $P shot "apps/$name-FAILED" >/dev/null
    echo "FAIL $name: no $class window in ${wait}s ($cmd)" | tee -a out/logs/apps-smoke.log
    fail=$((fail + 1))
  fi
done <<< "$APPS"
echo "apps: $pass passed, $fail failed" | tee -a out/logs/apps-smoke.log
[ "$fail" -eq 0 ]
