#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-dm's tests, as root in the forge VM (vm.sh test runs this). Each test starts its
# own g4-dm in the foreground (-n) with its own settings, on Xvfb :61 (or, with
# G4DM_XORG=1, real Xorg with the dummy driver on vt7), drives the real login window
# with xdotool, and leaves nothing behind. Screenshots go to out/dm/ in the repo.
#
#   tests.sh                 every test
#   tests.sh NAME...         only these:
#     cycle        login, the session's surroundings, logout, the next login window
#     wrong        a wrong password: the window shakes, nothing starts
#     faillock     three wrong passwords lock the account; the right one is then refused
#     refused      /run/nologin, an expired password, an expired account, a shell that
#                  isn't a login shell, an unknown name
#     basic        Shift held: the basic session's note, gone at logout
#     autologin    autologin=: once, then the login window; never root nor a non-login shell
#     live         the live CD's way: an account with no password logged in by itself,
#                  then, after logout, in again from the login window with no password
#     greeter-kill the login window killed: a fresh X server and window
#     give-up      a login window that keeps failing: g4-dm gives up, cleanly
#     x-kill       X killed at the login window, and during a session
#     dm-kill      g4-dm itself killed (SIGKILL): X, the login window and the session go
#                  with it, and a new g4-dm starts cleanly
#     sigterm      SIGTERM at the login window, and during a session
#     bad-greeter  a login window that sends nonsense, or tries to escape
#     xhost        X's access control turned off by the login window, or by a session:
#                  neither reaches the next one
#     power        Restart, Shut Down and Sleep (the login window stays)
#     users        two accounts: the row of pictures, a wrong and the right password for each
#     daemon       in the background as OpenRC runs it: the PID file, only one at a time
#     logcap       a session log past 4 MB is cut back (takes a minute)
#     keychain     the login keychain: the password handed over on a pipe, the service as
#                  the account, unlocked, and gone at logout (g4-keychaind stands at
#                  /usr/libexec for the test, then is taken away)
#     handoff      the Setup Assistant's hand-over: the first session at once, once only;
#                  a wrong password, a pipe others could open, or none written: the login window
set -u
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
T=/tmp/g4dm
B=$T/bin
O=$T/out
C=$T/conf
SHOTS=$REPO/out/dm
LSHOTS=$REPO/out/login             # (the login window as the Mac's: its pictures)
U=g4locktest
UID_T=4242
PASS='Tasman-27-ok'
D=:61
DN=61
XORG=${G4DM_XORG:-}
mkdir -p $C $SHOTS
chmod 1777 $O

pass=0
fail=0
failed=()
cur=""
ok() { echo "  ok: $*"; pass=$((pass + 1)); }
bad() { echo "  FAIL: $*"; fail=$((fail + 1)); failed+=("$cur: $*"); }
check() { local what="$1"; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }
not() { ! "$@"; }
note() { echo "  ($*)"; }

# ---- Pieces ----

# write_conf [KEY=VALUE...]: this test's settings (root's, as g4-dm insists).
write_conf() {
	{
		echo "display=$D"
		if [ -n "$XORG" ]; then
			echo "vt=7"
			echo "x-server=/usr/lib/xorg/Xorg"
			echo "x-options=-config $T/xorg-dummy.conf -logfile $O/Xorg.$DN.log"
		else
			echo "vt=0"
			echo "x-server=/usr/bin/Xvfb"
			echo "x-options=-screen 0 1024x768x24"
		fi
		echo "greeter=$B/g4-login"
		echo "session=$B/session.sh"
		echo "restart=$B/power.sh"
		echo "shut-down=$B/power.sh"
		echo "sleep=$B/power.sh"     # (never the VM's own suspend)
		echo "log=$O/dm.log"
		printf '%s\n' "$@"
	} > $C/login.conf
	chown root:root $C/login.conf
	chmod 644 $C/login.conf
}

DM=""
# start_dm [OPTIONS]: g4-dm in the foreground, as its own process session with no
# terminal (as OpenRC leaves it), and in a systemd scope of its own: outside any
# logind session, as a service of OpenRC's is (else logind takes the session's
# worker for part of the login these tests run in, and registers no session for
# it). (systemd-run --scope execs g4-dm itself: it stays our child.)
start_dm() {
	rm -f $O/dm.log $O/dm.out $O/started-* $O/session-*.txt $O/cookie-* $O/signals-* $O/logout \
		$O/greeter-cookie $O/power.log $O/bad-greeter.log $O/noisy $O/session-xhost
	setsid systemd-run --scope --quiet --collect --unit="g4dm-test-$RANDOM" -- \
		$B/g4-dm -n -c $C/login.conf "$@" < /dev/null > $O/dm.out 2>&1 &
	DM=$!
}

# wait_until SECONDS CMD...: until CMD succeeds (0) or the time's up (1).
wait_until() {
	local end=$((SECONDS + $1))
	shift
	while [ $SECONDS -lt $end ]; do
		"$@" && return 0
		sleep 0.2
	done
	"$@"
}
in_log() { grep -q -- "$1" $O/dm.log 2>/dev/null; }
log_count() { grep -c -- "$1" $O/dm.log 2>/dev/null || true; }
# log_at_least PATTERN N: PATTERN is in g4-dm's log N times or more (counted afresh each time).
log_at_least() { [ "$(log_count "$1")" -ge "$2" ]; }
dm_alive() { [ -n "$DM" ] && kill -0 "$DM" 2>/dev/null; }
dm_gone() { ! dm_alive; }

# As root on the display, with the X server's own cookie (only the tests do this).
x() { DISPLAY=$D XAUTHORITY=/run/g4-dm/xserver.auth "$@"; }
# As the test account, with the given cookie file.
as_user() { local auth="$1"; shift; runuser -u $U -- env -i DISPLAY=$D XAUTHORITY="$auth" PATH=/usr/bin:/bin "$@" > /dev/null 2>&1; }

xpid() { pgrep -f "^/usr/(bin/Xvfb|lib/xorg/Xorg) $D " | head -n 1; }
greeter_pid() { pgrep -u g4-greeter -o 2>/dev/null; }
greeter_procs() { pgrep -u g4-greeter 2>/dev/null; }
greeter_up() {
	greeter_pid > /dev/null || return 1
	[ -n "$(x xdotool search --onlyvisible --class g4-login 2>/dev/null)" ]
}
# The login window is up on a new X server (not the one given).
new_greeter_up() { local old="$1" now; now=$(xpid); [ -n "$now" ] && [ "$now" != "$old" ] && greeter_up; }
# There's a new X server (not the one given).
x_changed() { local now; now=$(xpid); [ -n "$now" ] && [ "$now" != "$1" ]; }
# first_line PATTERN: the line number in g4-dm's log where PATTERN first appears.
first_line() { grep -n -m1 -- "$1" $O/dm.log 2>/dev/null | cut -d: -f1; }

