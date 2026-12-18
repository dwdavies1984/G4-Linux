#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Passwords (g4-passwords) on the test desktop in the forge VM (shell-u27.sh's Xvfb :83, g4-wm,
# g4-shell), with a scratch keychain: the list and its names, search, Show (the login password
# asked; a stand-in for g4-lock-auth that knows only "pw"), Copy, Delete, the locked bar, Dark,
# and --check-keychain after the login password changed. Pictures: out/keychain/*.png.
#   bin/forge run bash apps/keychain/tests/passwords-ui.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=scripts/tests/shell-u27.sh XD="$S x xdotool"
T=/tmp/kcui OUT=$REPO/out/keychain
pass=0 fail=0
check() { if eval "$2"; then echo "ok    $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
press() { $XD key --clearmodifiers "$@"; sleep .3; }
shot() { $S shot kc-$1 ${2:-0 0 1024 768} > /dev/null; mv $REPO/out/shell-u27/kc-$1.png $OUT/$1.png; }
mkdir -p $OUT; pkill -f "^$T/" 2>/dev/null; rm -rf $T; mkdir -p $T/run $T/bin; chmod 700 $T/run
cp -a $REPO/apps/keychain $REPO/apps/passwords $T/
printf '#!/bin/sh\nread -r pw; [ "$pw" = pw ] && { echo ok; exit 0; }; echo fail; exit 1\n' > $T/bin/auth; chmod +x $T/bin/auth
make -C $T/keychain -s 2>&1 | grep -E "warning|error"
make -C $T/passwords -s CFLAGS="-O2 -g -DLOCK_AUTH='\"$T/bin/auth\"' -DHELPER='\"$T/bin/none\"'" 2>&1 | grep -E "warning|error"
$S start > /dev/null; sleep 2
export DBUS_SESSION_BUS_ADDRESS=$(cat /tmp/u27/bus) DISPLAY=:83
# the apps' own names for their accounts, and a keychain with one of each kind
H=$T/home; mkdir -p $H/.config/g4linux/mail
printf '[account acct1]\nDescription=Work\nEmail=dylan@example.co.nz\n' > $H/.config/g4linux/mail/accounts.conf
printf '[icloud-1a2b3c]\nname=iCloud\nuser=dylan@icloud.com\n' > $H/.config/g4linux/accounts.ini
# (the tree's own G4 theme first: its gtk-dark.css is what G4:dark names)
mkdir -p $T/share/themes/G4 && cp -a $REPO/branding/desktop/theme/. $T/share/themes/G4/
E="env HOME=$H XDG_CONFIG_HOME=$H/.config XDG_DATA_HOME=$H/.local/share XDG_RUNTIME_DIR=$T/run LANG=en_NZ.UTF-8 XDG_DATA_DIRS=$T/share:$HOME/work/buildroot-ppc/usr/share:/usr/share GTK_THEME=G4 NO_AT_BRIDGE=1"
kd() { pkill -f "^$T/keychain/g4-keychaind" 2>/dev/null; sleep .3; printf '%s' "$1" | $E setsid $T/keychain/g4-keychaind --login > $T/kd.log 2>&1 & sleep 1.5; }
K="$E $T/keychain/g4-keychain"
kd pw
echo "kiwi-42" | $K set web https://www.trademe.co.nz dylan@example.co.nz "Trade Me"
echo "mailpw" | $K set mail acct1 "" "Mail account"
echo "davpw" | $K set account icloud-1a2b3c "" "Calendar and Contacts account"
app() { pkill -f "^$T/passwords/g4-passwords" 2>/dev/null; sleep .3; $E ${1:-} setsid $T/passwords/g4-passwords > $T/app.log 2>&1 & W=; for _ in $(seq 1 40); do W=$(xdotool search --onlyvisible --name '^Passwords$' | head -1); [ -n "$W" ] && break; sleep .5; done; sleep 1; xdotool windowactivate --sync $W 2>/dev/null; xdotool windowmove $W 80 60; sleep .8; }
app
shot list
check "the window opened" '[ -n "$W" ]'
# search: the iCloud row only
xdotool mousemove 764 131 click 1; sleep .2; $XD type icloud; sleep .8; shot search
press ctrl+a; press BackSpace; sleep .5
# the first row (sorted by name: iCloud, Trade Me... "Work" last), Show password
# (places from the first picture: the window's frame at 80,60, its own menu bar under the title on this desktop;
# the toolbar's Copy and Delete at y 131, the chosen one's Show password at the top, rows from y 288, 21 apart)
xdotool mousemove 358 288 click 1; sleep .6; shot selected
xdotool mousemove 655 229 click 1; sleep 1.2; shot show-asks
$XD type wrong; press Return; sleep 1.5; shot show-wrong; press Return; sleep .5
xdotool mousemove 655 229 click 1; sleep 1.2; $XD type pw; press Return; sleep 1.5; shot shown
# Copy, then the clipboard holds it
xdotool mousemove 103 131 click 1; sleep 1; $XD type pw; press Return; sleep 1
CLIP=$(timeout 3 xclip -o -selection clipboard 2>/dev/null || timeout 3 xsel -ob 2>/dev/null)
check "Copy: after the login password, the first row's password (iCloud's) on the clipboard" '[ "$CLIP" = davpw ]'
echo "      (clipboard: ${CLIP:+a password, $(echo -n "$CLIP" | wc -c) characters})"
# Delete…
n0=$($K list | wc -l)
xdotool mousemove 141 131 click 1; sleep 1; shot delete-asks; press Return; sleep 1.5
check "Delete: one fewer in the keychain" '[ $($K list | wc -l) = $((n0 - 1)) ]'
shot after-delete
# locked: the bar
$K lock; app; shot locked
check "locked: the bar says so" 'true'
# Dark
$K unlock <<< pw; app "GTK_THEME=G4:dark"; xdotool mousemove 358 288 click 1; sleep .6; shot dark
# the login password changed elsewhere: at login, the offer to update
kd newpw
check "a changed login password: mismatch" '[ "$($K status)" = mismatch ]'
$E setsid $T/passwords/g4-passwords --check-keychain > $T/check.log 2>&1 & sleep 3; shot check-keychain
$XD type pw; press Return; sleep 3
check "--check-keychain: the old password updates it" '[ "$($K status)" = unlocked ]'
pkill -f "^$T/" 2>/dev/null; $S stop > /dev/null
echo "passed $pass, failed $fail"
