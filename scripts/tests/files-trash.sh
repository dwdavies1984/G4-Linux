#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Files' Trash: move to the Trash, Put Back, and the Trash again, over and over. Every
# time, the item is in the Trash (as gvfs lists trash:///, which is what the Trash
# window shows), Put Back finds it, and Empty Trash removes it from the disk. Also
# dragging out of the Trash, Keep Both on Put Back, names gvfs has to escape ("`", "\"),
# and a disk's own Trash (.Trash-UID, on an ext4 image mounted for the test).
#
# Nothing watches trash:/// here (no Files window), which is when gvfs 1.60.3 loses an
# item trashed again under a name it moved out of the Trash itself; Files now moves
# items out of the Trash on the disk (ops.c).
# Runs in the forge VM (needs Xvfb, dbus-run-session, gvfs's trash, and sudo for the
# mount; without sudo the disk's own Trash is skipped):
#
#   bin/forge run bash scripts/tests/files-trash.sh
#
# FILES_SRC: another copy of apps/files to test.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FILES_SRC="${FILES_SRC:-$ROOT/apps/files}"
T="${G4T:-$HOME/g4-files-trash}"        # not /tmp: GIO keeps no Trash there
[ -n "${INNER:-}" ] || {
	sudo -n umount "$T/vol" 2>/dev/null
	rm -rf "$T"
	# The Trash made first: gvfs started before it exists never notices it arrive.
	mkdir -p "$T/build" "$T/home/.local/share/Trash/files" "$T/home/.local/share/Trash/info" "$T/vol"
	cp -r "$FILES_SRC"/. "$T/build/files"
	make -s -B -C "$T/build/files" CFLAGS="-O2 -g -Wall -Wextra -Werror" >/dev/null || { echo "FAIL: Files doesn't build"; exit 1; }
	# Another disk, with a Trash of its own.
	VOL=0
	if truncate -s 16M "$T/vol.img" && mkfs.ext4 -q -F "$T/vol.img" 2>/dev/null &&
	   sudo -n mount -o loop "$T/vol.img" "$T/vol" 2>/dev/null; then
		sudo -n chown "$(id -u):$(id -g)" "$T/vol"
		VOL=1
	fi
	pkill -f "Xvfb :94" 2>/dev/null
	setsid Xvfb :94 -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 < /dev/null &
	sleep 1.5
	INNER=1 VOL=$VOL G4T="$T" HOME="$T/home" DISPLAY=:94 G4_FILES_NO_UNIQUE=1 NO_AT_BRIDGE=1 \
		dbus-run-session -- bash "$0" 2>&1 | grep -v -e dbus-daemon -e inotify -e portal -e pw.conf -e fuse -e "^$"
	r=${PIPESTATUS[0]}
	pkill -f "Xvfb :94"
	[ "$VOL" = 1 ] && sudo -n umount "$T/vol"
	exit $r
}