# The test account's processes, but for systemd's own per-user manager (the VM's
# logind starts it for any login, outside the session; G4 Linux's elogind doesn't),
# and zombies (ended, waiting for a parent of root's to collect them).
user_procs() {
	local p
	for p in $(pgrep -u $UID_T 2>/dev/null); do
		grep -q "user@$UID_T.service" /proc/$p/cgroup 2>/dev/null && continue
		[ "$(ps -o stat= -p $p 2>/dev/null | cut -c1)" = Z ] && continue
		echo "$p $(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null)"
	done
}
no_user_procs() { [ -z "$(user_procs)" ]; }

shot() {
	x import -window root "$SHOTS/$1.png" 2>/dev/null ||
		x sh -c "xwd -root -silent | convert xwd:- '$SHOTS/$1.png'" 2>/dev/null
	note "screenshot out/dm/$1.png"
}
lshot() {
	mkdir -p "$LSHOTS"
	x import -window root "$LSHOTS/$1.png" 2>/dev/null
	note "screenshot out/login/$1.png"
}

# Where things are on the login window (1024 x 768), as g4-login lays them out: the
# round buttons along the bottom (one account: Sleep, Restart, Shut Down, Other…), the
# pictures in a row (two accounts: each, then Other…), the name box under Other….
BTN_Y=682; SLEEP_X=368; RESTART_X=464; SHUTDOWN_X=560; OTHER_X=656
ROW_Y=307
NAME_BOX_Y=407

# type_login PASSWORD [shift]: into the login window's password box, then Return.
type_login() {
	sleep 0.8
	x xdotool type --delay 35 "$1"
	if [ "${2:-}" = shift ]; then
		x xdotool keydown Shift_L key Return keyup Shift_L
	else
		x xdotool key Return
	fi
}
# other_login NAME PASSWORD: "Other…", then a name and a password.
other_login() {
	sleep 0.8
	x xdotool mousemove $OTHER_X $BTN_Y click 1
	sleep 0.5
	x xdotool type --delay 35 "$1"
	x xdotool key Return
	sleep 0.2
	x xdotool type --delay 35 "$2"
	x xdotool key Return
}

session_has() { grep -q -- "$1" $O/session-$U.txt 2>/dev/null; }
has_line() { grep -q -- "$1" <<< "$2"; }
# vt_front N: bring virtual terminal N to the front (VT_ACTIVATE), as X does on a real
# graphics chip. (Xorg's dummy driver needs no console, so it never takes its VT.)
vt_front() { python3 -c "import fcntl, os; fd = os.open('/dev/tty0', os.O_RDWR); fcntl.ioctl(fd, 0x5606, $1); fcntl.ioctl(fd, 0x5607, $1)"; }
session_line() { grep -m1 -- "$1" $O/session-$U.txt 2>/dev/null; }

# Log in from the login window and wait for the test session. 0: it started.
login_ok() {
	type_login "$PASS" "${1:-}"
	wait_until 30 test -e $O/started-$U
}

# Log out (the session's first process ends), and wait for the next login window.
logout_ok() {
	local x1
	x1=$(xpid)
	touch $O/logout
	if wait_until 20 in_log "$U logged out"; then ok "logged out"; else bad "logout wasn't seen"; fi
	if wait_until 40 new_greeter_up "$x1"; then ok "a new X server and login window after logout"; else bad "no new login window after logout"; fi
	rm -f $O/logout
}

# The state g4-dm must leave once it has stopped.
check_clean() {
	check "g4-dm has stopped" dm_gone
	check "the X server has stopped" test -z "$(xpid)"
	check "the login window's account has no processes" test -z "$(greeter_procs)"
	check "the test account has no processes" no_user_procs
	user_procs | while read -r p rest; do echo "    left: $p (parent $(ps -o ppid= -p $p | tr -d ' ') $(ps -o user= -p "$(ps -o ppid= -p $p)" 2>/dev/null)) $rest"; done
	check "the X server's cookie is gone" test ! -e /run/g4-dm/xserver.auth
	check "the login window's folder is gone" test ! -e /run/g4-dm/greeter
	check "no basic-session note is left" test ! -e /run/g4linux/basic-session-$U
	check "the session's cookie is gone" test ! -e /run/user/$UID_T/Xauthority
}

# Stop g4-dm (SIGTERM, as OpenRC does) and check it leaves nothing.
finish() {
	if dm_alive; then
		kill -TERM "$DM"
		if ! wait_until 12 dm_gone; then
			bad "g4-dm didn't stop within 12 seconds of SIGTERM"
			kill -KILL "$DM" 2>/dev/null
		fi
	fi
	wait "$DM" 2>/dev/null
	check_clean
	tidy
}

# Whatever a failed test left: never carried into the next one.
tidy() {
	[ -n "$DM" ] && kill -KILL "$DM" 2>/dev/null
	local p
	p=$(xpid); [ -n "$p" ] && kill -KILL $p 2>/dev/null
	pkill -KILL -u g4-greeter 2>/dev/null
	pkill -KILL -f 'runuser -u g4locktest -- sleep 100077' 2>/dev/null
	for p in $(user_procs | cut -d' ' -f1); do kill -KILL $p 2>/dev/null; done
	rm -f /run/nologin $O/logout $O/noisy
	faillock --user $U --reset 2>/dev/null
	if [ -s $T/password-$U ]; then
		usermod -p "$(cat $T/password-$U)" $U
		rm -f $T/password-$U
	fi
	if [ -s $T/autologin.pam ]; then
		cp $T/autologin.pam /etc/pam.d/g4-dm-autologin
		rm -f $T/autologin.pam
	fi
	DM=""
	sleep 0.5
}

# ---- The tests ----

