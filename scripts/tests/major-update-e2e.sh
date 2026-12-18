#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Software Update across a year's release, end to end (docs/park/major-updates.md): a
# stand-in Tasman (27) updated in place to a fake "28" from a local mirror, signed with a
# throwaway test key, in a chroot of the forge VM (the G4's programs run under QEMU). The
# world it runs in comes from scripts/tests/major-update/make-world.sh (run that first).
# Restarts are played by running what the start-up service runs (g4-major boot).
#
#   bin/forge run scripts/tests/major-update-e2e.sh [SCENARIO...]
#
#   eligibility  2026.12.5's own Software Update isn't offered 27 or 28; today's shows a
#                2026.12.x Mac 28 as a new install; a 27 Mac is offered 28 in place, as a
#                major, and the daily automatic update doesn't take it by itself
#   happy        prepare (nothing changes), install at a "restart" with the network gone,
#                the new system checked and kept, a person's settings brought across at
#                login, then the previous system put back on request, file for file
#   power        the power cut part-way through the installation, the copy, and the restore
#   network      the network cut part-way through the download; then taken up again
#   diskfull     too little space: refused before anything changes; the disk filling up
#                during the installation: the previous system comes back by itself
#   ladder       the new system's first start-ups: GRUB's menu at each, the previous
#                kernel at the third, the previous system at the fourth
# With none: all of them. Log: out/logs/major-update-e2e.log
# G4_MAJOR_PORT=8098 (and so on) runs its own stand-in and mirror on that port, beside
# another run: the log is then out/logs/major-update-e2e-PORT.log.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
W="$WORK/major"
FX="$ROOT/scripts/tests/major-update"
PORT="${G4_MAJOR_PORT:-8097}"
if [ "$PORT" = 8097 ]; then T="$W/t27"; SRV="$W/srv"; LOG="$ROOT/out/logs/major-update-e2e.log"
else T="$W/t27-$PORT"; SRV="$W/srv-$PORT"; LOG="$ROOT/out/logs/major-update-e2e-$PORT.log"; fi
mkdir -p "$(dirname "$LOG")"; : > "$LOG"
pass=0; fail=0; server=""
ok()  { echo "PASS $*" | tee -a "$LOG"; pass=$((pass + 1)); }
bad() { echo "FAIL $*" | tee -a "$LOG"; fail=$((fail + 1)); }
check() { local what="$1"; shift; if "$@" >> "$LOG" 2>&1; then ok "$what"; else bad "$what"; fi; }
section() { printf '\n==== %s\n' "$*" | tee -a "$LOG"; }
# A command in the stand-in, as root, never really restarting it.
run() { echo "---- $*" >> "$LOG"; in_chroot "$T" "G4_MAJOR_NO_REBOOT=1 $*" >> "$LOG" 2>&1; }
out() { in_chroot "$T" "G4_MAJOR_NO_REBOOT=1 $*" 2>&1 | tee -a "$LOG"; }
stage() { sudo sed -n 's/^state=//p' "$T/var/lib/g4linux/major/state" 2>/dev/null || echo none; }
serve() {   # serve [BYTES_PER_SECOND]
  unserve
  python3 "$FX/serve.py" "$SRV" "$PORT" "${1:-0}" > "$W/server-$PORT.log" 2>&1 &
  server=$!
  for _ in $(seq 50); do curl -fs -o /dev/null "http://127.0.0.1:$PORT/releases/latest/download/update.json" && return 0; sleep 0.2; done
  echo "the mirror didn't start" >&2; return 1
}
unserve() { [ -n "$server" ] && kill "$server" 2>/dev/null; wait "$server" 2>/dev/null; server=""; }
fresh() {   # a new stand-in from the ready copy (DIR: elsewhere, as on a small disk)
  chroot_umount "$T" 2>/dev/null
  # (The forge VM is shared: never fill its disk. A stand-in takes about 4 GB.)
  local room; room=$(df -PB1G "$W" | awk 'NR == 2 { print $4 }')
  [ "$room" -ge 12 ] || { echo "only $room GB free on the forge VM: not making another stand-in" | tee -a "$LOG"; exit 3; }
  sudo rsync -aHAX --delete "$W/t27-ready/" "$T/"
  # This tree's Software Update, as it is now.
  sudo install -m 755 "$ROOT/installer/g4-update" "$T/usr/bin/g4-update"
  sudo install -m 755 "$ROOT/installer/g4-update-pick" "$ROOT/installer/g4-major" "$ROOT/installer/g4-migrate" "$T/usr/libexec/g4linux/"
  sudo install -m 644 "$ROOT/installer/migrate-lib.sh" "$T/usr/libexec/g4linux/"
  sudo install -m 755 "$ROOT/installer/g4-update-boot.initd" "$T/etc/init.d/g4-update-boot"
  sudo install -m 755 "$ROOT/installer/45_g4linux_update" "$T/etc/grub.d/45_g4linux_update"
  chroot_mount "$T"
  # A second person, who chose a bigger magnification (the new default mustn't override it).
  in_chroot "$T" "id tui >/dev/null 2>&1 || useradd -m -u 1001 -s /bin/bash tui" >> "$LOG" 2>&1
  sudo mkdir -p "$T/home/tui/.config/g4linux" "$T/home/tui/Documents"
  printf '[Dock]\nSize=64\nMagnify=100\n' | sudo tee "$T/home/tui/.config/g4linux/dock-size" >/dev/null
  echo "Tui's notes." | sudo tee "$T/home/tui/Documents/notes.txt" >/dev/null
  in_chroot "$T" "chown -R tui:tui /home/tui"
  # (The start-up check's waits, shortened for the tests.)
  printf 'WATCH_SECONDS=60\nSTEADY_SECONDS=5\n' | sudo tee -a "$T/etc/g4linux/update.conf" >/dev/null
  # Its own mirror, on another port.
  if [ "$PORT" != 8097 ]; then
    sudo sed -i "s|127.0.0.1:8097|127.0.0.1:$PORT|" "$T/etc/g4linux/update.conf" "$T/etc/portage/binrepos.conf/g4linux.conf"
  fi
}
# Stop processes running in the stand-in only (never the forge's own: other work shares
# this VM), by their root directory; NAME: only those whose command line has it.
kill_in() {   # kill_in [NAME]
  local p pid
  for p in /proc/[0-9]*; do
    pid=${p#/proc/}
    [ "$(sudo readlink "$p/root" 2>/dev/null)" = "$T" ] || continue
    [ -z "${1:-}" ] || sudo cat "$p/cmdline" 2>/dev/null | tr '\0' ' ' | grep -q -- "$1" || continue
    sudo kill -9 "$pid" 2>/dev/null
  done
}
is_stage() { [ "$(stage)" = "$1" ]; }
cleanup() { unserve; kill_in; chroot_umount "$T" 2>/dev/null; }
trap cleanup EXIT

# What "nothing changed" means: the package database (names, builds), the wanted list,
# /etc (names, sizes, times) and which release it says it is.
fingerprint() {
  sudo sh -c "cd '$T' && { ls -d var/db/pkg/*/*; cat var/db/pkg/*/*/BUILD_TIME; cat var/lib/portage/world;
    find etc -xdev \( -type f -o -type l \) ! -name resolv.conf -printf '%p %s %T@\n' | sort; cat etc/os-release; } | md5sum" | cut -d' ' -f1
}
# The person's files (Documents, Pictures): their contents, names and times.
files_sum() {
  sudo sh -c "cd '$T/home' && find */Documents */Pictures -type f -printf '%p %s %T@\n' | sort; find */Documents */Pictures -type f -exec md5sum {} + | sort" | md5sum | cut -d' ' -f1
}
# Every file of every installed package against the checksum its package recorded: the
# list of those that differ (configuration files a person or G4 Linux changed, mostly).
differing() {
  sudo python3 - "$T" <<'PY'
import glob, hashlib, os, sys
root = sys.argv[1]
bad = []
for c in sorted(glob.glob(os.path.join(root, "var/db/pkg/*/*/CONTENTS"))):
    for line in open(c, errors="replace"):
        if not line.startswith("obj "):
            continue
        rest = line[4:].rstrip("\n").rsplit(" ", 2)
        if len(rest) != 3:
            continue
        path, md5 = rest[0], rest[1]
        p = os.path.join(root, path.lstrip("/"))
        try:
            h = hashlib.md5(open(p, "rb").read()).hexdigest()
        except OSError:
            h = "missing"
        if h != md5:
            bad.append(path)
print("\n".join(bad))
PY
}
installed() { compgen -G "$T/var/db/pkg/$1-[0-9]*" >/dev/null; }
osver() { sudo sh -c ". '$T/etc/os-release'; echo \$VERSION_ID"; }
wait_for() {   # wait_for SECONDS CONDITION...
  local n="$1"; shift
  for _ in $(seq "$n"); do "$@" && return 0; sleep 1; done
  return 1
}

