#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The login keychain in the forge VM (x86-64): g4-keychaind and g4-keychain built from the
# tree, a scratch home. A round trip, the store's file, locking, a wrong password, a password
# change, a login whose password differs (update, and a new keychain), another user refused,
# Mail's and Calendar/Contacts' files moved in, a changed row caught, no secret in the log.
#   bin/forge run bash apps/keychain/tests/keychain-test.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/kc
pass=0 fail=0
check() { if eval "$2"; then echo "ok    $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
pkill -f "^$T/build/g4-keychaind" 2>/dev/null; sleep .3
rm -rf $T && mkdir -p $T/build $T/run && chmod 700 $T/run
cp -a $REPO/apps/keychain/. $T/build/ && make -C $T/build -s CFLAGS="-O2 -g" 2> $T/build.log || { cat $T/build.log; exit 1; }
check "builds with no warnings" '! grep -q "warning" $T/build.log'
home() { rm -rf $T/home && mkdir -p $T/home; }
export HOME=$T/home XDG_DATA_HOME=$T/home/.local/share XDG_CONFIG_HOME=$T/home/.config XDG_RUNTIME_DIR=$T/run
K=$T/build/g4-keychain D=$T/home/.local/share/g4linux/keychain.db LOG=$T/service.log
start() {   # start [PASSWORD]: the service as g4-dm starts it, the password on a pipe
	pkill -f "^$T/build/g4-keychaind" 2>/dev/null; sleep .3
	if [ $# -gt 0 ]; then printf '%s' "$1" | setsid $T/build/g4-keychaind --login >> $LOG 2>&1 &
	else setsid $T/build/g4-keychaind < /dev/null >> $LOG 2>&1 & fi
	for i in $(seq 50); do [ -S $T/run/g4-keychain ] && $K status > /dev/null 2>&1 && break; sleep .1; done
}
SECRET='s3cr et	ü"\x' PW1='correct horse' PW2='battery staple 2' PW3='new login 3'
home; : > $LOG
start "$PW1"
check "at login: a new keychain, unlocked" '[ "$($K status)" = unlocked ]'
check "the store: 0600 in a 0700 folder" '[ "$(stat -c %a $D)" = 600 ] && [ "$(stat -c %a $(dirname $D))" = 700 ] && [ "$(stat -c %a $T/run/g4-keychain)" = 600 ]'
printf '%s\n' "$SECRET" | $K set web https://example.com dylan "Example"
check "round trip: set, then get the same" '[ "$($K get web https://example.com dylan)" = "$SECRET" ]'
check "the secret isn't in the file in the clear" '! grep -qa "s3cr et" $D'
check "list: its names, no secret" '$K list | grep -q "web	https://example.com	dylan	Example" && ! $K list | grep -q "s3cr"'
$K lock
check "locked: get refused (exit 5), list still shows" '$K get web https://example.com dylan > /dev/null 2>&1; [ $? = 5 ] && $K list | grep -q example.com'
echo "wrong password" | $K unlock 2> /dev/null; r=$?
check "a wrong password: refused (exit 4), still locked" '[ $r = 4 ] && [ "$($K status)" = locked ]'
echo "$PW1" | $K unlock
check "the right password: unlocked, the secret back" '[ "$($K status)" = unlocked ] && [ "$($K get web https://example.com dylan)" = "$SECRET" ]'
printf '%s\n%s\n' "wrong" "$PW2" | $K passwd 2> /dev/null; r=$?
check "change with a wrong old password: refused" '[ $r = 4 ]'
printf '%s\n%s\n' "$PW1" "$PW2" | $K passwd
$K lock
echo "$PW1" | $K unlock 2> /dev/null; r1=$?; echo "$PW2" | $K unlock; r2=$?
check "after a change: the old password fails, the new opens it" '[ $r1 = 4 ] && [ $r2 = 0 ] && [ "$($K get web https://example.com dylan)" = "$SECRET" ]'
start "$PW2"
check "the next login with the new password: unlocked" '[ "$($K status)" = unlocked ]'
start "$PW3"
check "a login whose password changed elsewhere: mismatch, secrets held back" '[ "$($K status)" = mismatch ] && ! $K get web https://example.com dylan > /dev/null 2>&1'
echo "wrong" | $K update 2> /dev/null; r=$?
check "update with a wrong old password: refused" '[ $r = 4 ] && [ "$($K status)" = mismatch ]'
echo "$PW2" | $K update
check "update with the old password: unlocked, secret kept" '[ "$($K status)" = unlocked ] && [ "$($K get web https://example.com dylan)" = "$SECRET" ]'
start "$PW3"
check "and it now opens with the login password" '[ "$($K status)" = unlocked ]'
start "another"
$K reset
check "a new keychain instead: unlocked, empty, the old file kept aside" '[ "$($K status)" = unlocked ] && [ -z "$($K list)" ] && ls $(dirname $D)/keychain-renamed-*.db > /dev/null 2>&1'
# Another user: root reaches the socket (the folder doesn't stop root) and is refused by its
# credentials; nobody can't reach it at all (the folder is 0700).
sudo env XDG_RUNTIME_DIR=$T/run $K status > /dev/null 2>&1; r=$?
check "root asking: refused (peer credentials)" '[ $r != 0 ] && grep -q "refused a connection from another user" $LOG'
sudo -u nobody env XDG_RUNTIME_DIR=$T/run $K status > /dev/null 2>&1; r=$?
check "another user: can't reach it" '[ $r != 0 ]'
# A changed row: its names moved onto another's secret fail GCM's check.
printf '%s\n' "other" | $K set web https://other.example dylan "Other"
python3 -c "import sqlite3; d = sqlite3.connect('$D'); d.execute(\"UPDATE items SET account = 'eve' WHERE service = 'https://other.example'\"); d.commit()"
check "a row whose names were changed outside: its secret won't open" '! $K get web https://other.example eve > /dev/null 2>&1'
# Moving the old files in.
home; : > $LOG
mkdir -p $T/home/.local/share/g4linux/mail $T/home/.config/g4linux
printf 'acct1\t%s\nacct2\t%s\n' "$(printf 'mail pw 1' | base64)" "$(printf 'p\tw\n2' | base64)" > $T/home/.local/share/g4linux/mail/passwords
printf '[Passwords]\nicloud-1a2b3c=dav pw\\s1\n' > $T/home/.config/g4linux/account-passwords
start "$PW1"
check "migration: Mail's two passwords in" '[ "$($K get mail acct1)" = "mail pw 1" ] && [ "$($K get mail acct2 | head -c 3)" = "p	w" ]'
check "migration: Calendar and Contacts' password in" '[ "$($K get account icloud-1a2b3c)" = "dav pw 1" ]'
check "migration: the old files gone" '[ ! -e $T/home/.local/share/g4linux/mail/passwords ] && [ ! -e $T/home/.config/g4linux/account-passwords ]'
start "$PW1"
check "migration: once only (a second login moves nothing)" '[ $(grep -c "moved in" $LOG) = 1 ]'
check "no password or secret in the service's log" '! grep -qE "s3cr|correct horse|battery|mail pw|dav pw|new login" $LOG'
pkill -f "^$T/build/g4-keychaind"; sleep .5
check "SIGTERM: stopped, the socket gone" '[ ! -e $T/run/g4-keychain ] && grep -q "keys forgotten" $LOG'
echo "scrypt N here: $(python3 -c "import sqlite3; print(sqlite3.connect('$D').execute(\"SELECT v FROM meta WHERE k = 'n'\").fetchone()[0])")"
echo "passed $pass, failed $fail"