t_cycle() {
	rm -f $O/pam-daemon.log
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	ok "X is ready and the login window is up"
	sleep 1.5
	shot greeter
	check "the X server listens on no TCP port" sh -c "! ss -ltnp | grep -q \"pid=$(xpid),\""
	local g
	g=$(greeter_pid)
	check "the login window runs as g4-greeter" test "$(stat -c %U /proc/$g)" = g4-greeter
	check "the login window has no capabilities" grep -q '^CapEff:[[:space:]]*0*$' /proc/$g/status
	check "the login window can't gain privileges (no_new_privs)" grep -q '^NoNewPrivs:[[:space:]]*1' /proc/$g/status
	check "the login window's cookie is its own" test "$(stat -c '%U %a' /run/g4-dm/greeter/Xauthority)" = "g4-greeter 400"
	check "the X server's cookie is root's alone" test "$(stat -c '%U %a' /run/g4-dm/xserver.auth)" = "root 600"
	check "the X server refuses a connection with no cookie" not as_user /dev/null xdpyinfo
	cp /run/g4-dm/greeter/Xauthority $O/greeter-cookie && chmod 644 $O/greeter-cookie
	check "the login window's cookie works while it's up" as_user $O/greeter-cookie xdpyinfo
	local x1
	x1=$(xpid)

	if ! login_ok; then bad "the session didn't start"; tail -5 $O/dm.log; tidy; return; fi
	ok "logged in: the session started"
	sleep 1
	shot session
	check "the same X server, reset for the session" test "$(xpid)" = "$x1"
	check "the X server was reset with a new cookie" in_log "logged in (session"
	check "the session runs as the account (uid, gid)" session_has "uid=$UID_T($U) gid=$UID_T($U)"
	check "the session has no capabilities" session_has "CapEff:	0000000000000000"
	check "the session may gain privileges as usual (no no_new_privs)" session_has "NoNewPrivs:	0"
	check "the session reaches its X server" session_has "x: ok"
	check "the session's cookie: XDG_RUNTIME_DIR/Xauthority, the account's, 0600" \
		session_has "xauthority: -rw------- $UID_T $UID_T"
	check "XAUTHORITY points at it" session_has "^XAUTHORITY=/run/user/$UID_T/Xauthority$"
	check "HOME" session_has "^HOME=/home/$U$"
	check "USER" session_has "^USER=$U$"
	check "LOGNAME" session_has "^LOGNAME=$U$"
	check "SHELL" session_has "^SHELL=/bin/bash$"
	check "PATH" session_has "^PATH=/"
	check "DISPLAY" session_has "^DISPLAY=$D$"
	check "XDG_SESSION_ID (from logind)" session_has "^XDG_SESSION_ID="
	check "XDG_RUNTIME_DIR (from logind)" session_has "^XDG_RUNTIME_DIR=/run/user/$UID_T$"
	check "XDG_SESSION_TYPE=x11" session_has "^XDG_SESSION_TYPE=x11$"
	check "XDG_SESSION_CLASS=user" session_has "^XDG_SESSION_CLASS=user$"
	check "LANG, from the system's locale" session_has "^LANG="
	check "~/.profile ran (a login shell)" session_has "^G4DM_PROFILE=ran$"
	check "nothing of the tests' or root's environment" sh -c "! grep -qE '^(SUDO_|MAIL=/var/mail/root|HOME=/root|LOGNAME=root)' $O/session-$U.txt"
	check "umask 022" session_has "umask: 0022"
	check "starts in the home folder" session_has "cwd: /home/$U"
	check "the session can't read the X server's cookie" session_has "root's cookie: unreadable"
	check "the session can't list g4-dm's folder" session_has "g4-dm's folder: closed"
	check "the login window's folder is gone" session_has "login window's folder: gone"
	check "the session holds no socket (no way to talk to g4-dm)" sh -c "! grep -q '^fd: .*socket:' $O/session-$U.txt"
	check "the session holds no file of g4-dm's" sh -c "! grep -qE '^fd: .*(dm\.log|g4-dm)' $O/session-$U.txt"
	check "the session's output goes to ~/.local/share/g4linux/session.log" \
		grep -q "to stderr: the session log" /home/$U/.local/share/g4linux/session.log
	check "the login window's account has no processes left" test -z "$(greeter_procs)"
	check "the login window's old cookie is refused on the session's screen" not as_user $O/greeter-cookie xdpyinfo
	check "a connection with no cookie is refused" not as_user /dev/null xdpyinfo
	local sid
	sid=$(session_line "^XDG_SESSION_ID=" | cut -d= -f2)
	if [ -n "$sid" ]; then
		local info leader
		info=$(loginctl show-session "$sid" -p Type -p Class -p Remote -p Display -p Leader -p Name 2>/dev/null)
		note "logind: $(echo $info)"
		check "logind: an x11 session" grep -q '^Type=x11' <<< "$info"
		check "logind: the session's display" grep -q "^Display=$D" <<< "$info"
		leader=$(sed -n 's/^Leader=//p' <<< "$info")
		check "logind: its leader is g4-dm's worker (root, a child of g4-dm), not g4-dm" \
			sh -c "[ \"$(stat -c %U /proc/$leader 2>/dev/null)\" = root ] && [ \"$(ps -o ppid= -p $leader | tr -d ' ')\" = $DM ]"
		# A daemon a PAM module starts (pam_openrc's, for the person's own services) isn't
		# the session's: it passes to g4-dm, as it would to init, not to the worker.
		local pd
		pd=$(cat $O/pam-daemon.pid 2>/dev/null)
		check "a daemon PAM starts passes to g4-dm, not to the session's worker" \
			sh -c "[ -n '$pd' ] && [ \"\$(ps -o ppid= -p $pd | tr -d ' ')\" = $DM ]"
		[ -n "$XORG" ] && {
			vt_front 7
			sleep 1
			info=$(loginctl show-session "$sid" -p Seat -p VTNr -p Active 2>/dev/null)
			note "logind, with vt7 in front: $(echo $info)"
			check "logind: on seat0" has_line '^Seat=seat0' "$info"
			check "logind: on vt7" has_line '^VTNr=7' "$info"
			check "logind: the active session when vt7 is in front (polkit's 'active' rules)" has_line '^Active=yes' "$info"
			vt_front 1
		}
	fi

	logout_ok
	check "PAM's session was closed first, while the session's leftovers still ran" \
		grep -q "session running at close: yes" $O/pam-daemon.log
	check "...and its daemon was stopped by PAM's own close" sh -c "! pgrep -f 'sleep 10007[7]'"
	check "nothing of the session survived logout" no_user_procs
	[ -n "$(user_procs)" ] && user_procs | sed 's/^/    left: /'
	check "a stopped process and one that ignored SIGTERM were killed" in_log "didn't stop when asked: killing them"
	check "the session's cookie file is gone" test ! -e /run/user/$UID_T/Xauthority
	check "the session's cookie is refused by the next X server" not as_user $O/cookie-$U xdpyinfo
	check "a connection with no cookie is refused by the next X server" not as_user /dev/null xdpyinfo
	shot greeter-after-logout

	# Again: the first session's log is kept as session.log.old.
	if login_ok; then
		ok "logged in again"
		check "the last session's log is kept as session.log.old" \
			grep -q "to stderr: the session log" /home/$U/.local/share/g4linux/session.log.old
		logout_ok
	else
		bad "the second login didn't start a session"
	fi
	finish
}

