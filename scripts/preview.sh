#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# See G4 Linux's real desktop, live: its PowerPC programs, run through QEMU on
# a virtual 1024x768 screen (the 12-inch PowerBook's) inside the forge VM.
#
#   bin/forge run scripts/preview.sh start       start it; then open on the Mac
#                                                http://localhost:6080/g4.html
#   bin/forge run scripts/preview.sh session     (re)start the desktop session
#   bin/forge run scripts/preview.sh run CMD...  start a program on that screen
#   bin/forge run scripts/preview.sh root CMD... run a command in there as root
#   bin/forge run scripts/preview.sh shot NAME   save out/screens/NAME.png
#   bin/forge run scripts/preview.sh stop        stop it and undo the mounts
#
# The system is a copy-on-write view of the build root: nothing done in the
# preview reaches the build. The screen can only be reached from this Mac.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
P="$WORK/preview"; M="$P/root"
D=1                       # X display
VNC=5901; WEB=6080        # only on 127.0.0.1; Lima passes them to the Mac
WHO=g4                    # the preview's account

# as_user CMD: run a shell command in the preview as its user, on its screen,
# on a machine called "powerbook".
as_user() {
  sudo unshare --uts /bin/sh -c '
    hostname powerbook
    exec chroot --userspec="$2:$2" --groups="$2,audio,video,users" "$1" /usr/bin/env -i \
      HOME="/home/$2" USER="$2" LOGNAME="$2" SHELL=/bin/bash QEMU_CPU="$3" DISPLAY=":$4" \
      LANG=en_NZ.UTF-8 LANGUAGE=en_NZ:en_GB:en XDG_RUNTIME_DIR="/run/user/1000" \
      PATH=/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin \
      /bin/bash -c "cd; $5"' sh "$M" "$WHO" "$QEMU_CPU" "$D" "$1"
}

mounts() {
  mkdir -p "$P/upper" "$P/ovl" "$M"
  mountpoint -q "$M" || sudo mount -t overlay overlay \
    -o "lowerdir=$BR,upperdir=$P/upper,workdir=$P/ovl" "$M"
  chroot_mount "$M"
  sudo mkdir -p "$M/tmp/.X11-unix"
  mountpoint -q "$M/tmp/.X11-unix" || sudo mount --bind /tmp/.X11-unix "$M/tmp/.X11-unix"
}

# detach LOG CMD...: leave CMD running after this script and its connection end.
detach() { local log="$1"; shift; setsid nohup "$@" > "$log" 2>&1 < /dev/null & disown; }

screen() {
  sudo mkdir -p -m 1777 /tmp/.X11-unix
  if ! pgrep -f "Xtigervnc :$D " >/dev/null; then
    detach "$P/xvnc.log" Xtigervnc ":$D" -geometry 1024x768 -depth 24 -dpi 96 -rfbport "$VNC" \
      -localhost -SecurityTypes None -AlwaysShared -desktop "G4 Linux" -ac
    sleep 2
  fi
  # The browser viewer, opening straight onto the screen.
  mkdir -p "$P/web"
  cp -a /usr/share/novnc/. "$P/web/"
  cat > "$P/web/g4.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>G4 Linux: live preview</title>
<meta http-equiv="refresh" content="0; url=vnc.html?autoconnect=1&reconnect=1&reconnect_delay=1500&resize=scale&show_dot=1&bell=0">
HTML
  if ! pgrep -f "websockify.*$WEB" >/dev/null; then
    detach "$P/web.log" websockify --web "$P/web" "127.0.0.1:$WEB" "127.0.0.1:$VNC"
    sleep 1
  fi
}

setup() {
  [ -e "$M/etc/.preview-ready" ] && return 0
  log "First start: applying the system's settings and making an account"
  in_chroot "$M" "/usr/libexec/g4linux/g4-setup --image; id $WHO >/dev/null 2>&1 || useradd -m -u 1000 -c 'G4 Linux' -G wheel,audio,video,users -s /bin/bash $WHO; dbus-uuidgen --ensure; install -d -m 700 -o 1000 -g 1000 /run/user/1000" || true
  sudo touch "$M/etc/.preview-ready"
}

session() {
  # End the session that is running, if any.
  sudo pkill -u 1000 -f "$M|QEMU_CPU|qemu-binfmt" 2>/dev/null || true
  sleep 1
  sudo install -d -m 700 -o 1000 -g 1000 "$M/run/user/1000"
  local start=/usr/bin/g4-session
  [ -x "$M/usr/bin/g4-session" ] && start=/usr/bin/g4-session
  # (The VM has no battery, Wi-Fi or sound: the menu bar shows samples of them.)
  detach "$P/session.log" "$0" user "exec env G4_SHELL_TEST=1 ${G4_SESSION_ENV:-} $start"
}

cmd="${1:-help}"; shift || true
case "$cmd" in
  start)   mounts; screen; setup; session; echo "Live at http://localhost:$WEB/g4.html" ;;
  mounts)  mounts ;;
  session) session ;;
  run)     # With the session's message bus, as the Dock would start it.
           pid=$(pgrep -u 1000 -f "ppc-binfmt-P /usr/bin/g4-shell" | head -n 1)
           bus=$([ -n "$pid" ] && sudo cat "/proc/$pid/environ" | tr '\0' '\n' | grep '^DBUS_SESSION_BUS_ADDRESS=' || true)
           detach "$P/run.log" "$0" user "exec env $bus $*" ;;
  user)    as_user "$*" ;;
  root)    in_chroot "$M" "$*" ;;
  shot)    mkdir -p "$ROOT/out/screens/$(dirname "${1:?name}")"
           import -display ":$D" -window root "$ROOT/out/screens/$1.png" && echo "out/screens/$1.png" ;;
  stop)    sudo pkill -f "Xtigervnc :$D " || true; pkill -f "websockify.*$WEB" || true; sleep 1
           chroot_umount "$M"; mountpoint -q "$M" && sudo umount -l "$M" || true ;;
  *) sed -n '3,16p' "$0" | sed 's/^# \{0,1\}//' ;;
esac
