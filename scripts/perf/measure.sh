#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# measure.sh: G4 Linux 27's performance pass (docs/plan-27.md, section 4). On the Mac, in
# its desktop: each program's start-up (warm and cold), memory and idle cost; the parts
# that always run; and the whole desktop. Writes a table to docs/perf-27.md (or --out).
#
#   measure.sh [--only NAME,NAME] [--apps FILE] [--no-cold] [--no-desktop] [--no-apps]
#              [--idle SECONDS] [--desktop SECONDS] [--out FILE] [--cold-from LOG,LOG]
#
# --cold-from takes the cold starts an earlier run logged (its stderr), so a second run
# doesn't drop the page cache again for programs already measured cold.
#
# Run it as the desktop's user, or as root (a help session): then the programs are
# started as the user who is logged in, in their desktop, and the page cache can be
# dropped for the cold starts (as the user, sudo -n is tried, else no cold starts).
#
#   Start-up   from starting the program to its first window mapped and drawn (warm:
#              the median of three starts; cold: one): X's
#              Damage extension reports its drawing, and "drawn" is the last drawing
#              before 300 ms with none (perfwin). Cold: after the page cache is dropped
#              (echo 3 > /proc/sys/vm/drop_caches), once for each program.
#   Memory     PSS (/proc/PID/smaps_rollup: shared pages split fairly), 2 s after the
#              window is drawn, and after the idle minute.
#   Idle       processor time over IDLE seconds (60) with nothing happening, from
#              /proc/PID/stat (G4 Linux's kernel keeps no schedstat), and wake-ups a
#              second: the times its threads went to sleep and were woken
#              (voluntary_ctxt_switches).
#   Closing    as its close button does (WM_DELETE_WINDOW); a program that hasn't
#              quit 15 s later is sent SIGTERM. Windows that were open before are
#              never touched, nor are the always-running parts restarted.
#
# It costs next to nothing itself: it reads /proc only at the start and end of each
# measurement, sleeps between, and perfwin waits on X without polling.
#
# perfwin (perfwin.c) goes beside this script: make -C scripts/perf, or built in the
# forge's build root and copied over with apps.list and this script (a help session:
# node scripts/g4-remote.mjs put ..., then run it in the background with setsid -f, as
# it takes about two minutes for each program).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
APPS=$HERE/apps.list
OUT=$HERE/../../docs/perf-27.md
IDLE=60
DESKTOP=120
COLD=1
DO_APPS=1
DO_DESKTOP=1
ONLY=""
COLD_FROM=""
while [ $# -gt 0 ]; do
	case "$1" in
	--only) ONLY=$2; shift ;;
	--apps) APPS=$2; shift ;;
	--no-cold) COLD=0 ;;
	--no-apps) DO_APPS=0 ;;
	--no-desktop) DO_DESKTOP=0 ;;
	--idle) IDLE=$2; shift ;;
	--desktop) DESKTOP=$2; shift ;;
	--out) OUT=$2; shift ;;
	--cold-from) COLD_FROM="$COLD_FROM $(echo "$2" | tr ',' ' ')"; shift ;;
	*) sed -n '3,13p' "$0"; exit 2 ;;
	esac
	shift
done
PERFWIN=$HERE/perfwin
[ -x "$PERFWIN" ] || PERFWIN=$(command -v perfwin) || { echo "measure.sh: perfwin isn't built (make -C $HERE)" >&2; exit 1; }
say() { echo "measure: $*" >&2; }

# ---- Whose desktop, and how to run things in it ----
SP=$(pgrep -x g4-shell | head -n 1)
if [ "$(id -u)" = 0 ]; then
	[ -n "$SP" ] || { echo "measure.sh: no desktop (g4-shell) is running" >&2; exit 1; }
	U=$(stat -c %U /proc/$SP)
	E=$(tr '\0' '\n' < /proc/$SP/environ | grep -E '^(DISPLAY|XAUTHORITY|HOME|USER|LOGNAME|XDG_RUNTIME_DIR|DBUS_SESSION_BUS_ADDRESS|LANG)=' | tr '\n' ' ')
	asuser() { runuser -u "$U" -- env -i $E PATH=/usr/bin:/usr/sbin:/bin "$@"; }
	drop() { sync; echo 3 > /proc/sys/vm/drop_caches; }