t_wrong() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	local g x1
	g=$(greeter_pid)
	x1=$(xpid)
	type_login "not-the-password"
	if wait_until 15 in_log "not logged in"; then ok "a wrong password is refused"; else bad "no refusal logged"; fi
	check "the login window is told: wrong password (it shakes)" in_log "the login window is told: the name or password was wrong"
	sleep 0.7
	shot wrong-password
	check "the same login window carries on" test "$(greeter_pid)" = "$g"
	check "the same X server" test "$(xpid)" = "$x1"
	check "no session started" test ! -e $O/started-$U
	check "the password isn't in g4-dm's log" sh -c "! grep -q not-the-password $O/dm.log $O/dm.out"
	# The right one now works.
	if login_ok; then ok "then the right password logs in"; logout_ok; else bad "the right password didn't log in"; fi
	finish
}

t_faillock() {
	faillock --user $U --reset
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	local i
	for i in 1 2 3; do
		type_login "wrong-$i"
		wait_until 15 log_at_least 'not logged in' $i
		sleep 0.8
	done
	check "three wrong passwords refused" test "$(log_count 'not logged in')" -ge 3
	check "faillock counted them" sh -c "faillock --user $U | grep -c '^[0-9]' | grep -q 3"
	type_login "$PASS"
	if wait_until 15 log_at_least 'not logged in' 4; then ok "then the right password is refused too"; else bad "the fourth try wasn't refused"; fi
	check "faillock's lock was seen" in_log "(locked for now)"
	check "the login window is told: locked" in_log "the login window is told: locked"
	check "no session started" test ! -e $O/started-$U
	sleep 0.7
	shot locked
	faillock --user $U --reset
	if login_ok; then ok "once the lock is lifted, the right password logs in"; logout_ok; else bad "no login after the reset"; fi
	finish
}

t_refused() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	local n
	# Logins off.
	touch /run/nologin
	n=$(log_count 'not logged in')
	type_login "$PASS"
	wait_until 15 log_at_least 'not logged in' $(($n + 1))
	check "/run/nologin: refused, and the window says logins are off" in_log "the login window is told: logins are off"
	sleep 0.7; shot nologin
	rm -f /run/nologin

	# An expired password (must be changed first).
	local lastchg
	lastchg=$(getent shadow $U | cut -d: -f3)
	chage -d 0 $U
	n=$(log_count 'not logged in')
	type_login "$PASS"
	wait_until 15 log_at_least 'not logged in' $(($n + 1))
	check "an expired password: refused, and the window says so" in_log "the login window is told: the password has expired"
	sleep 0.7; shot password-expired
	chage -d "$lastchg" $U

	# An expired account.
	usermod -e 1970-01-02 $U
	n=$(log_count 'not logged in')
	type_login "$PASS"
	wait_until 15 log_at_least 'not logged in' $(($n + 1))
	check "an expired account: refused, and the window says so" in_log "the login window is told: the account has expired"
	usermod -e '' $U

	# A shell that isn't a login shell (nologin), with the right password.
	n=$(log_count 'not logged in')
	other_login g4dmnologin "$PASS"
	wait_until 15 log_at_least 'not logged in' $(($n + 1))
	check "a nologin shell: refused (not in /etc/shells)" in_log "g4dmnologin: the shell /usr/sbin/nologin isn't in /etc/shells"
	check "...and the window says the account can't log in here" in_log "the login window is told: the account may not log in here"
	sleep 0.7; shot denied

	# A name that's no account: refused as a wrong password, and never logged. (The
	# window is still at "Other…": its name box, then the password box.)
	n=$(log_count 'not logged in')
	sleep 0.8
	x xdotool mousemove 512 $NAME_BOX_Y click 1
	x xdotool key ctrl+a BackSpace
	x xdotool type --delay 35 "Tasman-not-a-name"
	x xdotool key Return
	sleep 0.2
	x xdotool type --delay 35 "whatever"
	x xdotool key Return
	wait_until 15 log_at_least 'not logged in' $(($n + 1))
	check "an unknown name: refused as a wrong password" sh -c "tail -2 $O/dm.log | grep -q 'the name or password was wrong'"
	check "...and the name typed isn't logged" sh -c "! grep -q Tasman-not-a-name $O/dm.log"
	check "no session started at any point" test ! -e $O/started-$U
	faillock --user $U --reset
	faillock --user g4dmnologin --reset
	finish
}

t_basic() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	if login_ok shift; then
		ok "logged in with Shift held"
		check "the session sees the basic-session note" session_has "basic: yes"
		check "the note is root's" test "$(stat -c %U /run/g4linux/basic-session-$U 2>/dev/null)" = root
		logout_ok
		check "the note is gone after logout" test ! -e /run/g4linux/basic-session-$U
	else
		bad "no session with Shift held"
	fi
	if login_ok; then
		check "without Shift: no note" session_has "basic: no"
		logout_ok
	else
		bad "no session without Shift"
	fi
	finish
}