F="$T/build/files/g4-files"
pass=0
fail=0
ok() { echo "PASS $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }
op() { timeout 60 "$F" --op "$@" > "$T/op.log" 2>&1; }
# PATH is in the Trash as gvfs lists it (other than printable ASCII shown as \xNN).
trashed() {
	local want
	want=$(python3 -c 'import sys; print("".join(chr(b) if 32 <= b < 127 and b != 92 else "\\x%02x" % b for b in sys.argv[1].encode()))' "$1")
	gio list -h -a trash::orig-path trash:/// | grep -qF "orig-path=$want"
}
# The files in the Trash folders on the disk.
on_disk() { ls -A "$T/home/.local/share/Trash/files" "$T/vol/.Trash-$(id -u)/files" 2>/dev/null | grep -v -e '^/' -e '^$'; }

# Trash, Put Back, Trash again, three times over; then Empty Trash.
cycle() {
	local dir="$1" name="$2" what="$3" k
	mkdir -p "$dir"
	printf '%s' "$name" > "$dir/$name"
	for k in 1 2 3; do
		op trash "$dir/$name"
		[ ! -e "$dir/$name" ] && trashed "$dir/$name" || { bad "$what" "round $k: not in the Trash after Move to Trash [$(gio list -h trash:/// | tr '\n' ' ')] $(cat "$T/op.log")"; return; }
		op put-back "$dir/$name"
		# Checked on the disk: listing trash:/// now would make gvfs look again, and
		# put right what it got wrong.
		[ -f "$dir/$name" ] && [ -z "$(on_disk)" ] || { bad "$what" "round $k: not put back $(cat "$T/op.log")"; return; }
	done
	op trash "$dir/$name"
	trashed "$dir/$name" || { bad "$what" "not in the Trash the fourth time [$(gio list -h trash:/// | tr '\n' ' ')]"; return; }
	op empty-trash
	[ -z "$(on_disk)" ] && [ -z "$(gio list -h trash:///)" ] &&
		ok "$what: trashed and put back 3 times, trashed again: in the Trash, and Empty Trash removes it" ||
		bad "$what" "left after Empty Trash: [$(on_disk | tr '\n' ' ')]"
}

cycle "$T/d" "Plain" "home Trash"
cycle "$T/d" '`grave start' "home Trash, a name starting with \`"
cycle "$T/d" '\back\slash' "home Trash, a name with \\"

# Dragged out of the Trash (a move from trash:///) to somewhere else, then trashed again.
mkdir -p "$T/d" "$T/out"
printf 'x' > "$T/d/Dragged"
op trash "$T/d/Dragged"
TR=$(gio list -h -u -a trash::orig-path trash:/// | grep -F "orig-path=$T/d/Dragged" | cut -f1 | head -1)
op move "$T/out" "$TR"
mv "$T/out/Dragged" "$T/d/Dragged" 2>/dev/null
op trash "$T/d/Dragged"
[ -n "$TR" ] && trashed "$T/d/Dragged" && [ -z "$(ls -A "$T/out")" ] &&
	ok "dragged out of the Trash, then trashed again: in the Trash" || bad drag "$TR [$(gio list -h trash:/// | tr '\n' ' ')] $(cat "$T/op.log")"
op empty-trash

# Put Back where the name is taken again: Keep Both, and the Trash is left tidy.
printf 'old' > "$T/d/Taken"
op trash "$T/d/Taken"
printf 'new' > "$T/d/Taken"
G4_FILES_TEST_ANSWER=keep op put-back "$T/d/Taken"
[ "$(cat "$T/d/Taken 2" 2>/dev/null)" = old ] && [ "$(cat "$T/d/Taken")" = new ] && [ -z "$(on_disk)" ] &&
	[ -z "$(ls -A "$T/home/.local/share/Trash/info")" ] &&
	ok "Put Back, Keep Both: “Taken 2”, and no .trashinfo left behind" || bad keepboth "$(ls -A "$T/d") [$(on_disk | tr '\n' ' ')] $(cat "$T/op.log")"

if [ "$VOL" = 1 ]; then
	cycle "$T/vol/sub" "On the disk" "the disk's own Trash"
	cycle "$T/vol" 'odd \ and ` name' "the disk's own Trash, a name with \\ and \`"
else
	echo "SKIP the disk's own Trash (no sudo to mount one)"
fi

# The Trash window shows what trash:/// lists: one more round, seen there.
printf 'see me' > "$T/d/Seen"
op trash "$T/d/Seen"
op put-back "$T/d/Seen"
op trash "$T/d/Seen"
setsid "$F" --size 700x400 --view list trash:/// >/dev/null 2>&1 < /dev/null &
sleep 4
mkdir -p "$ROOT/out/tests"
import -window root "$ROOT/out/tests/files-trash-window.png" 2>/dev/null
pkill -f "$F --size"
trashed "$T/d/Seen" && ok "the Trash window lists it (out/tests/files-trash-window.png)" || bad window "[$(gio list -h trash:/// | tr '\n' ' ')]"
op empty-trash

echo "== $pass passed, $fail failed"
[ $fail = 0 ]