else
	U=$(id -un)
	asuser() { "$@"; }
	if sudo -n true 2>/dev/null; then
		drop() { sync; sudo -n sh -c 'echo 3 > /proc/sys/vm/drop_caches'; }
	else
		COLD=0
		say "cold starts need root (or sudo without a password): measuring warm starts only"
	fi
fi

# ---- The screen must be on and unlocked: under the lock screen (or with the display
# asleep) windows are hidden, their drawing is clipped to nothing, X reports no damage,
# and nothing is drawn as it would be: start-up and idle would both be wrong. ----
screen_check() {
	rt=$(asuser sh -c 'echo ${XDG_RUNTIME_DIR:-/run/user/$(id -u)}')
	if ls "$rt"/g4-lock/locked* > /dev/null 2>&1; then
		echo "measure.sh: the screen is locked: unlock it first (windows under the lock screen aren't drawn)" >&2
		return 1
	fi
	if asuser xset q 2> /dev/null | grep -q "Monitor is Off"; then
		echo "measure.sh: the display is asleep: wake it first" >&2
		return 1
	fi
	return 0
}
screen_check || exit 1

# ---- Reading /proc ----
uptime_s() { cut -d' ' -f1 /proc/uptime; }
pss_kb() {      # PIDS: their PSS added up, in kB ("-": not permitted)
	t=0
	for p in "$@"; do
		v=$(awk '/^Pss:/ {print $2}' /proc/$p/smaps_rollup 2>/dev/null)
		[ -n "$v" ] || { echo -; return; }
		t=$((t + v))
	done
	echo $t
}
# Processor time: each process's own count (/proc/PID/stat, utime + stime), which keeps
# the time of threads that have ended (GLib's workers come and go), in clock ticks (the
# kernel adds them up exactly; 10 ms is enough against a 0.05% target over a minute).
# Wake-ups: the times its threads went to sleep and were woken (voluntary_ctxt_switches).
HZ=$(getconf CLK_TCK 2>/dev/null || echo 100)
sched() {       # PIDS: "ns wake-ups", added up
	[ $# -gt 0 ] || { echo "0 0"; return; }
	files=""
	for p in "$@"; do files="$files /proc/$p/stat /proc/$p/task/*/status"; done
	# Through cat, as a thread may end between here and the reading (some awks stop at a
	# file that has gone); the lines say which file they came from.
	cat $files 2>/dev/null | awk -v hz=$HZ '
		$1 == "voluntary_ctxt_switches:" { w += $2; next }
		/\) [A-Z] / { sub(/.*\) /, ""); ns += ($12 + $13) * 1e9 / hz }
		END { printf "%.0f %d\n", ns, w }'
}

# "cpu% wakeups/s" between two sched readings over SECONDS
rate() { echo "$1 $2 $3 $4 $5" | awk '{d = $5; c = ($3 - $1) / (d * 1e7); w = ($4 - $2) / d; printf "%.2f %.1f\n", (c > 0 ? c : 0), (w > 0 ? w : 0)}'; }
le() { awk -v a="$1" -v b="$2" 'BEGIN {exit !(a + 0 <= b + 0)}'; }
mb() { [ "$1" = - ] && echo – || awk -v k="$1" 'BEGIN {printf "%.1f MB", k / 1024}'; }
secs() { [ "$1" = - ] && echo – || awk -v s="$1" 'BEGIN {printf "%.2f s", s}'; }

TMP=$(mktemp -d /tmp/g4-perf.XXXXXX)
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$(dirname "$OUT")"

