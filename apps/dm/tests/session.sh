#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-dm's test session, in place of g4-session: notes what it was given, starts
# processes that try to outlive it, and waits until the tests say "log out".
O=/tmp/g4dm/out
me=$(id -un)
# Asked to stop (g4-dm stopping, or X gone): noted, so the tests see it was asked.
trap 'echo "TERM $(date +%s.%N)" >> $O/signals-$me; rm -f $O/started-$me; exit 0' TERM
trap 'echo "HUP $(date +%s.%N)" >> $O/signals-$me' HUP
{
	echo "id: $(id)"
	echo "pgid: $(ps -o pgid= -p $$ | tr -d ' ') sid: $(ps -o sid= -p $$ | tr -d ' ') pid: $$"
	grep -E '^(Uid|Gid|Groups|NoNewPrivs|CapEff|CapPrm|CapBnd)' /proc/self/status
	echo "umask: $(umask)"
	echo "cwd: $(pwd)"
	if xdpyinfo > /dev/null 2>&1; then echo "x: ok"; else echo "x: refused"; fi
	ls -ln "$XAUTHORITY" 2>&1 | awk '{print "xauthority:", $1, $3, $4}'
	if [ -e "/run/g4linux/basic-session-$me" ]; then echo "basic: yes"; else echo "basic: no"; fi
	if cat /run/g4-dm/xserver.auth > /dev/null 2>&1; then echo "root's cookie: READ"; else echo "root's cookie: unreadable"; fi
	if ls /run/g4-dm > /dev/null 2>&1; then echo "g4-dm's folder: LISTED"; else echo "g4-dm's folder: closed"; fi
	if [ -e /run/g4-dm/greeter ]; then echo "login window's folder: THERE"; else echo "login window's folder: gone"; fi
	# Every open file of this shell: nothing of g4-dm's (no socket to it, no root log).
	for f in /proc/$$/fd/*; do echo "fd: ${f##*/} $(readlink "$f")"; done
	echo "--- env"
	env | sort
} > $O/session-$me.txt 2>&1
# The cookie, kept where the tests can try it on the next X server.
cp "$XAUTHORITY" $O/cookie-$me 2>/dev/null
chmod 644 $O/cookie-$me 2>/dev/null
echo "to stderr: the session log, $(date +%s.%N)" >&2
# A screen of the session's own, for the screenshot.
xsetroot -solid '#2b5f8e' 2>/dev/null
# A session that opens its screen to anyone (the next X server mustn't be).
[ -e $O/session-xhost ] && xhost + > /dev/null 2>&1 && echo "xhost: access control off" >> $O/session-$me.txt
# A session that never stops talking (the log's cap).
[ -e $O/noisy ] && head -c 5000000 /dev/zero | tr '\0' 'x' >&2

# Ones that try to stay: in the same group; a new session; one that ignores SIGTERM
# and SIGHUP; a daemon (double fork and setsid); one that's stopped.
sleep 100001 &
setsid sh -c 'sleep 100002 & exec sleep 100003' &
sh -c 'trap "" TERM HUP; while :; do sleep 1; done' &
( setsid sh -c 'setsid sleep 100004 > /dev/null 2>&1 < /dev/null &' & )
sh -c 'kill -STOP $$; sleep 100005' &
# An X client for as long as the X server lasts: the session ends with its screen,
# as g4-session does when g4-wm loses it.
xprop -root -spy > /dev/null 2>&1 &
xp=$!
echo "started" > $O/started-$me

while [ ! -e $O/logout ] && kill -0 $xp 2>/dev/null; do
	sleep 0.2
done
rm -f $O/started-$me
exit 0
