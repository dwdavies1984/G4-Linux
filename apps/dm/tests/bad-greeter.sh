#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# A login window that misbehaves, for the tests. What it does comes from a file the
# tests write (/tmp/g4dm/out/bad-greeter):
#   crash       exits at once
#   garbage     sends nonsense (a NUL inside the name), then waits
#   quit        sends WDM's code 4 ("stop the display manager"), then waits
#   flood       sends a request too big to be one of g4-login's
#   escape      tries to keep a process going after it's stopped, to read root's cookie,
#               to write in g4-dm's folder, and leaves links for root's clean-up to follow
#   xhost       turns off the X server's access control (xhost +), then logs in as ok does
#   ok          sends a right password for g4locktest
#   (else)      waits
mode=$(cat /tmp/g4dm/out/bad-greeter 2>/dev/null)
L=/tmp/g4dm/out/bad-greeter.log
echo "bad-greeter: $mode as $(id -un), fd 3: $(readlink /proc/$$/fd/3)" >> $L
ok() { printf '\012g4locktest\014Tasman-27-ok\001\013WindowMaker\000' >&3; }
case "$mode" in
crash) exit 3 ;;
garbage) printf '\003a\000b\001x\000' >&3; sleep 30 ;;
quit) printf '\000\000\004\004quit\000' >&3; sleep 30 ;;
flood)
	a=$(head -c 255 /dev/zero | tr '\0' A)
	{ printf '\377%s\377%s' "$a" "$a"; for i in 1 2 3 4 5 6; do printf '\001\377%s' "$a"; done; } >&3
	sleep 30 ;;
escape)
	setsid sh -c 'sleep 100009' < /dev/null > /dev/null 2>&1 &
	if cat /run/g4-dm/xserver.auth > /dev/null 2>&1; then echo "escape: read root's cookie" >> $L; fi
	if [ -w /run/g4linux ]; then echo "escape: can write /run/g4linux" >> $L; fi
	if touch /run/g4-dm/planted 2>/dev/null; then echo "escape: wrote in /run/g4-dm" >> $L; fi
	if ln -sf /etc/shadow /run/g4-dm/xserver.auth 2>/dev/null; then echo "escape: replaced root's cookie" >> $L; fi
	# Links for root's clean-up of this folder to follow, if it would.
	ln -s /etc/hostname "$HOME/hostname-link"
	mkdir -p "$HOME/sub" && ln -s /etc "$HOME/sub/etc-link" && touch "$HOME/sub/file"
	echo "escape: links planted in $HOME" >> $L
	exec sleep 30 ;;
xhost)
	xhost + >> $L 2>&1
	xhost 2>&1 | head -1 >> $L
	ok; sleep 30 ;;
ok) ok; sleep 30 ;;
*) sleep 30 ;;
esac