# ---- The always-running parts, and the whole desktop ----
desktop_part() {        # NAME|x (a name) or f (a command line)|PATTERN
	echo "the window manager|x|g4-wm
the menu bar and Dock, with notifications|x|g4-shell
the compositor|x|g4-compositor
the settings daemon|x|g4-settingsd
the files daemon|f|^g4-files --daemon
the reminders daemon|f|^g4-reminders --daemon
the lock screen|x|g4-lock
the polkit agent|x|g4-polkit-agent"
}

measure_desktop() {
	say "the always-running parts and the whole desktop, over $DESKTOP s"
	: > "$TMP/parts"
	desktop_part | while IFS='|' read -r name kind pat; do
		pids=$(pgrep -u "$U" -$kind "$pat" | tr '\n' ' ')
		echo "$name|$pids|$(sched $pids)" >> "$TMP/parts"
	done
	xpid=$(pgrep -x -d ' ' 'X|Xorg' | cut -d' ' -f1)
	x0=$(sched $xpid)
	c0=$(awk '/^cpu / {print $2+$3+$4+$5+$6+$7+$8+$9, $5+$6}' /proc/stat)
	t0=$(uptime_s)
	sleep "$DESKTOP"
	t1=$(uptime_s)
	c1=$(awk '/^cpu / {print $2+$3+$4+$5+$6+$7+$8+$9, $5+$6}' /proc/stat)
	x1=$(sched $xpid)
	d=$(awk -v a="$t0" -v b="$t1" 'BEGIN {print b - a}')
	used=$(awk '/^MemTotal/ {t = $2} /^MemAvailable/ {a = $2} END {print t - a}' /proc/meminfo)
	busy=$(echo "$c0 $c1" | awk '{dt = $3 - $1; di = $4 - $2; printf "%.2f", dt ? 100 * (dt - di) / dt : 0}')
	: > "$TMP/parts.md"
	together=0
	while IFS='|' read -r name pids s0; do
		if [ -z "$pids" ]; then
			echo "| $name | not running | – | – | – | – | – |" >> "$TMP/parts.md"
			continue
		fi
		s1=$(sched $pids)
		set -- $(rate $s0 $s1 "$d")
		cpu=$1 wake=$2
		together=$(awk -v a="$together" -v b="$cpu" 'BEGIN {print a + b}')
		pss=$(pss_kb $pids)
		limit=15360
		case "$name" in "the menu bar"*) limit=51200 ;; esac
		res=pass
		[ "$pss" = - ] || le "$pss" $limit || res="over: memory"
		progs=$(for p in $pids; do cat /proc/$p/comm 2>/dev/null; done | sort -u | tr '\n' ' ')
		echo "| $name | $progs($(echo $pids | wc -w)) | $(mb "$pss") | $cpu% | $wake | ≤ $(mb $limit) | $res |" >> "$TMP/parts.md"
	done < "$TMP/parts"
	if [ -n "$xpid" ]; then
		set -- $(rate $x0 $x1 "$d")
		echo "| the X server (for reference) | $(cat /proc/$xpid/comm) | $(mb "$(pss_kb $xpid)") | $1% | $2 | – | – |" >> "$TMP/parts.md"
	fi
	tres=pass
	le "$together" 1 || tres=over
	echo "| **together** | | | **$together%** | | under 1% | $tres |" >> "$TMP/parts.md"
	over=""
	le "$used" 204800 || over="$over, memory"
	le "$busy" 1 || over="$over, processor"
	dres=pass
	[ -n "$over" ] && dres="over: ${over#, }"
	open=$(ps -u "$U" -o comm= | grep -E '^g4-' | grep -v -E '^g4-(wm|shell|compositor|settingsd|lock|polkit-ag|session)' | sort | uniq -c | awk '{printf "%s%s%s", sep, $2, ($1 > 1 ? " ×" $1 : ""); sep = ", "}')
	echo "| $(mb "$used") | $busy% | ${open:-nothing} | ≤ 200 MB, under 1% | $dres |" > "$TMP/desktop.md"
}