# ---- eligibility ----
eligibility() {
  section "Which Macs are offered what"
  fresh; serve
  # A 2026.12.5 Mac: as it is today, and with today's Software Update.
  for f in "$T/etc/os-release"; do sudo sed -i 's/^VERSION_ID=.*/VERSION_ID="2026.12.5"/; s/^VERSION=.*/VERSION="2026.12.5"/' "$f"; done
  o=$(out "g4-update-2026.12.5 --check"); rc=$?
  [ "$rc" = 1 ] && grep -q "up to date" <<<"$o" && ok "2026.12.5's own Software Update is not offered 27 or 28 (it reads only the top: 2026.12.5)" ||
    bad "2026.12.5's own Software Update: exit $rc: $o"
  o=$(out "g4-update --check"); rc=$?
  [ "$rc" = 1 ] && grep -q "G4 Linux 28 Central is available as a new install: https://g4linux.com/#download" <<<"$o" &&
    ok "a 2026.12.5 Mac with today's Software Update: 28 as a new install, with the download page" || bad "new-install notice: exit $rc: $o"
  o=$(out "g4-update --status")
  grep -q '^state=new-install' <<<"$o" && grep -q '^install_url=https://g4linux.com/#download' <<<"$o" &&
    ok "...and System Settings is told so (--status: state=new-install)" || bad "--status on 2026.12.5: $o"
  sudo rsync -a "$W/t27-ready/etc/os-release" "$T/etc/os-release"
  # A Tasman Mac.
  o=$(out "g4-update --check"); rc=$?
  [ "$rc" = 0 ] && grep -q "^G4 Linux 28 Central is available. (This is 27.)" <<<"$o" && grep -q "installs at a restart" <<<"$o" &&
    ok "a 27 Mac is offered 28 Central in place, to install at a restart" || bad "27's offer: exit $rc: $o"
  o=$(out "g4-update --status")
  grep -q '^kind=major' <<<"$o" && grep -q '^restart=1' <<<"$o" && grep -q '^name=G4 Linux 28 Central' <<<"$o" &&
    ok "--status: kind=major, restart=1" || bad "--status on 27: $o"
  out "g4-update --yes --auto" >/dev/null
  [ "$(stage)" = none ] && ! sudo test -d "$T/var/cache/g4linux/major" &&
    ok "the daily automatic update leaves a year's release for the person to choose" || bad "--auto prepared it (stage $(stage))"
  unserve
}

