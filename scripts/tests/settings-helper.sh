#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings' root helper through real pkexec and polkit, in the forge VM: each
# action does what it should inside the pretend system, refuses what it shouldn't,
# and pkexec asks polkit about the right action (the policy's exec.argv1).
# First: scripts/tests/settings-app.sh build && ... root && ... polkit-on
#   bin/forge run scripts/tests/settings-helper.sh
set -u
T=/tmp/g4s
R=$T/root
H=/usr/libexec/g4-settings-helper
ME=$(id -un)
ok=0; bad=0
pass() { echo "PASS  $*"; ok=$((ok + 1)); }
fail() { echo "FAIL  $*"; bad=$((bad + 1)); }
# run ARGS...: pkexec the helper; its exit status in $st, its message in $msg.
run() { msg=$(pkexec --disable-internal-agent $H "$@" 2>&1 < "${IN:-/dev/null}"); st=$?; }
# The action polkit was last asked about (the test rule logs it).
asked() { sleep .3; sudo journalctl -t g4s-test --since "-5s" --no-pager -o cat 2>/dev/null | tail -1; }
ran() { sudo tail -1 $R/ran 2>/dev/null; }

echo "== timezone"
run timezone Europe/London
[ $st = 0 ] && [ "$(cat $R/etc/timezone)" = Europe/London ] && [ "$(readlink $R/etc/localtime)" = ../usr/share/zoneinfo/Europe/London ] &&
	pass "timezone Europe/London: /etc/timezone and the /etc/localtime link" || fail "timezone: st=$st $msg"
[ "$(asked)" = org.g4linux.settings.timezone ] && pass "pkexec asked polkit about org.g4linux.settings.timezone" || fail "action: $(asked)"
for z in ../../etc/passwd 'Europe/London;id' posix/Europe/London Nowhere/Atlantis '' Europe//London .hidden/x 'a b'; do
	run timezone "$z"
	[ $st != 0 ] && pass "timezone refuses '$z' ($msg)" || fail "timezone took '$z'"
done
[ "$(cat $R/etc/timezone)" = Europe/London ] && pass "still Europe/London after the refusals" || fail "zone changed"
run timezone Pacific/Auckland

echo "== network-time"
sudo rm -f $R/ran
run network-time off
[ $st = 0 ] && [ "$(ran)" = "rc-update del chronyd default" ] && pass "network-time off: rc-update del chronyd default" || fail "ntp off: st=$st $msg ran=$(ran)"
[ "$(asked)" = org.g4linux.settings.network-time ] && pass "action org.g4linux.settings.network-time" || fail "action: $(asked)"
sudo rm -f $R/etc/runlevels/default/chronyd
run network-time on
[ $st = 0 ] && sudo grep -q "rc-update add chronyd default" $R/ran && sudo grep -q "rc-service chronyd start" $R/ran &&
	pass "network-time on: rc-update add, rc-service start" || fail "ntp on: st=$st $msg $(sudo cat $R/ran)"
sudo touch $R/etc/runlevels/default/chronyd
run network-time maybe; [ $st = 2 ] && pass "network-time refuses 'maybe'" || fail "network-time maybe: $st"

echo "== set-time (the test build notes it; the VM's clock is left alone)"
before=$(date +%s)
run set-time 1800000000
[ $st = 0 ] && [ "$(cat $R/set-time)" = 1800000000 ] && [ $(( $(date +%s) - before )) -lt 5 ] && pass "set-time 1800000000 noted" || fail "set-time: st=$st $msg"
for t in 123 99999999999 1e9 -1800000000 18000000x0 4102444800; do
	run set-time "$t"; [ $st != 0 ] && pass "set-time refuses '$t'" || fail "set-time took '$t'"
done

echo "== date-time: the three under one action (the Date & Time pane's lock)"
run date-time timezone Europe/Paris
[ $st = 0 ] && [ "$(cat $R/etc/timezone)" = Europe/Paris ] && pass "date-time timezone Europe/Paris" || fail "date-time timezone: st=$st $msg"
[ "$(asked)" = org.g4linux.settings.date-time ] && pass "action org.g4linux.settings.date-time" || fail "action: $(asked)"
for z in ../etc/passwd Etc/../../x /Europe/Paris posix/Europe/Paris "Not/A/Zone/Here" "Europe/Paris;id"; do
	run date-time timezone "$z"; [ $st != 0 ] && pass "date-time timezone refuses '$z'" || fail "date-time timezone took '$z'"