t_autologin() {
	write_conf "autologin=$U"
	start_dm
	if wait_until 40 test -e $O/started-$U; then ok "logged in by itself"; else bad "no automatic login"; tidy; return; fi
	check "with no login window" test -z "$(greeter_procs)"
	check "...as the account" session_has "uid=$UID_T($U)"
	logout_ok
	sleep 3
	check "after logout, the login window (no second automatic login)" sh -c "[ ! -e $O/started-$U ] && [ -n \"\$(pgrep -u g4-greeter)\" ]"
	finish

	write_conf "autologin=root"
	start_dm
	if wait_until 40 greeter_up; then ok "autologin=root: refused, the login window instead"; else bad "autologin=root: no login window"; fi
	check "...and nobody logged in" test ! -e $O/started-root
	check "...said in the log" in_log "the automatic login didn't go through"
	finish

	write_conf "autologin=g4dmnologin"
	start_dm
	if wait_until 40 greeter_up; then ok "autologin of a nologin account: refused, the login window instead"; else bad "no login window"; fi
	check "...for its shell" in_log "g4dmnologin: the shell /usr/sbin/nologin isn't in /etc/shells"
	finish

	# g4-dm's own refusal of root, under PAM's (its autologin service without the
	# line that refuses system accounts, for a moment).
	cp /etc/pam.d/g4-dm-autologin $T/autologin.pam
	grep -v pam_succeed_if $T/autologin.pam > /etc/pam.d/g4-dm-autologin
	write_conf "autologin=root"
	start_dm
	if wait_until 40 greeter_up; then ok "autologin=root, PAM allowing it: still refused by g4-dm"; else bad "no login window"; fi
	check "...said in the log" in_log "root can't log in at the login screen"
	check "...and nobody logged in" sh -c "! ls $O/started-* > /dev/null 2>&1"
	finish                                  # (tidy puts the PAM file back)
}

t_live() {
	local hash
	hash=$(getent shadow $U | cut -d: -f2)
	echo "$hash" > $T/password-$U            # (tidy puts it back, whatever happens)
	passwd -d $U > /dev/null
	write_conf "autologin=$U"
	start_dm
	if wait_until 40 test -e $O/started-$U; then ok "an account with no password, logged in by itself"; else bad "no automatic login"; fi
	logout_ok
	type_login ""
	if wait_until 30 test -e $O/started-$U; then ok "after logout: in again from the login window, with no password"; else bad "no login with an empty password"; fi
	logout_ok
	finish
	check "the test account has its password back" sh -c "[ \"\$(getent shadow $U | cut -d: -f2)\" = '$hash' ]"
}

t_greeter_kill() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	local x1 g
	x1=$(xpid)
	g=$(greeter_pid)
	kill -KILL "$g"
	if wait_until 40 new_greeter_up "$x1"; then ok "killed: a fresh X server and login window"; else bad "no new login window after killing it"; fi
	check "the log says so" in_log "the login window stopped (signal 9"
	check "the new login window is a new process" test "$(greeter_pid)" != "$g"
	check "g4-dm carries on" dm_alive
	# And still logs in.
	if login_ok; then ok "and logging in works after"; logout_ok; else bad "no login after the restart"; fi
	finish
}

t_give_up() {
	write_conf "greeter=$B/bad-greeter.sh"
	echo crash > $O/bad-greeter; chmod 644 $O/bad-greeter
	start_dm
	if wait_until 60 dm_gone; then ok "a login window that keeps failing: g4-dm stops"; else bad "g4-dm didn't give up"; fi
	wait "$DM"
	local st=$?
	check "...with exit status 1" test "$st" = 1
	check "after five quick failures" test "$(log_count 'the login window stopped')" = 5
	check "the log says why" in_log "giving up: the login window kept stopping"
	check "each failure had a fresh X server" test "$(log_count 'the X server is ready')" = 5
	if [ -n "$XORG" ]; then
		# The plain message on the first console (its text, as the screen shows it).
		check "the first console says so, and how to try again" sh -c "tr -s ' ' < /dev/vcs1 | grep -q 'rc-service display-manager restart'"
		check "...and it's in front" test "$(cat /sys/class/tty/tty0/active)" = tty1
		tr -s ' ' < /dev/vcs1 | fold -w 80 | grep -v '^ *$' | tail -6 | sed 's/^/    tty1: /'
	fi
	rm -f $O/bad-greeter
	check_clean
	tidy
}

t_x_kill() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	local x1
	x1=$(xpid)
	kill -KILL "$x1"
	if wait_until 40 new_greeter_up "$x1"; then ok "X killed at the login window: a new X server and window"; else bad "no recovery from X being killed"; fi
	check "the log says so" in_log "the X server stopped"
	if ! login_ok; then bad "no session"; tidy; return; fi
	ok "logged in"
	x1=$(xpid)
	kill -KILL "$x1"
	if wait_until 30 in_log "the X server stopped during $U's session"; then ok "X killed during the session: noticed"; else bad "X's end during the session wasn't noticed"; fi
	if wait_until 40 new_greeter_up "$x1"; then ok "a new X server and login window"; else bad "no login window after X died"; fi
	check "nothing of the session survived" no_user_procs
	user_procs | sed 's/^/    left: /'
	check "the session's cookie file is gone" test ! -e /run/user/$UID_T/Xauthority
	finish
}

t_dm_kill() {
	local x1
	rm -f $O/pam-daemon.log
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	x1=$(xpid)
	kill -KILL "$DM"
	wait "$DM" 2>/dev/null
	check "killed at the login window: the login window goes with it" wait_until 10 sh -c "[ -z \"\$(pgrep -u g4-greeter)\" ]"
	x_gone_or_next "$x1"
	start_dm
	if wait_until 40 greeter_up; then ok "a new g4-dm starts cleanly after it"; else bad "no login window from a new g4-dm"; fi
	check "...with its own X server" x_changed "$x1"
	x_stopped_by_next "$x1"
	if ! login_ok; then bad "no session"; tidy; return; fi
	ok "logged in"
	x1=$(xpid)
	kill -KILL "$DM"
	wait "$DM" 2>/dev/null
	x_gone_or_next "$x1"
	start_dm
	if wait_until 40 greeter_up; then ok "a new g4-dm starts cleanly after that too"; else bad "no login window from a new g4-dm"; fi
	x_stopped_by_next "$x1"
	check "the old session ended with its screen, and its worker ended the rest" wait_until 15 no_user_procs
	user_procs | sed 's/^/    left: /'
	check "...closed its PAM session" wait_until 10 grep -q "session running at close" $O/pam-daemon.log
	check "...and removed its cookie" wait_until 10 test ! -e /run/user/$UID_T/Xauthority
	finish
}
# x_gone_or_next PID: g4-dm was killed. X goes with it (its parent-death signal), or,
# where something cleared that, is still running for the next g4-dm to stop.
X_LEFT=""
x_gone_or_next() {
	X_LEFT=""
	if wait_until 10 sh -c "! kill -0 $1 2>/dev/null"; then
		ok "the X server goes with it"
	else
		X_LEFT=$1
		note "the X server outlived it (its parent-death signal was cleared at exec: $(cat /proc/$1/attr/current 2>/dev/null | tr -d '\0'))"
	fi
}
x_stopped_by_next() {
	[ -n "$X_LEFT" ] || return 0
	check "...the new g4-dm stopped the X server the old one left" in_log "the X server of an earlier g4-dm ($X_LEFT) is still running: stopping it"
	check "...which is gone" sh -c "! kill -0 $X_LEFT 2>/dev/null"
}