# ---- Each program ----
comm_of() { basename "$1" | cut -c1-15; }         # the kernel's name for a program
running() { pgrep -u "$U" -x "$(comm_of "$1")" > /dev/null; }

# Starts COMMAND (with ENV), prints perfwin's line(s) into $TMP/win.
launch() {
	envs=$1; shift
	asuser env $envs "$PERFWIN" start --timeout 40 -- "$@" > "$TMP/win" 2> "$TMP/win.err"
}

# Closes the windows of the last launch; waits for a program we started to quit.
close_launch() {
	read -r pid win mapped drawn owner first < "$TMP/win"
	wins=$(awk 'NR == 1 && $2 != "0" {print $2} /^also / {print $2}' "$TMP/win" | tr '\n' ' ')
	if [ "$mode" = term ]; then
		[ "$owner" = "$pid" ] && kill -TERM "$pid" 2>/dev/null
	elif [ -n "$wins" ]; then
		# Every window of the program, its dialogs and sheets first (a window with a
		# sheet up won't close: Mail's "Add Account" with no account), then any listed
		# that it didn't find.
		[ "$owner" = "$pid" ] && asuser "$PERFWIN" close-pid "$pid" > /dev/null
		asuser "$PERFWIN" close $wins 2> /dev/null
	fi
	[ "$owner" = "$pid" ] || [ "$win" = 0 ] || return 0
	for i in $(seq 1 30); do
		kill -0 "$pid" 2>/dev/null || return 0
		sleep 0.5
	done
	say "  it hadn't quit 15 s after its window was closed: SIGTERM"
	kill -TERM "$pid" 2>/dev/null
	sleep 1
}

