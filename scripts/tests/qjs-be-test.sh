#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-compile QuickJS-ng's test runner for the G4 with the forge's cross
# compiler, then run upstream's own test suite (tests.conf) in the PowerPC
# build root under emulation: does the engine work big-endian?
set -u
. "$1/forge/lib.sh"
SRC=/tmp/qjs/quickjs-0.18.0
sudo rm -rf "$XR/tmp/qjs" && sudo cp -r "$SRC" "$XR/tmp/qjs"
sudo chroot "$XR" /bin/bash -c "cd /tmp/qjs && \
  $TARGET-gcc -O2 -mcpu=7450 -maltivec -D_GNU_SOURCE -o qjs qjs.c gen/repl.c gen/standalone.c quickjs.c quickjs-libc.c dtoa.c libregexp.c libunicode.c -lm -lpthread -ldl && \
  $TARGET-gcc -O2 -mcpu=7450 -maltivec -D_GNU_SOURCE -o run-test262 run-test262.c quickjs.c quickjs-libc.c dtoa.c libregexp.c libunicode.c -lm -lpthread -ldl 2>&1 | grep -E error | head; file run-test262 | cut -d, -f1-2" || exit 1
sudo rm -rf "$BR/tmp/qjs" && sudo cp -r "$XR/tmp/qjs" "$BR/tmp/qjs"
sudo chroot "$BR" /usr/bin/env QEMU_CPU=7447a /bin/sh -c "cd /tmp/qjs && timeout 1200 ./run-test262 -c tests.conf" > /tmp/qjs-suite.log 2>&1
echo "exit=$?"; grep -vE "^(tests/|Running)" /tmp/qjs-suite.log | tail -15
