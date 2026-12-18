#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Files carries each file's AppleDouble companion ("._NAME": its classic Mac resource
# fork, type and creator) wherever the file goes, as the Finder does: copy, Keep Both,
# duplicate, rename, move, Replace, a move to another disk, the Trash, Put Back and
# dragging out of the Trash, and folders with theirs inside; a stray one where a file
# arrives goes to the Trash. The companions are real ones, written by Archive Utility's
# macarc from archives made by scripts/tests/archive-mac/macfiles.py. Each operation
# runs through `g4-files --op`, as a window would run it, with no dialogs.
# Runs in the forge VM (needs Xvfb, dbus-run-session and gvfs's trash):
#
#   bin/forge run bash scripts/tests/files-appledouble.sh
#
# FILES_SRC / MACARC_SRC: other copies of apps/files and apps/archive to test.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FILES_SRC="${FILES_SRC:-$ROOT/apps/files}"
MACARC_SRC="${MACARC_SRC:-$ROOT/apps/archive}"
T="${G4T:-$HOME/g4-files-appledouble}"  # not /tmp: GIO keeps no Trash there
[ -n "${INNER:-}" ] || {
	rm -rf "$T"
	# The Trash made first: gvfs started before it exists never notices it arrive.
	mkdir -p "$T/build" "$T/gen" "$T/home/.local/share/Trash/files" "$T/home/.local/share/Trash/info"
	cp -r "$FILES_SRC"/. "$T/build/files"
	make -s -B -C "$T/build/files" CFLAGS="-O2 -g -Wall -Wextra -Werror" >/dev/null || { echo "FAIL: Files doesn't build"; exit 1; }
	gcc -std=gnu11 -O2 -o "$T/build/macarc-cli" "$ROOT/scripts/tests/archive-mac/macarc-cli.c" \
	    "$MACARC_SRC/macarc.c" "$MACARC_SRC/macdecomp.c" -I"$MACARC_SRC" $(pkg-config --cflags --libs glib-2.0) || exit 1
	MACDECOMP_C="$MACARC_SRC/macdecomp.c" python3 "$ROOT/scripts/tests/archive-mac/macfiles.py" make "$T/gen" >/dev/null || exit 1
	# gvfs's Trash sees what arrives through inotify; with none to be had it never does.
	n=$(find /proc/[0-9]*/fd -user "$(id -u)" -lname 'anon_inode:inotify' 2>/dev/null | wc -l)
	[ "$n" -lt "$(cat /proc/sys/fs/inotify/max_user_instances)" ] ||
		echo "note: all inotify instances are in use (old session buses?), so the Trash checks will fail;" \
		     "raise fs.inotify.max_user_instances"
	pkill -f "Xvfb :95" 2>/dev/null
	setsid Xvfb :95 -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 < /dev/null &
	sleep 1.5
	INNER=1 G4T="$T" HOME="$T/home" DISPLAY=:95 G4_FILES_NO_UNIQUE=1 NO_AT_BRIDGE=1 \
		dbus-run-session -- bash "$0" 2>&1 | grep -v -e dbus-daemon -e inotify
	r=${PIPESTATUS[0]}
	pkill -f "Xvfb :95"
	exit $r
}

