#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings' Software Update pane in each stage of a year's release, photographed
# (out/screens/major-update/): built for the forge VM's own GTK, on its own X display, with
# a stand-in g4-update that answers --status as each stage would, and plays a download.
#   bin/forge run scripts/tests/major-update/pane-shots.sh
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
T="${G4_WORK:-$HOME/work}/major/pane"
OUT="$ROOT/out/screens/major-update"
# A display nobody else is using (other tests share this VM).
n=199; while [ -e "/tmp/.X11-unix/X$n" ] || [ -e "/tmp/.X$n-lock" ] || xdpyinfo -display ":$n" >/dev/null 2>&1; do n=$((n + 1)); done
DPY=":$n"
rm -rf "$T"; mkdir -p "$T/bin" "$T/root/etc/g4linux" "$T/home" "$T/config/gtk-3.0" "$T/runtime" "$OUT"
chmod 700 "$T/runtime"
cp -a "$ROOT/apps/settings" "$T/src"
(cd "$T/src" && make -s g4-settings CFLAGS="-O1" > "$T/build.log" 2>&1) || { cat "$T/build.log"; exit 1; }
# G4 Linux's window manager, so the window is placed and shown as on the desktop.
cp -a "$ROOT/apps/wm" "$T/wm" && (cd "$T/wm" && make -s clean >/dev/null 2>&1; make -s CFLAGS="-O1" > "$T/wm-build.log" 2>&1)
sed -e 's/^VERSION_ID=.*/VERSION_ID="2027"/' "$ROOT/branding/system/os-release" > "$T/root/etc/os-release"
# The stand-in Software Update: --status answers from $T/stage; --yes plays a download.
cat > "$T/bin/g4-update" <<'EOF'
#!/bin/bash
S=$(cat "$G4FAKE/stage")
if [ "$1" = --status ]; then
	echo "[Status]"
	case "$S" in
	major) printf 'state=available\nkind=major\nversion=2028\nshown=28\nrevision=0\nrestart=1\ndownload=612000000\ninstalled=2600000000\nname=G4 Linux 28 Central\nnotes=Central brings the desktop called Minerale to every G4, a faster browser, and Archive Utility in place of Xarchiver.\n' ;;
	ready) printf 'state=available\nkind=major\nversion=2028\nshown=28\nrestart=1\nname=G4 Linux 28 Central\nmajor_stage=ready\nmajor_name=G4 Linux 28 Central\nmajor_minutes=108\n' ;;
	kept) printf 'state=current\nmajor_stage=confirmed\nmajor_previous=G4 Linux 27 Tasman\nmajor_previous_until=%s\n' $(( $(date +%s) + 13 * 86400 )) ;;
	back) printf 'state=available\nkind=major\nversion=2028\nshown=28\nrestart=1\nname=G4 Linux 28 Central\nmajor_stage=rolled-back\nmajor_why=the packages did not install\n' ;;
	newinstall) printf 'state=new-install\ninstall_version=2027\ninstall_name=G4 Linux 27 Tasman\ninstall_url=https://g4linux.com/#download\n' ;;
	esac
	printf 'this=27\n'
	[ "$S" = newinstall ] || [ "$S" = kept ] && exit 1
	exit 0
fi
EOF
chmod 755 "$T/bin/g4-update"
# pkexec: the download, as g4-major prepare says it, slowly.
cat > "$T/bin/pkexec" <<'EOF'
#!/bin/bash
echo "Preparing G4 Linux 28 Central..."; sleep 1
echo "Fetching the package settings..."; sleep 1
echo "Working out what changes..."; sleep 1
echo "Downloading 412 packages (612 MB)..."
for i in $(seq 1 412); do echo ">>> Fetching ($i of 412) app/pkg-$i::g4linux"; [ "$i" = 160 ] && sleep 6; done
sleep 30
EOF
chmod 755 "$T/bin/pkexec"
export DISPLAY=$DPY HOME="$T/home" XDG_CONFIG_HOME="$T/config" XDG_RUNTIME_DIR="$T/runtime" XDG_CACHE_HOME="$T/home/.cache"
# (No session bus: GTK would wait on services of the forge's own session.)
unset DBUS_SESSION_BUS_ADDRESS
export G4_SETTINGS_ROOT="$T/root" G4_SETTINGS_NO_UNIQUE=1 G4FAKE="$T" PATH="$T/bin:$PATH" LANG=C.UTF-8 NO_AT_BRIDGE=1 TZ=Pacific/Auckland
BR="${G4_WORK:-$HOME/work}/buildroot-ppc"
export XDG_DATA_DIRS="$BR/usr/share:/usr/local/share:/usr/share"
printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' > "$T/config/gtk-3.0/settings.ini"
Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp > "$T/xvfb.log" 2>&1 &
xvfb=$!
app=""
trap 'kill $app $xvfb 2>/dev/null' EXIT
sleep 2
kill -0 $xvfb 2>/dev/null || { echo "Xvfb didn't start on $DPY" >&2; exit 1; }
xsetroot -solid steelblue 2>/dev/null
"$T/wm/g4-wm" > "$T/wm.log" 2>&1 &
wm=$!
trap 'kill $app $wm $xvfb 2>/dev/null' EXIT
sleep 1
shot() {   # shot STAGE [SECONDS]: start the pane at that stage, photograph it
  echo "$1" > "$T/stage"; rm -rf "$T/home/.cache"
  "$T/src/g4-settings" update > "$T/app-$1.log" 2>&1 &
  app=$!
  sleep "${2:-6}"
  import -window root "$OUT/$1.png" && echo "out/screens/major-update/$1.png"
  kill $app 2>/dev/null; wait $app 2>/dev/null
}
for s in major ready kept back newinstall; do shot "$s"; done
# The download under way: Upgrade Now pressed.
echo major > "$T/stage"; rm -rf "$T/home/.cache"
"$T/src/g4-settings" update > "$T/app-downloading.log" 2>&1 &
app=$!
sleep 6
# (Upgrade Now: the pane's suggested button, found by GTK's accessibility-free way, a
# click where major.png shows it: G4_BUTTON_AT="X Y".)
xdotool mousemove ${G4_BUTTON_AT:-489 487} click 1
sleep 9
import -window root "$OUT/downloading.png" && echo "out/screens/major-update/downloading.png"
kill $app 2>/dev/null