done
[ "$(cat $R/etc/timezone)" = Europe/Paris ] && pass "still Europe/Paris after the refusals" || fail "zone changed"
run date-time timezone Pacific/Auckland
sudo rm -f $R/ran; run date-time network-time off
[ $st = 0 ] && [ "$(ran)" = "rc-update del chronyd default" ] && pass "date-time network-time off" || fail "date-time ntp off: st=$st $msg"
sudo touch $R/etc/runlevels/default/chronyd
for v in maybe 1 "" "on off"; do
	run date-time network-time "$v"; [ $st != 0 ] && pass "date-time network-time refuses '$v'" || fail "date-time network-time took '$v'"
done
run date-time set-time 1800000001
[ $st = 0 ] && [ "$(cat $R/set-time)" = 1800000001 ] && pass "date-time set-time 1800000001 noted" || fail "date-time set-time: st=$st $msg"
for t in 123 4102444800 1e9 x; do
	run date-time set-time "$t"; [ $st != 0 ] && pass "date-time set-time refuses '$t'" || fail "date-time set-time took '$t'"
done
for wrong in "autologin on" "picture x" "timezone"; do
	run date-time $wrong; [ $st != 0 ] && pass "date-time refuses '$wrong'" || fail "date-time took '$wrong'"
done

echo "== autologin"
orig=$(grep -v '^autologin=' $R/etc/g4linux/login.conf)
run autologin on
[ $st = 0 ] && grep -qx "autologin=$ME" $R/etc/g4linux/login.conf && [ "$(grep -v '^autologin=' $R/etc/g4linux/login.conf)" = "$orig" ] &&
	pass "autologin on: autologin=$ME, every other line as it was" || fail "autologin on: st=$st $msg"
[ "$(stat -c %U:%a $R/etc/g4linux/login.conf)" = root:644 ] && pass "login.conf stays root's, 644 (g4-dm insists)" || fail "login.conf $(stat -c %U:%a $R/etc/g4linux/login.conf)"
[ "$(asked)" = org.g4linux.settings.autologin ] && pass "action org.g4linux.settings.autologin" || fail "action: $(asked)"
run autologin off
[ $st = 0 ] && grep -qx "autologin=" $R/etc/g4linux/login.conf && [ "$(grep -c '^autologin' $R/etc/g4linux/login.conf)" = 1 ] &&
	pass "autologin off: autologin= (one line)" || fail "autologin off: st=$st $msg"
run autologin root; [ $st = 2 ] && pass "autologin refuses a name (it only ever means the one asking)" || fail "autologin root: $st"

echo "== real-name"
run real-name "Dylan Q. Davies"
[ $st = 0 ] && [ "$(ran)" = "usermod -c Dylan Q. Davies -- $ME" ] && pass "real-name: usermod -c NAME -- $ME" || fail "real-name: st=$st $msg ran=$(ran)"
[ "$(asked)" = org.g4linux.settings.real-name ] && pass "action org.g4linux.settings.real-name" || fail "action: $(asked)"
run real-name "Māori Ōtautahi"; [ $st = 0 ] && pass "real-name takes UTF-8 (macrons)" || fail "utf-8 name: $msg"
for n in 'a:b' 'a,b' 'x=y' 'back\slash' "$(printf 'new\nline')" ' padded' '' "$(printf '\xc0\xaf')" "$(head -c 80 /dev/zero | tr '\0' a)" '-bad' ; do
	sudo rm -f $R/ran; run real-name "$n"
	if [ "$n" = '-bad' ]; then
		[ $st = 0 ] && [ "$(ran)" = "usermod -c -bad -- $ME" ] && pass "real-name '-bad' goes to usermod as -c's value, after --" || fail "-bad: $msg $(ran)"
	else
		[ $st != 0 ] && [ -z "$(ran)" ] && pass "real-name refuses '$(printf %q "$n" | cut -c1-20)'" || fail "real-name took '$n'"
	fi
done

echo "== picture"
python3 - > $T/face.png <<'PY'
import struct, zlib, sys
def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
w = h = 64
raw = b''.join(b'\0' + b''.join(bytes([x * 4, y * 4, 200]) for x in range(w)) for y in range(h))
sys.stdout.buffer.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
PY
IN=$T/face.png run picture
[ $st = 0 ] && cmp -s $T/face.png $R/var/lib/g4linux/pictures/$ME.png && [ "$(stat -c %U:%a $R/var/lib/g4linux/pictures/$ME.png)" = root:644 ] &&
	pass "picture: /var/lib/g4linux/pictures/$ME.png, the same bytes, root's, 644" || fail "picture: st=$st $msg"
