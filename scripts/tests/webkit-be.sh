#!/bin/bash
# WebKit's SIMD text code on the PowerPC (big-endian) build: opens
# scripts/tests/webkit-be.html in G4 Linux's browser in the preview (the build
# root, run under PowerPC emulation) and reads the verdict from the window title.
# Run in the VM with the preview's session up (scripts/preview.sh start, session).
# Exit 0 when every check is right; out/screens/tests/webkit-be.png shows the rows.
set -u
cd "$(dirname "$0")/../.."
M=~/work/preview/root
sudo install -m 644 scripts/tests/webkit-be.html "$M/tmp/webkit-be.html"
sudo pkill -u 1000 -f "[W]ebKit|[g]4-browser" 2>/dev/null; sleep 2
shell=$(pgrep -u 1000 -f "ppc-binfmt-P /usr/bin/g4-shell" | head -n 1)
bus=""
[ -n "$shell" ] && bus=$(sudo cat "/proc/$shell/environ" | tr '\0' '\n' | grep '^DBUS_SESSION_BUS_ADDRESS=')
scripts/preview.sh user "$bus nohup g4-browser file:///tmp/webkit-be.html >/tmp/webkit-be.log 2>&1 &"
verdict=""
for _ in $(seq 1 60); do
  sleep 5
  verdict=$(scripts/preview.sh user "xwininfo -root -tree" 2>/dev/null |
    grep -o 'WebKit big-endian checks: [A-Z][^"]*' | head -n 1)
  case "$verdict" in *PASS*|*FAIL*) break ;; esac
done
scripts/preview.sh user "xscreensaver-command -deactivate >/dev/null 2>&1; true"
scripts/preview.sh shot tests/webkit-be >/dev/null 2>&1
sudo pkill -u 1000 -f "[W]ebKit|[g]4-browser" 2>/dev/null
echo "${verdict:-no verdict: the page did not finish loading}"
case "$verdict" in *PASS) exit 0 ;; *) exit 1 ;; esac
