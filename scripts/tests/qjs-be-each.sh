#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run each QuickJS-ng suite test on its own, big-endian under emulation, to
# find which ones fail (the whole-suite run aborts before printing anything).
set -u
. "$1/forge/lib.sh"
cd /tmp/qjs/quickjs-0.18.0
excl=$(sed -n '/^\[exclude\]/,/^\[/p' tests.conf | grep '^tests/')
pass=0; fail=0
for t in $(ls tests/*.js); do
  echo "$excl" | grep -qx "$t" && continue
  if sudo chroot "$BR" /usr/bin/env QEMU_CPU=7447a /bin/sh -c "cd /tmp/qjs && timeout 300 ./run-test262 -c tests.conf -f $t" > /tmp/qjs-one.log 2>&1; then
    pass=$((pass+1))
  else
    fail=$((fail+1)); echo "FAIL $t: $(grep -vE '^(Running|qemu:)' /tmp/qjs-one.log | head -3 | tr '\n' ' ' | cut -c1-240)"
  fi
done
echo "big-endian (emulated G4): $pass passed, $fail failed"
