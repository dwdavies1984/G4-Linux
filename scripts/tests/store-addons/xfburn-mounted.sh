#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Xfburn and a disc that is open in Files, in the emulated G4 (forge/portage/patches/app-cdr/
# xfburn/0001): a second drive with a data disc in it, made to look like a CD-RW burner (udev)
# and mounted as Files mounts it (udisks, as the live account). Xfburn as Gentoo builds it
# unmounts it at its start; ours leaves it mounted, says "The disc is open in Files", and
# unmounts it only when a blank is asked for and confirmed.
#   bin/forge run scripts/tests/store-addons/xfburn-mounted.sh ISO
# Needs, in $WORK/store/payload: xdotool.tar, xfburn-orig.tar (Gentoo's) and xfburn.tar (ours).
set -u
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
S=$ROOT/scripts/tests/store-addons-g4.sh
WORK=${G4_WORK:-$HOME/work}
L=$ROOT/out/store/logs/xfburn-mounted; mkdir -p "$L"
CD=$WORK/store/testcd.iso
ok=0; bad=0
check() {   # check NAME COMMAND-OUTPUT PATTERN
	if printf '%s\n' "$2" | grep -q -- "$3"; then echo "ok   $1"; ok=$((ok + 1)); else echo "FAIL $1"; printf '%s\n' "$2" | tail -5; bad=$((bad + 1)); fi
}
mounted() { "$S" run "grep -c ' /run/media/live/TESTCD ' /proc/mounts" 60 | tail -1; }

rm -rf "$WORK/store/testcd"; mkdir -p "$WORK/store/testcd/docs"
echo "a disc that is open in Files" > "$WORK/store/testcd/readme.txt"
head -c 200000 /dev/urandom > "$WORK/store/testcd/docs/data.bin"
genisoimage -quiet -V TESTCD -R -J -o "$CD" "$WORK/store/testcd" || exit 1

G4_EXTRA_CD=$CD "$S" boot "$1" || exit 1
"$S" serve "$WORK/store/payload"
"$S" install xdotool > /dev/null
"$S" install xfburn-orig > /dev/null
# The second drive as a CD-RW burner with a CD-RW in it; the live account may mount and unmount
# through udisks from the test's shell (as from Files).
"$S" run "mkdir -p /etc/polkit-1/rules.d /etc/udev/rules.d
cat > /etc/polkit-1/rules.d/99-store-test.rules <<'EOF'
polkit.addRule(function(action, subject) {
	if (action.id.indexOf('org.freedesktop.udisks2.') == 0 && subject.user == 'live') return polkit.Result.YES;
});
EOF
echo 'KERNEL==\"sr1\", ENV{ID_CDROM_CD_R}=\"1\", ENV{ID_CDROM_CD_RW}=\"1\", ENV{ID_CDROM_MEDIA_CD_RW}=\"1\"' > /etc/udev/rules.d/99-store-test-burner.rules
udevadm control --reload; udevadm trigger --action=change --sysname-match=sr1; udevadm settle
udevadm info -q property -n /dev/sr1 | grep -E '^ID_CDROM_(CD_RW|MEDIA_CD_RW)='" 120 | tee "$L/setup.txt"
out=$("$S" user "udisksctl mount --no-user-interaction -b /dev/sr1" 120); echo "$out"
check "the disc is mounted, as Files mounts it" "$(mounted)" '^1$'

# Gentoo's Xfburn: started, left a minute.
"$S" user "setsid xfburn > /tmp/xfburn-orig.log 2>&1 < /dev/null & echo \$! > /tmp/xfburn.pid; sleep 90" 200 > /dev/null
"$S" shot "$L/1-gentoo.png" > /dev/null
check "Gentoo's Xfburn unmounts it at its start (the fault)" "$(mounted)" '^0$'
"$S" user "kill \$(cat /tmp/xfburn.pid); cat /tmp/xfburn-orig.log | grep -i -E 'unmount|burner'" 60 | tee "$L/gentoo.txt"

# Ours.
"$S" install xfburn > /dev/null
"$S" user "udisksctl mount --no-user-interaction -b /dev/sr1" 120 > /dev/null
check "mounted again" "$(mounted)" '^1$'
"$S" user "setsid xfburn > /tmp/xfburn.log 2>&1 < /dev/null & echo \$! > /tmp/xfburn.pid; sleep 90" 200 > /dev/null
"$S" shot "$L/2-ours.png" > /dev/null
check "ours leaves it mounted at its start" "$(mounted)" '^1$'
# Blank Disc on its own (xfburn -b): its dialog looks at the drive again.
"$S" user "kill \$(cat /tmp/xfburn.pid); setsid xfburn -b > /tmp/xfburn-b.log 2>&1 < /dev/null & echo \$! > /tmp/xfburn.pid; sleep 75; xdotool search --onlyvisible --name . getwindowname %@" 200 | tee "$L/windows-1.txt"
"$S" shot "$L/3-blank-dialog.png" > /dev/null
check "and when its Blank dialog looks at the drive" "$(mounted)" '^1$'
# Blank (the dialog's default button): the question; Cancel keeps the disc in Files.
"$S" user "W=\$(xdotool search --onlyvisible --name 'Blank Disc' | head -1); xdotool windowactivate --sync \$W key Return; sleep 25; xdotool search --onlyvisible --name . getwindowname %@" 120 | tee "$L/windows-2.txt"
"$S" shot "$L/4-question.png" > /dev/null
check "Blank asks first, and the disc is still mounted" "$(mounted)" '^1$'
"$S" user "xdotool key Escape; sleep 15" 60 > /dev/null
check "Cancel: still mounted" "$(mounted)" '^1$'
"$S" shot "$L/5-cancelled.png" > /dev/null
# Blank again, and Continue: only now is it taken from Files.
"$S" user "W=\$(xdotool search --onlyvisible --name 'Blank Disc' | head -1); xdotool windowactivate --sync \$W key Return; sleep 25; xdotool key Return; sleep 40" 200 > /dev/null
"$S" shot "$L/6-continued.png" > /dev/null
check "Continue: unmounted, then the blank begins" "$(mounted)" '^0$'
"$S" user "kill \$(cat /tmp/xfburn.pid) 2>/dev/null; grep -i -E 'unmount|grab|erasable' /tmp/xfburn-b.log" 60 | tee "$L/ours.txt"
echo "$ok ok, $bad failed"