measure_app() {         # NAME CLASS MODE COMMAND...
	name=$1 class=$2 mode=$3
	shift 3
	prog=$1
	if ! command -v "$prog" > /dev/null; then
		say "$name: not installed"
		return
	fi
	# Programs that stay open a while after their last window (apps/*/linger.h) are told
	# not to, so each start is a fresh one and closing it quits it, as before.
	envs="G4_NO_LINGER=1"
	note=""
	# term:DIR: a program whose windows mustn't be closed (closing a sticky note deletes
	# it): it is quit with SIGTERM instead, and what its first run makes in ~/DIR (or
	# its "open at login" flag there) is put back as it was. If it is open, it is
	# measured in place, like single.
	keep=""
	case $mode in term:*) keep=${mode#term:}; mode=term ;; esac
	if running "$prog"; then
		[ "$mode" = term ] && mode=single
		case $mode in
		fresh) envs="$envs G4_$(basename "$prog" | sed 's/^g4-//' | tr 'a-z-' 'A-Z_')_NO_UNIQUE=1"; note="a second copy: one was open" ;;
		daemon) note="its window, from the running daemon" ;;
		single)
			# No second copy is possible: measured where it runs, as it is.
			say "$name: open already, measured in place"
			pids=$(pgrep -u "$U" -x "$(comm_of "$prog")" | tr '\n' ' ')
			s0=$(sched $pids); t0=$(uptime_s); sleep "$IDLE"; t1=$(uptime_s); s1=$(sched $pids)
			set -- $(rate $s0 $s1 "$(awk -v a="$t0" -v b="$t1" 'BEGIN {print b - a}')")
			pss=$(pss_kb $pids)
			echo "| $name | $class | – | – | $(mb "$pss") | $1% | $2 | open already: start-up not measured |" >> "$TMP/apps.md"
			return ;;
		esac
	fi
	if [ -n "$keep" ]; then
		home=$(asuser sh -c 'echo $HOME')
		keepdir=$home/$keep
		had_dir=0; had_flag=0
		[ -d "$keepdir" ] && had_dir=1
		[ -e "$keepdir/open" ] && had_flag=1
	fi
	cold=-
	earlier=""
	for log in $COLD_FROM; do
		v=$(grep -F "measure: $name: warm" "$log" 2>/dev/null | tail -n 1 | sed -n 's/.*, cold \([0-9.]*\) s,.*/\1/p')
		[ -n "$v" ] && earlier=$v
	done
	if [ -n "$earlier" ]; then
		cold=$earlier
		say "$name: cold start from an earlier run: $cold s"
		echo "| $name | cold | – | – | $(secs "$cold") (an earlier run) |" >> "$TMP/detail.md"
	elif [ $COLD = 1 ]; then
		say "$name: cold start"
		drop
		sleep 3
		launch "$envs" "$@"
		read -r pid win mapped drawn owner first < "$TMP/win"
		if [ "$win" != 0 ]; then
			cold=$drawn
			[ "$cold" = - ] && cold=$mapped
			echo "| $name | cold | $(secs "$mapped") | $(secs "$first") | $(secs "$drawn") |" >> "$TMP/detail.md"
		fi
		close_launch
		sleep 3
	fi
	# Warm: three starts, the median taken (one start on a G4 varies by half a second);
	# the third stays open for its memory and idle minute.
	say "$name: warm starts"
	starts=""
	for n in 1 2 3; do
		launch "$envs" "$@"
		read -r pid win mapped drawn owner first < "$TMP/win"
		if [ "$win" = 0 ]; then
			say "$name: no window came ($(cat "$TMP/win.err"))"
			kill -TERM "$pid" 2>/dev/null
			echo "| $name | $class | no window | $(secs "$cold") | – | – | – | no window within 40 s |" >> "$TMP/apps.md"
			return
		fi
		t=$drawn
		[ "$t" = - ] && t=$mapped
		starts="$starts $t"
		echo "| $name | warm $n | $(secs "$mapped") | $(secs "$first") | $(secs "$drawn") |" >> "$TMP/detail.md"
		if [ $n -lt 3 ]; then
			close_launch
			sleep 2
		fi
	done
	warm=$(echo $starts | tr ' ' '\n' | sort -n | sed -n 2p)
	sleep 2
	pss0=$(pss_kb "$owner")
	s0=$(sched "$owner"); t0=$(uptime_s)
	sleep "$IDLE"
	t1=$(uptime_s); s1=$(sched "$owner")
	pss1=$(pss_kb "$owner")
	set -- $(rate $s0 $s1 "$(awk -v a="$t0" -v b="$t1" 'BEGIN {print b - a}')")
	cpu=$1 wake=$2
	close_launch
	sleep 2
	if [ -n "$keep" ]; then
		if [ $had_dir = 0 ]; then
			rm -rf "$keepdir"
		elif [ $had_flag = 0 ]; then
			rm -f "$keepdir/open"
		fi
	fi
	# Against the targets.
	if [ "$class" = big ]; then tw=2 tc=4 tm=46080; else tw=1 tc=2 tm=20480; fi
	over=""
	le "$warm" $tw || over="$over, warm start"
	[ "$cold" = - ] || le "$cold" $tc || over="$over, cold start"
	worst=$pss1
	[ "$pss0" != - ] && [ "$pss1" != - ] && ! le "$pss0" "$pss1" && worst=$pss0
	[ "$worst" = - ] || le "$worst" $tm || over="$over, memory"
	le "$cpu" 0.04 || over="$over, idle processor"
	[ "$class" = small ] && ! le "$wake" 0.99 && over="$over, wake-ups"
	res=pass
	[ -n "$over" ] && res="over: ${over#, }"
	[ -n "$note" ] && res="$res ($note)"
	echo "| $name | $class | $(secs "$warm") | $(secs "$cold") | $(mb "$pss0") / $(mb "$pss1") | $cpu% | $wake | $res |" >> "$TMP/apps.md"
	say "$name: warm $warm s (of$starts), cold $cold s, PSS $pss0 / $pss1 kB, idle $cpu%, $wake wake-ups/s: $res"
}