t_sigterm() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	local t0
	t0=$SECONDS
	kill -TERM "$DM"
	if wait_until 12 dm_gone; then ok "SIGTERM at the login window: stopped in $((SECONDS - t0)) s"; else bad "didn't stop"; fi
	wait "$DM"
	check "...with exit status 0" test $? = 0
	check "...saying so" in_log "stopped"
	check_clean
	tidy

	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	if ! login_ok; then bad "no session"; tidy; return; fi
	ok "logged in"
	t0=$SECONDS
	kill -TERM "$DM"
	if wait_until 12 dm_gone; then ok "SIGTERM during a session: stopped in $((SECONDS - t0)) s (OpenRC asks again at 5)"; else bad "didn't stop"; fi
	wait "$DM"
	check "...with exit status 0" test $? = 0
	check "the session was asked to end (SIGHUP, SIGTERM) before anything was killed" grep -qE '^(HUP|TERM)' $O/signals-$U
	local a b
	a=$(first_line "ending $U's session")
	b=$(first_line "^.*g4-dm\[[0-9]*\]: stopped$")
	check "the session ended first, then X and g4-dm" sh -c "[ -n '$a' ] && [ -n '$b' ] && [ '$a' -lt '$b' ]"
	check "PAM's session closed without an error" sh -c "! grep -q 'pam_close_session' $O/dm.log"
	check_clean
	tidy
}

t_bad_greeter() {
	local mode x1
	for mode in garbage quit flood; do
		write_conf "greeter=$B/bad-greeter.sh"
		echo $mode > $O/bad-greeter; chmod 644 $O/bad-greeter
		start_dm
		if wait_until 40 in_log "the login window sent something it shouldn't"; then
			ok "$mode: refused"
		else
			bad "$mode: not refused"
		fi
		# (Read from the log, not by watching: each such window is a quick failure,
		# and after five g4-dm gives up, as it should, perhaps before a look could.)
		check "$mode: then a fresh X server and login window" wait_until 20 log_at_least "the X server is ready" 2
		check "$mode: nobody logged in" test ! -e $O/started-$U
		check "$mode: and nothing else stopped g4-dm" sh -c "! grep -qE 'giving up: the X|stopped as it started' $O/dm.log"
		finish
	done

	write_conf "greeter=$B/bad-greeter.sh"
	echo escape > $O/bad-greeter
	start_dm
	wait_until 40 pgrep -u g4-greeter -f 'sleep 100009' > /dev/null
	sleep 1
	check "escape: it can't read the X server's cookie" sh -c "! grep -q \"read root's cookie\" $O/bad-greeter.log"
	check "escape: it can't write to /run/g4linux" sh -c "! grep -q 'can write /run/g4linux' $O/bad-greeter.log"
	check "escape: it ran as g4-greeter" grep -q "as g4-greeter" $O/bad-greeter.log
	check "escape: it can't write in g4-dm's folder" sh -c "! grep -q 'wrote in /run/g4-dm' $O/bad-greeter.log && [ ! -e /run/g4-dm/planted ]"
	check "escape: it can't replace the X server's cookie" sh -c "! grep -q 'replaced root' $O/bad-greeter.log && [ ! -L /run/g4-dm/xserver.auth ]"
	check "escape: it planted links in its folder" grep -q "links planted" $O/bad-greeter.log
	check "escape: its runaway process is there" pgrep -u g4-greeter -f 'sleep 100009'
	kill -KILL "$(greeter_pid)" 2>/dev/null
	wait_until 20 in_log "the login window stopped"
	check "escape: its runaway process is killed with it" wait_until 10 sh -c "! pgrep -u g4-greeter -f 'sleep 100009'"
	check "escape: root's clean-up of its folder followed no link" sh -c "[ -s /etc/hostname ] && [ -e /etc/passwd ] && [ -e /etc/hosts ]"
	finish

	write_conf "greeter=$B/bad-greeter.sh"
	echo ok > $O/bad-greeter
	start_dm
	if wait_until 40 test -e $O/started-$U; then ok "a login window that only speaks the protocol (no GTK) logs in"; else bad "no session from the bare protocol"; fi
	echo idle > $O/bad-greeter               # (the next one only waits)
	x1=$(xpid)
	touch $O/logout
	if wait_until 20 in_log "$U logged out"; then ok "logged out"; else bad "logout wasn't seen"; fi
	check "then a new X server and login window" wait_until 40 sh -c "[ -n \"\$(pgrep -u g4-greeter)\" ]"
	check "...on a new X server" x_changed "$x1"
	rm -f $O/logout
	finish
	rm -f $O/bad-greeter
}

t_xhost() {
	# A login window that turns off X's access control: the reset at login undoes it.
	write_conf "greeter=$B/bad-greeter.sh"
	echo xhost > $O/bad-greeter; chmod 644 $O/bad-greeter
	start_dm
	if ! wait_until 40 test -e $O/started-$U; then bad "no session"; tidy; return; fi
	check "the login window turned off access control" grep -q "access control disabled" $O/bad-greeter.log
	check "...which the reset at login undid: no cookie, no way in" not as_user /dev/null xdpyinfo
	check "...and the session's own cookie works" session_has "x: ok"
	echo idle > $O/bad-greeter
	finish
	rm -f $O/bad-greeter

	# A session that turns it off: the next login window's X server is a new one.
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	touch $O/session-xhost; chmod 644 $O/session-xhost
	if ! login_ok; then bad "no session"; tidy; return; fi
	check "the session turned off access control" session_has "xhost: access control off"
	check "...so anyone could reach its screen" as_user /dev/null xdpyinfo
	rm -f $O/session-xhost
	logout_ok
	check "the next login window's X server lets no one in without a cookie" not as_user /dev/null xdpyinfo
	finish
}