F="$T/build/files/g4-files"
pass=0
fail=0
ok() { echo "PASS $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }
op() { timeout 60 "$F" --op "$@" > "$T/op.log" 2>&1; }
# FILE: the file and its companion are there, and the companion is REF's companion.
has() { [ -f "$1" ] && [ -f "$(dirname "$1")/._$(basename "$1")" ] && cmp -s "$(dirname "$1")/._$(basename "$1")" "$2"; }
gone() { [ ! -e "$1" ] && [ ! -e "$(dirname "$1")/._$(basename "$1")" ]; }
# PATH is in the Trash (gio shows other than printable ASCII in it as \xNN).
trashed() {
	local want
	want=$(python3 -c 'import sys; print("".join(chr(b) if 32 <= b < 127 else "\\x%02x" % b for b in sys.argv[1].encode()))' "$1")
	gio list -h -a trash::orig-path trash:/// | grep -qF "orig-path=$want"
}

S="$T/src"
mkdir -p "$S" "$T/dst" "$T/moved"
"$T/build/macarc-cli" "$T/gen/cafe.hqx" "$S" >/dev/null
"$T/build/macarc-cli" "$T/gen/classic-lzhuff.sit" "$T/sit" >/dev/null
CAFE="$S/Café Menu"
AD="$T/ref._cafe"
cp "$S/._Café Menu" "$AD"
[ -f "$CAFE" ] && [ -s "$AD" ] && ok "macarc made a file with its companion" || { bad setup "$(ls -A "$S")"; exit 1; }

op copy "$T/dst" "$CAFE"
has "$T/dst/Café Menu" "$AD" && has "$CAFE" "$AD" && ok "copy: the companion is copied too" || bad copy "$(ls -A "$T/dst") $(cat "$T/op.log")"

G4_FILES_TEST_ANSWER=keep op copy "$T/dst" "$CAFE"
has "$T/dst/Café Menu 2" "$AD" && ok "copy, Keep Both: “Café Menu 2” with “._Café Menu 2”" || bad keep "$(ls -A "$T/dst")"

op duplicate "$CAFE"
has "$S/Café Menu copy" "$AD" && ok "duplicate: “Café Menu copy” with its companion" || bad duplicate "$(ls -A "$S")"

op rename "$S/Café Menu copy" "Renamed Menu"
has "$S/Renamed Menu" "$AD" && gone "$S/Café Menu copy" && ok "rename: the companion is renamed too" || bad rename "$(ls -A "$S") $(cat "$T/op.log")"

op move "$T/moved" "$S/Renamed Menu"
has "$T/moved/Renamed Menu" "$AD" && gone "$S/Renamed Menu" && ok "move: the companion moves too" || bad move "$(ls -A "$S") / $(ls -A "$T/moved")"

# Replace: an older "Café Menu" with a companion of its own is replaced; both of the
# old ones go to the Trash, and the new file arrives with its own companion.
mkdir -p "$T/old"
printf 'an older menu' > "$T/old/Café Menu"
printf 'not AppleDouble, an old stray' > "$T/old/._Café Menu"
G4_FILES_TEST_ANSWER=replace op copy "$T/old" "$CAFE"
has "$T/old/Café Menu" "$AD" && cmp -s "$T/old/Café Menu" "$CAFE" &&
	trashed "$T/old/._Café Menu" && trashed "$T/old/Café Menu" &&
	ok "replace: the old file and its companion go to the Trash, the new pair takes their place" ||
	bad replace "$(ls -A "$T/old") $(cat "$T/op.log")"

# A stray "._" where a file arrives without one is taken away (to the Trash).
printf 'stray' > "$T/dst/._Plain"
printf 'plain' > "$S/Plain"
op copy "$T/dst" "$S/Plain"
[ -f "$T/dst/Plain" ] && [ ! -e "$T/dst/._Plain" ] && trashed "$T/dst/._Plain" &&
	ok "a file with no companion: the stray one there goes to the Trash" || bad stray "$(ls -A "$T/dst")"

op trash "$T/moved/Renamed Menu"
gone "$T/moved/Renamed Menu" && trashed "$T/moved/._Renamed Menu" &&
	ok "Move to Trash: the companion goes to the Trash with it" || bad trash "$(ls -A "$T/moved") $(cat "$T/op.log")"

op put-back "$T/moved/Renamed Menu"
has "$T/moved/Renamed Menu" "$AD" && ! trashed "$T/moved/._Renamed Menu" &&
	ok "Put Back: the companion comes back with it" || bad putback "$(ls -A "$T/moved") $(cat "$T/op.log")"

# Dragged out of the Trash (a move from trash:///) rather than Put Back. (A name gvfs
# hasn't moved out of the Trash before: gvfs 1.57 never lists an item trashed again
# under such a name, companion or not.)
op trash "$T/dst/Café Menu 2"
TR=$(gio list -h -u -a trash::orig-path trash:/// | grep -F "orig-path=$T/dst/Caf" | grep -v "/._Caf" | cut -f1 | head -1)
mkdir -p "$T/out"
op move "$T/out" "$TR"
has "$T/out/Café Menu 2" "$AD" && ! trashed "$T/dst/._Café Menu 2" && ok "dragged out of the Trash: the companion comes too" ||
	bad trashdrag "$TR $(ls -A "$T/out") $(cat "$T/op.log")"

# A file and its companion both given (dragged in from another program): one item.
mkdir -p "$T/both"
op copy "$T/both" "$CAFE" "$S/._Café Menu"
has "$T/both/Café Menu" "$AD" && [ "$(ls -A "$T/both" | wc -l)" = 2 ] && ! grep -q "op:" "$T/op.log" &&
	ok "a file given with its companion: copied once, no questions" || bad both "$(ls -A "$T/both") $(cat "$T/op.log")"

# A folder: the companions inside it go with it (they are its contents).
op copy "$T/dst" "$T/sit/Program Folder"
n_src=$(find "$T/sit/Program Folder" -name '._*' | wc -l)
n_dst=$(find "$T/dst/Program Folder" -name '._*' | wc -l)
[ "$n_src" -gt 0 ] && [ "$n_src" = "$n_dst" ] && cmp -s "$T/sit/Program Folder/._Simple App" "$T/dst/Program Folder/._Simple App" &&
	ok "a folder copied with the $n_src companions in it" || bad folder "$n_src vs $n_dst"

# Another disk (/tmp is tmpfs here): the move becomes a copy, the companion too.
X=/tmp/g4-files-appledouble-x
rm -rf "$X"
mkdir -p "$X"
op move "$X" "$T/dst/Café Menu"
has "$X/Café Menu" "$AD" && has "$T/dst/Café Menu" "$AD" && ok "a move to another disk copies, the companion too" ||
	bad otherdisk "$(ls -A "$X") $(cat "$T/op.log")"
rm -rf "$X"

op empty-trash
[ -z "$(gio list -h trash:///)" ] && [ -z "$(ls -A "$T/home/.local/share/Trash/files")" ] &&
	ok "Empty Trash: nothing left, companions included" || bad empty "$(ls -A "$T/home/.local/share/Trash/files")"

# --op never runs in the copy already running for the session (it would turn its
# dialogs off): with one running, a second asks it, and it refuses.
env -u G4_FILES_NO_UNIQUE setsid "$F" --daemon >/dev/null 2>&1 < /dev/null &
sleep 3
printf 'keep me' > "$T/keep"
env -u G4_FILES_NO_UNIQUE timeout 30 "$F" --op trash "$T/keep" > "$T/op.log" 2>&1
[ -f "$T/keep" ] && grep -q "runs only in a copy of its own" "$T/op.log" &&
	ok "--op refused by the session's running copy" || bad unique "$(cat "$T/op.log")"
pkill -f "$F --daemon"

echo "== $pass passed, $fail failed"
[ $fail = 0 ]