[ "$(asked)" = org.g4linux.settings.picture ] && pass "action org.g4linux.settings.picture" || fail "action: $(asked)"
IN=/etc/passwd run picture; [ $st != 0 ] && pass "picture refuses a file that isn't a PNG ($msg)" || fail "picture took /etc/passwd"
head -c 100 $T/face.png > $T/cut.png; IN=$T/cut.png run picture; [ $st != 0 ] && pass "picture refuses half a PNG ($msg)" || fail "picture took half"
{ cat $T/face.png; echo trailing; } > $T/tail.png; IN=$T/tail.png run picture; [ $st != 0 ] && pass "picture refuses bytes after IEND ($msg)" || fail "picture took a tail"
python3 -c "import sys,struct; sys.stdout.buffer.write(open('$T/face.png','rb').read()[:16] + struct.pack('>II', 5000, 5000) + open('$T/face.png','rb').read()[24:])" > $T/big.png
IN=$T/big.png run picture; [ $st != 0 ] && pass "picture refuses 5000 x 5000 ($msg)" || fail "picture took 5000x5000"
head -c 2000000 /dev/urandom > $T/huge; IN=$T/huge run picture; [ $st != 0 ] && pass "picture refuses 2 MB ($msg)" || fail "picture took 2 MB"
cmp -s $T/face.png $R/var/lib/g4linux/pictures/$ME.png && pass "the good picture is still there after the refusals" || fail "picture replaced"
run picture-remove
[ $st = 0 ] && [ ! -e $R/var/lib/g4linux/pictures/$ME.png ] && pass "picture-remove" || fail "picture-remove: $msg"
run picture-remove; [ $st = 0 ] && pass "picture-remove again: nothing to do, no error" || fail "picture-remove twice: $msg"

echo "== brightness"
run brightness nv_backlight 5
[ $st = 0 ] && [ "$(cat $R/sys/class/backlight/nv_backlight/brightness 2>/dev/null)" = 5 ] && pass "brightness nv_backlight 5" || fail "brightness: st=$st $msg"
[ "$(asked)" = org.g4linux.settings.brightness ] && pass "action org.g4linux.settings.brightness" || fail "action: $(asked)"
for a in "nv_backlight 17" "nv_backlight -1" "nv_backlight 1e1" "../../../etc 1" "nv_backlight/../x 1" "nobody 1" ".. 1"; do
	run brightness $a; [ $st != 0 ] && pass "brightness refuses '$a'" || fail "brightness took '$a'"
done

echo "== keyboard"
run keyboard gb-mac
[ $st = 0 ] && [ "$(ran)" = "g4-setup --keyboard gb-mac" ] && pass "keyboard gb-mac: g4-setup --keyboard gb-mac" || fail "keyboard: st=$st $msg"
[ "$(asked)" = org.g4linux.settings.keyboard ] && pass "action org.g4linux.settings.keyboard" || fail "action: $(asked)"
for k in 'nz-mac;id' dvorak '../x' '--root'; do run keyboard "$k"; [ $st != 0 ] && pass "keyboard refuses '$k'" || fail "keyboard took '$k'"; done

echo "== anything else"
run bogus; [ $st = 127 ] && [ "$(asked)" = org.freedesktop.policykit.exec ] &&
	pass "an unknown action: pkexec asks for pkexec's own action (an administrator), which isn't given" || fail "bogus: $st $(asked)"
run timezone a b; [ $st = 2 ] && pass "too many arguments: usage" || fail "extra args: $st"
run; [ $st != 0 ] && pass "no action: refused" || fail "no args"
msg=$(sudo $H timezone UTC 2>&1); [ $? != 0 ] && echo "$msg" | grep -q pkexec && pass "run by root without pkexec: refused (no PKEXEC_UID)" || fail "sudo: $msg"
msg=$($H timezone UTC 2>&1); [ $? != 0 ] && pass "run unprivileged: refused ($msg)" || fail "unprivileged ran"
msg=$(pkexec --disable-internal-agent env LD_PRELOAD=/x $H timezone UTC 2>&1); [ $? != 0 ] && pass "pkexec env LD_PRELOAD=... is refused by polkit (no action for env)" || fail "env: $msg"

echo "== $ok passed, $bad failed"
[ $bad = 0 ]