# ---- The run ----
: > "$TMP/apps.md"
: > "$TMP/detail.md"
if [ $DO_DESKTOP = 1 ]; then
	measure_desktop
fi
if [ $DO_APPS = 1 ]; then
	grep -v -E '^\s*(#|$)' "$APPS" | while IFS='|' read -r name class mode cmd; do
		if [ -n "$ONLY" ] && ! echo ",$ONLY," | grep -q ",$name,"; then
			continue
		fi
		measure_app "$name" "$class" "$mode" $cmd < /dev/null
	done
fi

# ---- The table ----
times > "$TMP/times"           # this shell's processor time, and its finished children's (awk, perfwin...)
model=$({ tr -d '\0' < /proc/device-tree/model; } 2>/dev/null || uname -m)
mhz=$(awk -F: '/^clock/ {print $2; exit}' /proc/cpuinfo | tr -d ' ')
ram=$(awk '/^MemTotal/ {printf "%.0f MB", $2 / 1024}' /proc/meminfo)
ver=$(. /etc/os-release 2>/dev/null; echo "${PRETTY_NAME:-Linux}")
{
	echo "# G4 Linux 27: the performance pass"
	echo
	echo "Measured by scripts/perf/measure.sh on $(date '+%-d %B %Y, %H:%M'): $model, ${mhz:-?}, $ram, $ver, Linux $(uname -r)."
	echo "Targets: docs/plan-27.md, section 4. Start-up is from starting a program to its first window mapped and drawn, warm the median of three starts"
	echo "(X Damage: the last drawing before 300 ms without any); cold is after the page cache is dropped. Memory is PSS"
	echo "(smaps_rollup), 2 s after the window is drawn / after the idle minute. Idle is the processor over $IDLE s with"
	echo "nothing happening (processor time from /proc/PID/stat), and wake-ups a second (voluntary context switches)."
	echo "Idle shows as 0.00% when it is under 0.005%."
	echo
	if [ $DO_APPS = 1 ]; then
		echo "## Programs"
		echo
		echo "| Program | Class | Warm start | Cold start | PSS: start / after $IDLE s | Idle processor | Wake-ups/s | Result |"
		echo "|---|---|---|---|---|---|---|---|"
		cat "$TMP/apps.md"
		echo
		echo "Small: warm ≤ 1 s, cold ≤ 2 s, ≤ 20 MB, idle 0.0% and under 1 wake-up a second. Big: ≤ 2 s / 4 s, ≤ 45 MB, idle 0.0%."
		echo "A second copy's PSS is lower than a lone copy's: it shares its pages with the first."
		echo
		echo "### Where the start-up time goes"
		echo
		echo "From starting each program: its window mapped, first drawn into, and drawn for the last time before 300 ms without drawing."
		echo
		echo "| Program | Start | Mapped | First drawn | Drawn |"
		echo "|---|---|---|---|---|"
		cat "$TMP/detail.md"
		echo
	fi
	if [ $DO_DESKTOP = 1 ]; then
		echo "## Always running (measured in place over $DESKTOP s; not restarted)"
		echo
		echo "| Part | Processes | PSS | Idle processor | Wake-ups/s | Target | Result |"
		echo "|---|---|---|---|---|---|---|"
		cat "$TMP/parts.md"
		echo
		echo "## The whole desktop (over $DESKTOP s, with nothing being done)"
		echo
		echo "| Memory used (MemTotal − MemAvailable) | Processor busy | Programs open | Target | Result |"
		echo "|---|---|---|---|---|"
		cat "$TMP/desktop.md"
		echo
	fi
	echo "The measuring itself (this script, awk and perfwin) took $(tr '\n' ' ' < "$TMP/times" | awk '{t = 0; for (i = 1; i <= NF; i++) {split($i, a, "m"); t += a[1] * 60 + a[2]} printf "%.1f", t}') s of processor in all."
} > "$OUT"
say "written: $OUT"
