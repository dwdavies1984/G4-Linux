#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build g4-wm (and the test helpers) natively in the forge VM, for the tests.
#   bin/forge run apps/wm/tests/build-vm.sh
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
OUT=${G4WM_TMP:-$HOME/work/g4wm}   # (as run.sh has it)
mkdir -p $OUT/build
cp "$SRC"/*.c "$SRC"/*.h "$SRC"/Makefile $OUT/build/ || exit 1
cd $OUT/build && make -s CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" LDFLAGS="-fsanitize=address,undefined" 2>&1 | grep -E "warning|error|Error" | head -60
[ -x $OUT/build/g4-wm ] || { echo "build failed"; exit 1; }
cp $OUT/build/g4-wm $OUT/g4-wm
# The GTK test program.
gcc -O1 -g -std=gnu11 -Wall -Wextra -o $OUT/gtktest "$SRC/tests/gtktest.c" $(pkg-config --cflags --libs gtk+-3.0) 2>&1 | grep -E "warning|error" | head -20
# The real programs to tile (G4 Linux's Files, Terminal and Text), each built from a copy
# (nothing written into the source tree). Files is being worked on: if the tree's copy
# doesn't build, the last committed one.
REPO=$(cd "$SRC/../.." && pwd)
mkdir -p $OUT/apps
for app in files terminal text; do
	rm -rf $OUT/apps/$app
	cp -r "$REPO/apps/$app" $OUT/apps/$app
	rm -f $OUT/apps/$app/*.o
	if ! (cd $OUT/apps/$app && make -s CFLAGS="-O1 -g" > $OUT/apps/$app.log 2>&1); then
		rm -rf $OUT/apps/$app && mkdir -p $OUT/apps/$app
		git -C "$REPO" archive HEAD "apps/$app" | tar -x -C $OUT/apps/$app --strip-components=2
		(cd $OUT/apps/$app && make -s CFLAGS="-O1 -g" > $OUT/apps/$app.log 2>&1) &&
			echo "$app: the tree's copy didn't build; the committed one did" || echo "$app: build failed"
	fi
done
ls $OUT/apps/files/g4-files $OUT/apps/terminal/g4-terminal $OUT/apps/text/g4-text 2>&1 | tr '\n' ' '; echo
echo "built: $(ls -la $OUT/g4-wm | awk '{print $5}') bytes"
