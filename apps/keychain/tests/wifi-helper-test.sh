#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-settings-helper's wifi-password, in its test build (everything inside a pretend root):
# iwd's file names (as they are; "=" and hex), the Passphrase line only, the refusals.
#   bin/forge run bash apps/keychain/tests/wifi-helper-test.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/kcwifi R=$T/root
pass=0 fail=0
check() { if eval "$2"; then echo "ok    $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
sudo rm -rf $T; mkdir -p $T/src && cp -a $REPO/apps/settings/. $T/src/
make -C $T/src -s test-helper TEST_ROOT=$R CFLAGS="-O2 -g" 2> $T/build.log; check "builds with no warnings" '! grep -q warning $T/build.log'
sudo mkdir -p $R/var/lib/iwd && sudo chmod 700 $R/var/lib/iwd
printf '[Security]\nPreSharedKey=abcd\nPassphrase=kiwi fruit 42\n' | sudo tee "$R/var/lib/iwd/Home Net.psk" > /dev/null
printf '[Settings]\nAutoConnect=true\n[Security]\nPassphrase=caf\xc3\xa9 pw\n' | sudo tee "$R/var/lib/iwd/=436166c3a9.psk" > /dev/null
printf '[Security]\nPreSharedKey=abcd\n' | sudo tee "$R/var/lib/iwd/KeyOnly.psk" > /dev/null
printf '[Settings]\nPassphrase=not this\n' | sudo tee "$R/var/lib/iwd/Wrong-Section.psk" > /dev/null
H="sudo env PKEXEC_UID=$(id -u) $T/src/g4-settings-helper-test wifi-password"
check "a plain name: its file, the password" '[ "$($H "Home Net" 2>&1)" = "kiwi fruit 42" ]'
check "a name with other characters: the hex file" '[ "$($H "Café" 2>&1)" = "café pw" ]'
check "a network with only a key: says so" '! $H KeyOnly > /dev/null 2>&1 && $H KeyOnly 2>&1 | grep -q "only a key"'
check "Passphrase outside [Security]: not taken" '! $H Wrong-Section > /dev/null 2>&1'
check "an unknown network: refused" '! $H Nowhere > /dev/null 2>&1'
check "a path in the name can't escape (hex-named, so not found)" '! $H "../../etc/shadow" > /dev/null 2>&1'
check "too long a name: refused" '! $H "$(printf "%040d" 0)" > /dev/null 2>&1'
check "without pkexec's word: refused" '! sudo $T/src/g4-settings-helper-test wifi-password "Home Net" > /dev/null 2>&1'
check "the policy file is well formed, with the action" 'python3 -c "import xml.dom.minidom as m; m.parse(\"$REPO/apps/settings/org.g4linux.settings.policy\")" && grep -q "org.g4linux.settings.wifi-password" $REPO/apps/settings/org.g4linux.settings.policy'
echo "passed $pass, failed $fail"