t_power() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	sleep 1
	x xdotool mousemove $RESTART_X $BTN_Y click 1
	if wait_until 10 grep -q "as root" $O/power.log; then ok "Restart runs the restart command, as root"; else bad "Restart did nothing"; fi
	check "the log says it came from the login window" in_log "Restart, from the login window"
	check "the login window was stopped first" wait_until 5 test -z "$(greeter_procs)"
	finish

	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	sleep 1
	x xdotool mousemove $SHUTDOWN_X $BTN_Y click 1
	if wait_until 10 grep -q "as root" $O/power.log; then ok "Shut Down runs the shut-down command"; else bad "Shut Down did nothing"; fi
	check "the log says so" in_log "Shut Down, from the login window"
	finish

	# Sleep: the sleep command (elogind's suspend; here the stand-in), and the login
	# window stays, there on waking.
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	sleep 1
	local g
	g=$(greeter_pid)
	x xdotool mousemove $SLEEP_X $BTN_Y click 1
	if wait_until 10 grep -q "as root" $O/power.log; then ok "Sleep runs the sleep command, as root"; else bad "Sleep did nothing"; fi
	check "the log says so" in_log "Sleep, from the login window"
	sleep 1
	check "the login window stays, the same one" sh -c "[ \"\$(pgrep -u g4-greeter -o)\" = '$g' ]"
	check "...and still takes a login" login_ok
	logout_ok
	finish
}

# Two accounts: their pictures in a row, each chosen by a click; a wrong password
# shakes the field and starts nothing; Cancel goes back to the row; each logs in with
# their own password. (A second throwaway account, made for this and taken away.)
t_users() {
	local U2=g4dmsecond PASS2='Second-27-ok'
	id $U2 > /dev/null 2>&1 || useradd -m -u 4244 -c "Second Person" -s /bin/bash $U2
	printf '%s:%s\n' $U2 "$PASS2" | chpasswd
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; userdel -r $U2 2>/dev/null; return; fi
	sleep 1.2
	lshot login-dm-users
	ok "two accounts: the row of pictures (out/login/login-dm-users.png)"
	# The second, by a click on its picture (the middle of three: Test Person,
	# Second Person, Other…).
	x xdotool mousemove 512 $ROW_Y click 1
	sleep 0.6
	lshot login-dm-second
	local n
	n=$(log_count 'not logged in')
	type_login 'not-their-password'
	sleep 2.3
	lshot login-dm-wrong
	if wait_until 15 log_at_least 'not logged in' $((n + 1)); then ok "a wrong password: refused"; else bad "no refusal logged"; fi
	check "...and nothing started" test ! -e $O/started-$U2
	# Cancel: back to the row; then Test Person (the first), and the right password.
	x xdotool mousemove 512 $BTN_Y click 1
	sleep 0.6
	x xdotool mousemove 380 $ROW_Y click 1
	sleep 0.5
	if login_ok; then ok "Test Person chosen from the row: logged in"; else bad "Test Person's login didn't start"; fi
	check "...as Test Person" session_has "uid=$UID_T"
	logout_ok
	# The second person, with theirs.
	sleep 1
	x xdotool mousemove 512 $ROW_Y click 1
	sleep 0.5
	x xdotool type --delay 35 "$PASS2"
	x xdotool key Return
	if wait_until 30 test -e $O/started-$U2; then ok "Second Person logged in with their own password"; else bad "Second Person's login didn't start"; fi
	check "...as Second Person" grep -q "uid=4244" $O/session-$U2.txt
	touch $O/logout
	if wait_until 20 in_log "$U2 logged out"; then ok "logged out"; else bad "logout wasn't seen"; fi
	rm -f $O/logout
	finish
	pkill -9 -u 4244 2>/dev/null
	userdel -r $U2 2>/dev/null
	rm -f $O/session-$U2.txt $O/started-$U2 $O/cookie-$U2 $O/signals-$U2
}

t_daemon() {
	write_conf
	rm -f $O/dm.log
	setsid systemd-run --scope --quiet --collect --unit="g4dm-test-$RANDOM" -- \
		$B/g4-dm -c $C/login.conf < /dev/null > $O/dm.out 2>&1
	check "in the background: the starting process returns 0 at once" test $? = 0
	DM=$(cat /run/g4-dm.pid 2>/dev/null)
	check "/run/g4-dm.pid names the running g4-dm" sh -c "[ -n '$DM' ] && [ \"\$(readlink /proc/$DM/exe)\" = '$B/g4-dm' ]"
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	ok "the login window is up"
	local g
	g=$(greeter_pid)
	$B/g4-dm -n -c $C/login.conf > $O/dm2.out 2>&1
	check "a second g4-dm stops at once (exit 1)" test $? = 1
	check "...saying one is running" grep -q "running already" $O/dm2.out
	check "...and leaves the first alone" sh -c "[ \"\$(pgrep -u g4-greeter -o)\" = '$g' ] && [ -e /run/g4-dm/xserver.auth ] && [ \"\$(cat /run/g4-dm.pid)\" = '$DM' ]"
	kill -TERM "$DM"
	if wait_until 12 sh -c "! kill -0 $DM 2>/dev/null"; then ok "SIGTERM by its PID file stops it"; else bad "didn't stop"; fi
	check "the PID file is removed" test ! -e /run/g4-dm.pid
	check_clean
	tidy
}

t_logcap() {
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; tidy; return; fi
	touch $O/noisy; chmod 644 $O/noisy
	if ! login_ok; then bad "no session"; tidy; return; fi
	note "waiting for the worker's check (once a minute)"
	local log=/home/$U/.local/share/g4linux/session.log
	if wait_until 75 sh -c "[ \$(stat -c %s $log) -lt 100000 ]"; then ok "a session log past 4 MB is cut back"; else bad "the log wasn't cut back ($(stat -c %s $log) bytes)"; fi
	check "what came before is in session.log.old" sh -c "[ \$(stat -c %s $log.old) -gt 4000000 ]"
	check "the log says so" grep -q "what came before is in session.log.old" $log
	check "both are the account's" test "$(stat -c %U $log $log.old | sort -u)" = $U
	logout_ok
	finish
}