# ---- happy: prepare, install, check, keep; a person's settings; put back ----
happy() {
  section "Prepare, install at a restart, check, keep; then put back"
  fresh; serve
  local f0 h0 d0
  f0=$(fingerprint); h0=$(files_sum); d0=$(differing | md5sum)
  local t=$SECONDS
  o=$(out "g4-update --yes"); rc=$?
  echo "   (prepare: $((SECONDS - t)) s)" | tee -a "$LOG"
  [ "$rc" = 0 ] && grep -q "^Restart to finish: G4 Linux 28 Central" <<<"$o" && [ "$(stage)" = ready ] &&
    ok "prepare: downloaded, checked, ready to install at a restart" || bad "prepare: exit $rc, stage $(stage)"
  [ "$(fingerprint)" = "$f0" ] && ok "prepare changed nothing of the system (packages, /etc, release)" || bad "prepare changed the system"
  grep -q "Checking the packages' signatures" <<<"$o" && grep -q "Checking the space on the disk" <<<"$o" &&
    ok "prepare checked every signature and the space" || bad "prepare skipped a check"
  # The restart: no network from here on.
  unserve
  t=$SECONDS
  run /usr/libexec/g4linux/g4-major boot
  echo "   (installation: $((SECONDS - t)) s, emulated)" | tee -a "$LOG"
  [ "$(stage)" = trial ] && ok "installed at the restart, without the network; the new system on trial" || bad "install: stage $(stage)"
  [ "$(osver)" = 2028 ] && ok "this is now G4 Linux 28 (VERSION_ID 2028)" || bad "VERSION_ID is $(osver)"
  installed g4linux/minerale && ! installed g4linux/desktop && ok "the renamed set: g4linux/desktop is g4linux/minerale" ||
    bad "set rename (minerale: $(installed g4linux/minerale && echo yes), desktop: $(installed g4linux/desktop && echo yes))"
  grep -qx g4linux/minerale "$T/var/lib/portage/world" && ! grep -qx g4linux/desktop "$T/var/lib/portage/world" &&
    ok "...and so in the list of what the Mac wants" || bad "world: $(tr '\n' ' ' < "$T/var/lib/portage/world")"
  ! installed app-arch/xarchiver && ! grep -qx app-arch/xarchiver "$T/var/lib/portage/world" &&
    ok "the replaced program (blocked by the new set, retired from the list) is gone" || bad "xarchiver still there"
  ! installed x11-misc/picom && ok "the dropped program is gone (depclean)" || bad "picom still there"
  local want got
  want=$(python3 -c 'import sys
for b in open(sys.argv[1]).read().split("\n\n"):
    f = dict(l.split(": ", 1) for l in b.splitlines() if ": " in l)
    if f.get("CPV", "").startswith("app-shells/bash-"): print(f["BUILD_TIME"])' "$W/fake28/Packages")
  got=$(cat "$T"/var/db/pkg/app-shells/bash-[0-9]*/BUILD_TIME 2>/dev/null)
  [ -n "$want" ] && [ "$want" = "$got" ] && ok "rebuilt binaries came in (bash is 28's build)" || bad "bash's build is $got, not $want"
  sudo grep -q '^Automatic=yes' "$T/etc/g4linux/software-update.conf" 2>/dev/null &&
    sudo grep -q '^AUTO_UPDATE=yes' "$T/etc/g4linux/update.conf" &&
    ok "the system migration moved a setting (and kept the old one for 27)" || bad "system migration"
  sudo test -f "$T/var/lib/g4linux/migrated/2028-10-software-update-conf" && ok "...and recorded it" || bad "migration not recorded"
  [ "$(files_sum)" = "$h0" ] && ok "the person's files are untouched" || bad "the person's files changed"
  sudo test -f "$T/.g4linux-previous/info" && ok "the previous system is kept aside" || bad "no previous system kept"
  grep -q packages-2028 "$T/etc/portage/binrepos.conf/g4linux.conf" && ok "Software Update now fetches 28's packages" || bad "binrepos.conf"
  ! compgen -G "$T/var/db/pkg/*/-MERGING-*" >/dev/null && ok "no half-installed package" || bad "-MERGING- left"
  # The new system's first start: the check passes once the login window has stayed up.
  run "cp /usr/bin/sleep /tmp/g4-login; (/tmp/g4-login 120 &)"
  run /usr/libexec/g4linux/g4-major boot
  wait_for 300 is_stage confirmed && ok "the start-up check kept the new system once its login window stayed up" ||
    bad "not confirmed (stage $(stage))"
  kill_in g4-login
  # The people's own settings, at their logins.
  # (As each person, keeping QEMU_CPU: su - would drop it, and the G4's programs then die
  # of an illegal instruction under QEMU's default G3.)
  as_person() { run "su $1 -s /bin/bash -c '/usr/libexec/g4linux/g4-migrate --user'"; }
  as_person kiwi
  as_person tui
  local kd="$T/home/kiwi/.config/g4linux/dock" td="$T/home/tui/.config/g4linux/dock"
  sudo grep -qx 'IconSize=48' "$kd" && sudo grep -qx 'Magnify=80' "$kd" &&
    ok "kiwi's Dock size came across, and the old default magnification became the new one" || bad "kiwi's dock: $(sudo cat "$kd" 2>&1 | tr '\n' ' ')"
  sudo grep -qx 'IconSize=64' "$td" && sudo grep -qx 'Magnify=100' "$td" &&
    ok "tui's chosen magnification stayed (a choice, not the old default)" || bad "tui's dock: $(sudo cat "$td" 2>&1 | tr '\n' ' ')"
  sudo grep -qx 'Size=48' "$T/home/kiwi/.config/g4linux/dock-size" && ok "the old setting stays where 27 reads it" || bad "dock-size changed"
  ! sudo test -f "$T/home/kiwi/.cache/g4linux/software-update" && ok "Software Update's stale finding (a cache) was cleared" || bad "stale cache kept"
  o=$(out "su kiwi -s /bin/bash -c '/usr/libexec/g4linux/g4-migrate --user'")
  grep -q "nothing to migrate" <<<"$o" && ok "each migration runs once" || bad "migration ran again: $o"
  # Put back, on request.
  o=$(out "g4-update --restore-previous"); rc=$?
  [ "$rc" = 0 ] && [ "$(stage)" = restore ] && ok "the previous system is asked for back" || bad "restore request: exit $rc: $o"
  run /usr/libexec/g4linux/g4-major boot
  [ "$(stage)" = restored ] && [ "$(osver)" = 2027 ] && ok "at the restart, 27 is back" || bad "restore: stage $(stage), $(osver)"
  installed g4linux/desktop && ! installed g4linux/minerale && installed app-arch/xarchiver && installed x11-misc/picom &&
    ok "27's sets and programs are back" || bad "27's packages aren't all back"
  [ "$(fingerprint)" = "$f0" ] && ok "the package database, the wanted list and /etc are exactly as before" || bad "not as before"
  [ "$(differing | md5sum)" = "$d0" ] && ok "every file of every package is as it was before the update" || bad "files differ from before"
  [ "$(files_sum)" = "$h0" ] && ok "the person's files are untouched" || bad "the person's files changed"
  run /usr/libexec/g4linux/g4-major boot
  wait_for 120 sudo test ! -e "$T/.g4linux-replaced" && [ "$(stage)" = rolled-back ] &&
    ok "the next start: the replaced system is deleted, and Software Update says what happened" || bad "after restore: stage $(stage)"
  o=$(out "g4-update --status --local")
  grep -q '^major_stage=rolled-back' <<<"$o" && ok "--status --local reports it (major_stage=rolled-back)" || bad "status: $o"
}

# ---- power: cut part-way through each step ----
power() {
  section "The power cut part-way"
  fresh; serve
  local f0 d0
  f0=$(fingerprint); d0=$(differing | md5sum)
  run g4-update --yes; [ "$(stage)" = ready ] || { bad "prepare failed (stage $(stage))"; return; }
  unserve
  # 1. During the copy of the previous system: a half-made copy, the stage at "snapshot".
  sudo mkdir -p "$T/.g4linux-previous.partial" && sudo cp -al "$T/usr/share" "$T/.g4linux-previous.partial/" 2>/dev/null
  sudo sed -i 's/^state=.*/state=snapshot/' "$T/var/lib/g4linux/major/state"
  # 2. During the installation: everything stopped dead after a few packages.
  ( in_chroot "$T" "G4_MAJOR_NO_REBOOT=1 /usr/libexec/g4linux/g4-major boot" >> "$LOG" 2>&1 ) &
  local bootpid=$!
  wait_for 3600 sudo grep -q '>>> Completed (3 of' "$T/var/log/g4-update.log" || bad "the installation never got going"
  kill_in; wait "$bootpid" 2>/dev/null
  sleep 2
  echo "   (cut after $(sudo grep -c '>>> Completed' "$T/var/log/g4-update.log") packages)" | tee -a "$LOG"
  [ "$(stage)" = applying ] && ok "cut part-way through the installation (stage applying)" || bad "stage after the cut: $(stage)"
  sudo test -f "$T/.g4linux-previous/info" && ! sudo test -e "$T/.g4linux-previous.partial" &&
    ok "the interrupted copy was made again, whole" || bad "the copy of the previous system"
  run /usr/libexec/g4linux/g4-major boot
  [ "$(stage)" = trial ] && [ "$(osver)" = 2028 ] && installed g4linux/minerale &&
    ok "the next start took the installation up where it stopped, and finished" || bad "resume: stage $(stage), $(osver)"
  ! compgen -G "$T/var/db/pkg/*/-MERGING-*" >/dev/null && ok "no half-installed package after the cut" || bad "-MERGING- left"
  # 3. During the restore: the first tree swapped back, then the power gone.
  run "g4-major restore || /usr/libexec/g4linux/g4-major restore"
  sudo sed -i 's/^state=.*/state=restoring/' "$T/var/lib/g4linux/major/state"
  sudo python3 - "$T" <<'PY'
import ctypes, os, sys
t = sys.argv[1]
libc = ctypes.CDLL(None, use_errno=True)
r = libc.renameat2(-100, f"{t}/usr".encode(), -100, f"{t}/.g4linux-previous/usr".encode(), 2)
assert r == 0, os.strerror(ctypes.get_errno())
os.sync()
PY
  [ "$(osver)" = 2028 ] && sudo test -f "$T/usr/.g4linux-previous" && ok "cut after the first tree was swapped back (/usr is 27's, /etc 28's)" ||
    bad "the half-restore setup"
  run /usr/libexec/g4linux/g4-major boot
  [ "$(stage)" = restored ] && [ "$(osver)" = 2027 ] && ok "the next start finished putting 27 back" || bad "restore resume: stage $(stage), $(osver)"
  [ "$(fingerprint)" = "$f0" ] && [ "$(differing | md5sum)" = "$d0" ] &&
    ok "...exactly as before: every package's files, the database, /etc" || bad "not as before after the cut restore"
}

# ---- network: cut part-way through the download ----
network() {
  section "The network cut part-way through the download"
  fresh
  local f0; f0=$(fingerprint)
  serve 50000          # 50 KB/s: the largest package takes minutes, and is cut part-way
  ( in_chroot "$T" "g4-update --yes" >> "$LOG" 2>&1; echo "prepare exit $?" >> "$LOG" ) &
  local p=$!
  # Until a package is part-downloaded (the first, the release's branding, is the largest).
  wait_for 5400 sh -c "sudo find '$T/var/cache/binpkgs' -name '*.partial' -size +500k 2>/dev/null | grep -q ." ||
    bad "the download never started"
  unserve
  wait "$p"
  grep -q 'prepare exit 0' "$LOG" && bad "prepare succeeded without the network" || ok "prepare stopped when the network went"
  [ "$(stage)" != ready ] && [ "$(fingerprint)" = "$f0" ] && ok "...and nothing of the system had changed" || bad "the system changed (stage $(stage))"
  local part; part=$(sudo find "$T/var/cache/binpkgs" -name '*.partial' -printf '%f %s\n' | head -n 1)
  echo "   (cut with $part bytes of it here)" | tee -a "$LOG"
  cp "$W/server-$PORT.log" "$W/server-$PORT-1.log"
  serve
  run g4-update --yes
  [ "$(stage)" = ready ] && ok "once online again, it carried on and got ready" || bad "second prepare: stage $(stage)"
  # The cut one was taken up where it stopped (a range from past 0); none fetched twice whole.
  local resumed whole
  resumed=$(grep -c '^SENT .*gpkg.tar [0-9]* from [1-9]' "$W/server-$PORT.log")
  whole=$(grep '^SENT .*gpkg.tar [0-9]* from 0' "$W/server-$PORT-1.log" | awk '{ print $2 }' | sort -u |
    while read -r f; do grep -c "^SENT $f [0-9]* from 0" "$W/server-$PORT.log"; done | grep -vc '^0$')
  [ "$resumed" -ge 1 ] && ok "the download cut short was taken up where it stopped ($(grep -m1 '^SENT .*gpkg.tar [0-9]* from [1-9]' "$W/server-$PORT.log" | awk '{ print $5 " bytes in, " $3 " more" }'))" ||
    bad "nothing was taken up where it stopped"
  [ "$whole" = 0 ] && ok "no package already downloaded was fetched again" || bad "$whole packages were downloaded twice"
  unserve
}

# ---- diskfull ----
# A stand-in on a disk of its own, SIZE megabytes more than the system: disk_up NAME SIZE.
disk_up() {   # (no blocks kept for root: full means full, for Portage too)
  disk_down "$1"
  local img="$W/$1-$PORT.img" mnt="$W/$1-$PORT" used
  used=$(sudo du -sB1M "$W/t27-ready" | cut -f1)
  truncate -s "$((used + $2))M" "$img" && mkfs.ext4 -q -F -m 0 "$img" || return 1
  mkdir -p "$mnt" && sudo mount -o loop "$img" "$mnt" || return 1
  T="$mnt"
}
disk_down() {   # (never formats a disk still mounted: everything under it goes first)
  local mnt="$W/$1-$PORT" i
  for i in 1 2 3; do
    T="$mnt" kill_in
    chroot_umount "$mnt" 2>/dev/null
    mountpoint -q "$mnt" 2>/dev/null || break
    sudo umount "$mnt" 2>/dev/null || sudo umount -l "$mnt"
  done
  rm -f "$W/$1-$PORT.img"
}

diskfull() {
  section "Too little room, and the disk filling up"
  local keepT="$T"
  # Room for the system and a little more.
  disk_up small 1200 || { bad "could not make the small disk"; T="$keepT"; return; }
  fresh; serve
  local f0; f0=$(fingerprint)
  o=$(out "g4-update --yes"); rc=$?
  [ "$rc" != 0 ] && grep -q "free on the disk" <<<"$o" && ok "refused before anything changed: $(grep -o 'needs about [0-9.]* GB free on the disk, and there is [0-9.]* GB' <<<"$o" | head -n 1)" ||
    bad "too little room: exit $rc: $o"
  [ "$(stage)" != ready ] && [ "$(fingerprint)" = "$f0" ] && ok "...and nothing of the system changed" || bad "the system changed"
  unserve; disk_down small
  # Room enough to prepare; then the disk fills up during the installation.
  disk_up large 5200 || { bad "could not make the large disk"; T="$keepT"; return; }
  local mnt="$T"
  fresh; serve
  local d0; f0=$(fingerprint); d0=$(differing | md5sum)
  run g4-update --yes
  if [ "$(stage)" != ready ]; then bad "prepare on the larger disk (stage $(stage))"; unserve; disk_down large; T="$keepT"; return; fi
  unserve
  ( in_chroot "$T" "G4_MAJOR_NO_REBOOT=1 /usr/libexec/g4linux/g4-major boot" >> "$LOG" 2>&1 ) &
  local bootpid=$!
  wait_for 5400 sudo grep -q '>>> Emerging binary (1 of' "$T/var/log/g4-update.log" || bad "the installation never got going"
  sudo fallocate -l "$(( $(df -PB1 "$mnt" | awk 'NR == 2 { print $4 }') - 4096 ))" "$mnt/balloon" 2>/dev/null ||
    sudo dd if=/dev/zero of="$mnt/balloon" bs=1M status=none 2>/dev/null
  echo "   (disk filled: $(df -h "$mnt" | awk 'NR == 2 { print $4 }') left)" | tee -a "$LOG"
  wait "$bootpid"
  [ "$(stage)" = restored ] && [ "$(osver)" = 2027 ] && ok "the installation failed on the full disk, and 27 came back by itself" ||
    bad "full disk: stage $(stage), $(osver)"
  sudo rm -f "$mnt/balloon"
  [ "$(fingerprint)" = "$f0" ] && [ "$(differing | md5sum)" = "$d0" ] && ok "...exactly as before" || bad "not as before after the full disk"
  sudo grep -q "putting the previous system back" "$T/var/log/g4-update.log" && ok "the log says why: $(sudo grep -o 'putting the previous system back.*' "$T/var/log/g4-update.log" | tail -n 1)" ||
    bad "nothing in the log"
  disk_down large
  T="$keepT"
}

# ---- ladder: the new system's first start-ups ----
ladder() {
  section "The new system's first start-ups, and GRUB's menu"
  local st b
  st=$(mktemp -d); b="$st/boot"; mkdir -p "$b"
  touch "$b/vmlinux-7.3.9-g4linux" "$b/vmlinux-7.4.1-g4linux"
  menu() {   # the 45_g4linux_update part of GRUB's menu for this state
    printf '%s\n' "$@" > "$st/state"
    sudo cp -a "$st" "$T/tmp/ladder"
    in_chroot "$T" "G4_MAJOR_STATE=/tmp/ladder/state G4_BOOT=/tmp/ladder/boot GRUB_DEVICE=/dev/sda3 GRUB_DEVICE_BOOT=/dev/sda3 \
      GRUB_CMDLINE_LINUX_DEFAULT='quiet splash' sh /etc/grub.d/45_g4linux_update" 2>>"$LOG"
    sudo rm -rf "$T/tmp/ladder"
  }
  fresh
  local m
  m=$(menu state=trial trial=1 from=2027 from_kernel=7.3.9-g4linux new_kernel=7.4.1-g4linux "name=G4 Linux 28 Central")
  echo "$m" >> "$LOG"
  grep -q "menuentry 'G4 Linux 27, as before the update'" <<<"$m" && grep -q "g4linux.restore=1" <<<"$m" &&
    grep -q "with the previous kernel (7.3.9-g4linux)" <<<"$m" && grep -q "set timeout=10" <<<"$m" && ! grep -q "set default" <<<"$m" &&
    ok "first start: the new kernel by default; 'as before the update' and the previous kernel in the menu" || bad "trial 1 menu"
  m=$(menu state=trial trial=2 from=2027 from_kernel=7.3.9-g4linux new_kernel=7.4.1-g4linux "name=G4 Linux 28 Central")
  grep -q "set default='g4linux-previous-kernel'" <<<"$m" && ok "after the second start without success: the previous kernel next" || bad "trial 2 menu"
  m=$(menu state=confirmed kernel_fallback=7.3.9-g4linux from_kernel=7.3.9-g4linux new_kernel=7.4.1-g4linux "name=G4 Linux 28 Central")
  grep -q "set default='g4linux-previous-kernel'" <<<"$m" && ! grep -q "as before the update" <<<"$m" &&
    ok "kept on the previous kernel: GRUB goes on starting it" || bad "fallback menu"
  m=$(menu state=confirmed from_kernel=7.3.9-g4linux new_kernel=7.4.1-g4linux)
  [ -z "$m" ] && ok "kept on its own kernel: GRUB's menu as usual" || bad "confirmed menu: $m"
  rm -rf "$st"
  # The start-up ladder itself: starts 1-3 on trial, the 4th puts the previous system back.
  serve; run g4-update --yes; unserve
  run /usr/libexec/g4linux/g4-major boot
  [ "$(stage)" = trial ] || { bad "install for the ladder (stage $(stage))"; return; }
  for n in 1 2 3; do
    run /usr/libexec/g4linux/g4-major boot
    kill_in "g4-major watch"
  done
  [ "$(stage)" = trial ] && sudo grep -qx 'trial=3' "$T/var/lib/g4linux/major/state" &&
    ok "three starts without a working login window: still on trial, counted" || bad "ladder count: $(sudo grep trial= "$T/var/lib/g4linux/major/state")"
  run /usr/libexec/g4linux/g4-major boot
  [ "$(stage)" = restored ] && [ "$(osver)" = 2027 ] && ok "the fourth start put the previous system back by itself" || bad "ladder end: stage $(stage)"
}

[ -d "$W/t27-ready/usr" ] && [ -f "$W/srv/releases/latest/download/update.json.sig" ] ||
  { echo "no test world: bin/forge run scripts/tests/major-update/make-world.sh" >&2; exit 2; }
if [ "$PORT" != 8097 ]; then
  # The mirror again, its addresses on this port, signed again with the test key.
  rm -rf "$SRV"; cp -as "$W/srv" "$SRV"
  for f in releases/latest/download/update.json releases/download/packages-2026.12.5/Packages \
           releases/download/packages-2027/Packages releases/download/packages-2028/Packages; do
    rm -f "$SRV/$f"; sed "s|127.0.0.1:8097|127.0.0.1:$PORT|g" "$W/srv/$f" > "$SRV/$f"
  done
  rm -f "$SRV/releases/latest/download/update.json.sig"
  fpr=$(GNUPGHOME="$W/keys/gnupg" gpg --batch --with-colons --list-secret-keys | awk -F: '/^fpr/ { print $10; exit }')
  GNUPGHOME="$W/keys/gnupg" gpg --batch --yes --local-user "$fpr" --detach-sign \
    --output "$SRV/releases/latest/download/update.json.sig" "$SRV/releases/latest/download/update.json"
fi
scenarios=("$@"); [ ${#scenarios[@]} -gt 0 ] || scenarios=(eligibility happy ladder power network diskfull)
for s in "${scenarios[@]}"; do "$s"; done
log "Software Update across a year's release: $pass passed, $fail failed (log: ${LOG#$ROOT/})"
[ "$fail" = 0 ]
