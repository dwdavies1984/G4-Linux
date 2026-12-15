#!/bin/sh
# Build g4-wm (and the test helpers) natively in the forge VM, for the tests.
#   bin/forge run apps/wm/tests/build-vm.sh
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
OUT=/tmp/g4wm
mkdir -p $OUT/build
cp "$SRC"/*.c "$SRC"/*.h "$SRC"/Makefile $OUT/build/ || exit 1
cd $OUT/build && make -s CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" LDFLAGS="-fsanitize=address,undefined" 2>&1 | grep -E "warning|error|Error" | head -60
[ -x $OUT/build/g4-wm ] || { echo "build failed"; exit 1; }
cp $OUT/build/g4-wm $OUT/g4-wm
# The GTK test program.
gcc -O1 -g -std=gnu11 -Wall -Wextra -o $OUT/gtktest "$SRC/tests/gtktest.c" $(pkg-config --cflags --libs gtk+-3.0) 2>&1 | grep -E "warning|error" | head -20
echo "built: $(ls -la $OUT/g4-wm | awk '{print $5}') bytes"
