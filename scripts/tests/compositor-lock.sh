#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The gate before any g4-compositor build goes to a real Mac: the lock screen, unlocking
# and the screen saver must show. On 17 December g4-compositor-3 left Dylan's lock
# screen invisible (locked, input held, his desktop showing, no password prompt).
#
#   scripts/tests/compositor-lock.sh [COMPOSITOR.c] [VAR=value...]        (in the forge VM)
#
# Under g4-wm, with a desktop of still windows (a terminal and xlogo):
#   1. the saver (screen-saver=3s, drift, no password): the screen stops showing the
#      desktop; the pointer moved, the desktop is back;
#   2. g4-lock --now: g4-lock --status says locked, and the screen isn't the desktop,
#      2.5 s after and again 6 s after (past the compositor's half-second wait before it
#      sets itself aside for a full-screen window);
#   3. the password typed (a stand-in for g4-lock-auth takes "g4test"): g4-lock says
#      unlocked, and the desktop is back.
# BYPASS=1: locking while a game in front draws straight to the screen.
# "The screen" is what's on it as composited: the root window's contents (only the
# compositor draws there), compared with the desktop as it was before; "the desktop"
# means more than 97% of it the same. Exits 0 if all of that held, 1 if not, 2 if the
# scene didn't start.
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}; [ $# -gt 0 ] && shift
T=$(mktemp -d /tmp/compositor-lock.XXXXXX); mkdir -p $T/wm $T/lock $T/home; chmod 700 $T/home
PIDS=()
cleanup() { kill "${PIDS[@]}" 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T 2>/dev/null; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
# (The locker, its lock screen and the drift saver, found where they're built.)
cp -r apps/lock/. $T/lock/
(cd $T/lock && make LIBEXECDIR=$T/lock SAVERDIR=$T/lock/savers g4-lock g4-lock-ui savers/drift >$T/lockbuild.log 2>&1) ||
	{ echo "g4-lock didn't build:"; tail -3 $T/lockbuild.log; exit 2; }
# The password check: a stand-in that takes "g4test" (the real one asks PAM, and there's
# no password to give it here). Same protocol: the password on its input; ok or fail.
printf '#!/bin/sh\npw=$(cat)\nif [ "$pw" = g4test ]; then echo ok; exit 0; fi\necho fail; exit 1\n' > $T/lock/g4-lock-auth
chmod +x $T/lock/g4-lock-auth
export HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_RUNTIME_DIR=$T/home NO_AT_BRIDGE=1 LANG=C.UTF-8
unset DBUS_SESSION_BUS_ADDRESS
mkdir -p $T/home/.config/g4linux
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
kill -0 $X 2>/dev/null || { echo "Xvfb :$D didn't start"; exit 2; }
export DISPLAY=:$D
xsetroot -solid '#3a5a80'
$T/wm/g4-wm >$T/wm.log 2>&1 & PIDS+=($!); sleep 1
env "$@" $T/g4-compositor --debug 2>$T/comp.log & C=$!; PIDS+=($C); sleep 1.5
if ! kill -0 $C 2>/dev/null || ! grep -q "renderer" $T/comp.log; then echo "the compositor didn't start:"; tail -3 $T/comp.log; exit 2; fi
xterm -geometry 60x16+80+120 -e sh -c 'echo a still terminal; sleep 600' & PIDS+=($!)
xlogo -geometry 300x300+600+300 & PIDS+=($!)
xdotool mousemove 1000 10; sleep 2
import -window root $T/desktop.png
# How much of the screen is the desktop as it was (percent).
same() { import -window root $T/now.png; local d=$(compare -metric AE -fuzz 4% $T/desktop.png $T/now.png /dev/null 2>&1); echo $(( 100 - ${d%%.*} * 100 / (1024 * 768) )); }
fail=0
check() {   # what, want (desktop|not), percent, name (its picture: /tmp/compositor-lock-NAME.png)
	cp $T/now.png /tmp/compositor-lock-$4.png 2>/dev/null
	if [ "$2" = desktop ]; then [ $3 -ge 97 ] && echo "   ok: $1 ($3% the desktop)" || { echo "   WRONG: $1: only $3% the desktop"; cp $T/now.png /tmp/compositor-lock-wrong-$4.png; fail=1; }
	else [ $3 -lt 60 ] && echo "   ok: $1 ($3% the desktop)" || { echo "   WRONG: $1: $3% the desktop (it should be covered)"; cp $T/now.png /tmp/compositor-lock-wrong-$4.png; fail=1; }; fi
}
echo "1. the saver"
printf 'screen-saver=3s\nsaver=drift\nrequire-password=never\ndisplay-sleep=0\n' > $T/home/.config/g4linux/lock
$T/lock/g4-lock --session >$T/lock.log 2>&1 & L=$!; PIDS+=($L); sleep 1
kill -0 $L 2>/dev/null || { echo "g4-lock --session didn't start:"; tail -3 $T/lock.log; exit 2; }
sleep 4.5; check "the saver showing" not $(same) saver
xdotool mousemove 500 400; sleep 2.5; check "the saver gone, the desktop back" desktop $(same) saver-gone
echo "2. locked"
# (The saver off first: at 3 s it would start again while the rest is set up. The pointer
# moved just before, as the check above can take most of those 3 s on a busy machine: the
# saver had started again, and with the password now needed at once, it locked.)
xdotool mousemove 900 30; sleep 0.1; xdotool mousemove 1000 10
printf 'screen-saver=0\nsaver=drift\nrequire-password=0\ndisplay-sleep=0\n' > $T/home/.config/g4linux/lock; sleep 1
# BYPASS=1: a game in front, drawing straight to the screen through the overlay (where
# the lock screen is): locking must end that at once.
bypass=0; for a in "$@"; do [ "$a" = BYPASS=1 ] && bypass=1; done
if [ $bypass = 1 ]; then
	# (Waited for: with the machine busy, xterm took more than the 2 s once.)
	xterm -class BypassGame -geometry 60x18+300+200 -e top -d 0.3 & PIDS+=($!)
	game=; for k in $(seq 1 30); do game=$(xdotool search --class BypassGame | head -1); [ -n "$game" ] && break; sleep 0.5; done
	sleep 1
	xprop -id $game -f _NET_WM_BYPASS_COMPOSITOR 32c -set _NET_WM_BYPASS_COMPOSITOR 1
	xdotool windowactivate --sync $game; sleep 1.5
	grep -q "draws straight to the screen" $T/comp.log && echo "   (a game in front, drawing straight to the screen)" || { echo "   WRONG: the game wasn't drawing straight to the screen"; fail=1; }
	import -window root $T/desktop.png      # (the desktop as it is now, with the game)
fi
# (The picture to compare with must be the desktop. Once, with the machine busy, the saver
# had started again before it was taken (it was all one colour), and every check after it
# compared with the saver. Moved off, and taken again.)
for k in 1 2 3; do
	[ "$(identify -format %k $T/desktop.png 2>/dev/null)" -gt 1 ] 2>/dev/null && break
	echo "   (the desktop's picture was all one colour: the saver? taken again)"
	xdotool mousemove 1000 20; sleep 0.3; xdotool mousemove 1000 10; sleep 2
	import -window root $T/desktop.png
done
$T/lock/g4-lock --now >>$T/lock.log 2>&1; sleep 2.5
st=$($T/lock/g4-lock --status 2>/dev/null); [ "$st" = locked ] && echo "   ok: g4-lock says locked" || { echo "   WRONG: g4-lock says '$st'"; fail=1; }
check "the lock screen, 2.5 s after" not $(same) lock-2s
sleep 3.5; check "the lock screen, 6 s after" not $(same) lock-6s
grep -E "fills the screen|compositing again|cover is" $T/comp.log | sed 's/^/   (compositor) /'
echo "3. the password typed"
xdotool mousemove 520 420; sleep 0.5; xdotool type --delay 40 g4test; sleep 0.3; xdotool key Return; sleep 3
st=$($T/lock/g4-lock --status 2>/dev/null)
if [ "$st" = locked ]; then   # (typed before the prompt was ready: once more)
	sleep 1; xdotool type --delay 40 g4test; sleep 0.3; xdotool key Return; sleep 3
	st=$($T/lock/g4-lock --status 2>/dev/null)
fi; [ "$st" = unlocked ] && echo "   ok: g4-lock says unlocked" || { echo "   WRONG: g4-lock says '$st'"; fail=1; }
check "the desktop back" desktop $(same) unlocked
[ -n "$LOCKDEBUG" ] && { cp $T/comp.log /tmp/compositor-lock-comp.log; cp $T/lock.log /tmp/compositor-lock-lock.log; cp $T/desktop.png /tmp/compositor-lock-desktop.png; }
exit $fail
