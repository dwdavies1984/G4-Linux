#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Does a commit build? Every program of G4 Linux's own, from the commit alone: exported with
# git archive into an empty folder (so a file left uncommitted in the working tree can't hide
# that the commit lacks it), then each built natively in the forge VM (x86-64) with -Wall, at
# nice 19 so the other builds and tests in the VM come first.
#   bin/forge run scripts/tests/build-head.sh [REV]      (default HEAD)
# One line per program: ok (and its warnings), FAIL and the first error, or SKIP when the VM
# lacks a library it needs (pkg-config's word, said so the VM can be given it). Exits 1 if
# anything failed. Build logs: $T/build/DIR/build.log.
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
REV=${1:-HEAD}
T=${BUILD_HEAD_DIR:-/tmp/g4buildhead}
JOBS=${JOBS:-6}

sha=$(git -C "$REPO" rev-parse --short "$REV^{commit}") || { echo "build-head: no commit $REV"; exit 2; }
rm -rf "$T" && mkdir -p "$T/build" || exit 2
git -C "$REPO" archive --format=tar "$sha" | tar -x -C "$T/build" || { echo "build-head: git archive $sha failed"; exit 2; }
cd "$T/build" || exit 2

# Each folder with a Makefile of ours: the apps, the shell, and the rest (not the overlay's copies)
dirs=$(find apps shell browser help splash radio mac-look scripts/perf installer -maxdepth 2 -name Makefile 2>/dev/null |
	sed 's#/Makefile$##' | sort -u)

echo "build-head: $sha ($(git -C "$REPO" log -1 --format=%s "$sha" | cut -c1-70)...), $(echo "$dirs" | wc -w) programs"
failed=0 skipped=0
for d in $dirs; do
	nice -n 19 make -C "$d" -j"$JOBS" CFLAGS="-O2 -Wall" KC_DIR="$T/build/apps/keychain" > "$d/build.log" 2>&1
	st=$?
	warnings=$(grep -c ': warning:' "$d/build.log")
	if [ $st = 0 ]; then
		printf 'ok    %-22s%s\n' "$d" "$([ "$warnings" != 0 ] && echo " ($warnings warnings)")"
		continue
	fi
	# A library the VM hasn't got: pkg-config says which. (Not the commit's fault: said apart.)
	missing=$(grep -o -E "Package '[^']+'(, required by '[^']+',)? not found|Package [a-z0-9_.+-]+ was not found" "$d/build.log" | head -1)
	if [ -n "$missing" ] && ! grep -q -E ': error:' "$d/build.log"; then
		printf 'SKIP  %-22s the VM lacks: %s\n' "$d" "$missing"
		skipped=$((skipped + 1))
		continue
	fi
	first=$(grep -m1 -E ': (fatal )?error:|undefined reference|No rule to make target|: No such file' "$d/build.log")
	[ -n "$first" ] || first=$(grep -v '^\s*$' "$d/build.log" | tail -1)
	printf 'FAIL  %-22s %s\n' "$d" "$(echo "$first" | sed "s#$T/build/##g" | cut -c1-180)"
	failed=$((failed + 1))
done
echo "build-head: $sha: $failed failed, $skipped skipped (the VM lacks a library)"
[ $failed = 0 ]