t_keychain() {
	local kd=/usr/libexec/g4-keychaind home=/home/$U/.local/share/g4linux
	local klog=$home/keychain.log kp
	if [ ! -x $B/g4-keychaind ]; then bad "g4-keychaind isn't built (vm.sh build)"; return; fi
	if [ -e $kd ]; then bad "$kd is there already: left alone"; return; fi
	install -m 755 $B/g4-keychaind $kd
	rm -f $home/keychain.db $home/keychain.log
	write_conf
	start_dm
	if ! wait_until 40 greeter_up; then bad "the login window didn't appear"; rm -f $kd; tidy; return; fi
	if ! login_ok; then bad "the session didn't start"; rm -f $kd; tidy; return; fi
	wait_until 20 grep -q "ready (unlocked)" $klog
	kp=$(pgrep -u $U -x g4-keychaind)
	check "the keychain service runs as the account" test -n "$kp" -a "$(stat -c %U /proc/$kp 2>/dev/null)" = $U
	check "it made the keychain with the login password, unlocked" sh -c "grep -q 'a new keychain' $klog && grep -q 'ready (unlocked)' $klog"
	check "the password isn't in its arguments" sh -c "! tr '\\0' ' ' < /proc/$kp/cmdline | grep -qF -- '$PASS'"
	check "nor in its environment" sh -c "! grep -qaF -- '$PASS' /proc/$kp/environ"
	check "its standard input is no longer the pipe" sh -c "readlink /proc/$kp/fd/0 | grep -q /dev/null"
	check "the account's other programs can't read its memory (not dumpable)" \
		sh -c "! runuser -u $U -- cat /proc/$kp/environ > /dev/null 2>&1"
	check "the account's programs find it unlocked" \
		test "$(runuser -u $U -- env XDG_RUNTIME_DIR=/run/user/$UID_T $B/g4-keychain status 2>&1)" = unlocked
	check "its file is the account's, 0600" test "$(stat -c '%U %a' $home/keychain.db)" = "$U 600"
	logout_ok
	check "the service went at logout, its keys forgotten" sh -c "! pgrep -u $U -x g4-keychaind > /dev/null && grep -q 'keys forgotten' $klog"
	if login_ok; then
		wait_until 20 grep -q "unlocked at login" $klog
		check "the next login: the same keychain, unlocked with the password" grep -q "unlocked at login" $klog
		logout_ok
	else
		bad "the second session didn't start"
	fi
	check "the password is in no log" sh -c "! grep -qF -- '$PASS' $O/dm.log $O/dm.out $klog /home/$U/.local/share/g4linux/session.log"
	finish
	rm -f $kd
}

# The Setup Assistant's hand-over (/run/g4-setup-handoff): the new account's first session at
# once, with its password checked by PAM and the keychain's pipe as at any login; once only.
handoff_write() {   # handoff_write PASSWORD [MODE]: the FIFO, and its writer waiting, as the assistant leaves them
	rm -f /run/g4-setup-handoff
	mkfifo -m "${2:-600}" /run/g4-setup-handoff
	local n=${#U} p=${#1}
	( printf "\\$(printf %o $n)%s\\$(printf %o $p)%s\\000" "$U" "$1" > /run/g4-setup-handoff ) 2>/dev/null &
	HW=$!
}
t_handoff() {
	write_conf
	handoff_write "$PASS"
	start_dm
	if wait_until 40 test -e $O/started-$U; then ok "the hand-over: the account's session at once"; else bad "no session from the hand-over"; fi
	check "...with no login window" test -z "$(greeter_procs)"
	check "...as the account" session_has "uid=$UID_T($U)"
	check "...said in the log" in_log "the Setup Assistant hands over to $U's first session"
	check "the hand-over is gone once read" test ! -e /run/g4-setup-handoff
	check "its writer has finished" sh -c "! kill -0 $HW 2>/dev/null"
	logout_ok
	sleep 2
	check "after logout, the login window (the hand-over is once only)" sh -c "[ ! -e $O/started-$U ] && [ -n \"\$(pgrep -u g4-greeter)\" ]"
	check "the password is in no log" sh -c "! grep -qF -- '$PASS' $O/dm.log $O/dm.out"
	finish

	write_conf
	handoff_write "not-the-password"
	start_dm
	if wait_until 40 greeter_up; then ok "a wrong password in the hand-over: the login window instead"; else bad "no login window"; fi
	check "...and nobody logged in" test ! -e $O/started-$U
	check "...said in the log" in_log "the hand-over's login didn't go through"
	check "...and the hand-over is gone" test ! -e /run/g4-setup-handoff
	kill $HW 2>/dev/null
	finish

	write_conf
	handoff_write "$PASS" 666
	start_dm
	if wait_until 40 greeter_up; then ok "a hand-over others could open (0666): ignored, the login window"; else bad "no login window"; fi
	check "...nobody logged in" test ! -e $O/started-$U
	check "...said in the log" in_log "isn't root's alone: ignored"
	check "...and it's removed" test ! -e /run/g4-setup-handoff
	kill $HW 2>/dev/null
	finish

	write_conf
	rm -f /run/g4-setup-handoff; mkfifo -m 600 /run/g4-setup-handoff
	start_dm
	if wait_until 40 greeter_up; then ok "a hand-over nobody writes: the login window within seconds"; else bad "no login window"; fi
	check "...and it's removed" test ! -e /run/g4-setup-handoff
	finish
}

# An X server whose reset at a login takes 45 s of work (xkbcomp's on the emulated G4): waited
# for while it works, rather than given up on at 30 s with the login lost (2026-12-19: every
# login on the emulated installed disk went back to the login window).
t_slow_reset() {
	write_conf "autologin=$U" "x-server=$B/slow-reset-x.py"
	start_dm
	if wait_until 120 test -e $O/started-$U; then ok "logged in, after a 45-second reset"; else bad "no login after a slow reset"; fi
	check "...said it waited while the server worked" in_log "isn't back from its reset after 30 seconds but is still working: waiting"
	check "...and never gave up on it" not in_log "didn't come back from its reset"
	finish
}

# ---- Running them ----

all="cycle wrong faillock refused basic autologin live greeter-kill give-up x-kill dm-kill sigterm bad-greeter xhost power users daemon logcap keychain handoff slow-reset"
[ "$(id -u)" = 0 ] || { echo "tests.sh: run as root (vm.sh test)"; exit 2; }
[ -x $B/g4-dm ] || { echo "tests.sh: build first (vm.sh build)"; exit 2; }
for name in ${@:-$all}; do
	cur=$name
	echo "== $name${XORG:+ (Xorg, vt7)}"
	tidy
	"t_${name//-/_}"
	cp $O/dm.log "$SHOTS/log-$name${XORG:+-xorg}.txt" 2>/dev/null
done
echo
echo "$pass passed, $fail failed"
for f in "${failed[@]}"; do echo "  FAILED $f"; done
[ "$fail" = 0 ]
