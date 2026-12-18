#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Today's checks, on the tests' headless screen (scripts/tests/today-app.sh), with a
# stand-in for MET Norway (today-weather-server.py) so nothing goes out to the internet:
# closing on Escape and on a click outside; the forecast asked for only while it's open,
# and at most every 30 minutes; ticking a reminder; Do Not Disturb and Night Shift's
# files; Edit; the Notifications tab; a standalone g4-today quitting once it's closed; and
# what the daemon costs while it's hidden.
#   scripts/tests/today-checks.sh [--no-build]
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/today-app.sh
T=/tmp/g4today
H=$T/home
PORT=8765
pass=0
fail=0
check() { if eval "$2"; then echo "PASS  $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
visible() { $S x xdotool search --onlyvisible --name '^Today$' > /dev/null 2>&1; }
requests() { if [ -f $T/met.log ]; then wc -l < $T/met.log; else echo 0; fi; }
click() { $S x xdotool mousemove "$1" "$2" click 1; sleep "${3:-.8}"; }

$S stop > /dev/null 2>&1
[ "${1:-}" = --no-build ] || $S build | head -2
$S data > /dev/null
printf '[Today]\nwidgets=reminders;calendar;weather;clock\n' > $H/.config/g4linux/today.ini
rm -f $T/met.log
setsid python3 $REPO/scripts/tests/today-weather-server.py - $PORT $T/met.log > $T/met-server.log 2>&1 < /dev/null &
echo $! > $T/met.pid
export G4_TODAY_WEATHER_URL=http://127.0.0.1:$PORT/weatherapi/locationforecast/2.0/compact
export G_MESSAGES_DEBUG=g4-today G4_TODAY_TIMING=1
$S start --daemon > /dev/null
sleep 3

check "the daemon starts with the panel hidden" '! visible'
check "nothing is asked of the forecast while it's closed" '[ "$(requests)" -eq 0 ]'
$S today --show; sleep 2
check "--show opens it" 'visible'
check "opening it asks for the forecast, once" '[ "$(requests)" -eq 1 ]'
check "...with the generic User-Agent" 'grep -q "ua=G4LinuxToday/1.0 (https://g4linux.com) ims" $T/met.log'
check "today's events come from Calendar's helper" 'grep -q "[0-9] events today, from Calendar.s helper" $T/today.log'
$S x xdotool key Escape; sleep 1
check "Escape closes it" '! visible'
$S today --toggle; sleep 1.5
check "--toggle opens it" 'visible'
check "the forecast is kept: not asked again within 30 minutes" '[ "$(requests)" -eq 1 ]'
click 300 300
check "a click outside closes it" '! visible'

# Half an hour on: asked again, with If-Modified-Since, and MET's 304 taken.
sed -i "s/^fetched=.*/fetched=$(($(date +%s) - 31 * 60))/" $H/.cache/g4linux/weather.ini
$S today --toggle; sleep 2
check "31 minutes later, it asks again" '[ "$(requests)" -eq 2 ]'
check "...with If-Modified-Since, and takes the 304" 'tail -1 $T/met.log | grep -q "ims=[A-Z]" && grep -q "the forecast: 304" $T/today.log'

# A reminder's ring (the list's orange): tick the first.
$S x $T/build/vmshot $T/probe.png > /dev/null
read -r RX RY < <(python3 - $T/probe.png <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
W, H = im.size
px = im.load()
pts = [(x, y) for y in range(24, H - 64) for x in range(W - 340, W)
       if px[x, y][0] > 225 and 110 < px[x, y][1] < 185 and px[x, y][2] < 90]
if pts:
    top = min(y for _, y in pts)
    row = [(x, y) for x, y in pts if y < top + 18]
    print((min(x for x, _ in row) + max(x for x, _ in row)) // 2, (min(y for _, y in row) + max(y for _, y in row)) // 2)
else:
    print(0, 0)
PY
)
R=$H/.local/share/g4linux/reminders/list-reminders
click "$RX" "$RY" 1
done_one=$(grep -l "^STATUS:COMPLETED" $R/r1.ics $R/r2.ics $R/r3.ics 2> /dev/null)
check "ticking a reminder's ring completes it (ring at $RX,$RY: $(basename "${done_one:-none}"))" \
	'[ "$(echo "$done_one" | grep -c .)" -eq 1 ] && grep -q "^COMPLETED:" $done_one && grep -q "^PERCENT-COMPLETE:100" $done_one'
check "...and the panel stays open" 'visible'

# The switches (Night Shift's, then Do Not Disturb's, at the top right).
D=$H/.config/g4linux
click 964 137
v=$(cat $D/do-not-disturb 2> /dev/null || echo 0)
check "Do Not Disturb on: until 6 am ($(date -d @$v '+%a %H:%M' 2> /dev/null))" '[ "$v" -gt "$(date +%s)" ] && [ "$(date -d @$v +%H:%M)" = 06:00 ]'
click 964 137
check "Do Not Disturb off: its file goes" '[ ! -e $D/do-not-disturb ]'
click 964 96
check "Night Shift on: mode=on, its other settings kept" 'grep -q "^mode=on" $D/displays && grep -q "^warmth=50" $D/displays && grep -q "^from=21:00" $D/displays'
click 964 96
check "Night Shift off: mode=off" 'grep -q "^mode=off" $D/displays'

# Edit: the widgets' list, then Done saves.
click 853 682 1
$S shot today-edit > /dev/null
check "Edit shows the widgets' list" 'visible'
# The forecast's place: its list opens and closes (Escape), and the panel has the
# keyboard and pointer again after.
click 853 298 1
$S x xdotool key Escape; sleep .8
check "after a list in Edit closes, the panel is still open" 'visible'
$S x xdotool key Escape; sleep 1
check "...and Escape closes the panel again" '! visible'
$S today --show; sleep 1.5
click 853 682 1
click 853 682 1
check "Done saves the settings" 'grep -q "^widgets=reminders;calendar;weather;clock;" $D/today.ini'

# The Notifications tab.
$S today --notifications; sleep 1.5
$S shot today-notifications > /dev/null
check "--notifications shows the history" 'visible'
$S today --hide; sleep 1
check "--hide closes it" '! visible'

# Hidden: what it costs.
P=$(pgrep -f "$T/build/apps/today/g4-today --daemon")
sleep 2
n0=$(requests)
read -r u1 s1 < <(awk '{print $14, $15}' /proc/$P/stat)
c1=$(awk '/voluntary_ctxt_switches/ {n += $2} END {print n}' /proc/$P/status)
sleep 30
read -r u2 s2 < <(awk '{print $14, $15}' /proc/$P/stat)
c2=$(awk '/voluntary_ctxt_switches/ {n += $2} END {print n}' /proc/$P/status)
check "hidden for 30 s: no processor time ($(((u2 + s2) - (u1 + s1))) ticks), no wake-ups ($((c2 - c1)))" \
	'[ $(((u2 + s2) - (u1 + s1))) -eq 0 ] && [ $((c2 - c1)) -eq 0 ]'
check "...and nothing asked of the forecast" '[ "$(requests)" -eq "$n0" ]'
echo "      memory: PSS $(awk '/^Pss:/ {print $2}' /proc/$P/smaps_rollup) kB, private $(awk '/^Private/ {n += $2} END {print n}' /proc/$P/smaps_rollup) kB"
echo "      $(grep -a -E 'drawn|slid' $T/today.log | tail -4 | tr '\n' ';')"

# A standalone g4-today (no daemon, and no Calendar helper): opens, and quits once
# it's closed.
pkill -f "$T/build/apps/today/g4-today --daemon"; pkill -f "$T/build/apps/calendar/g4-calendar --daemon"; sleep .5
setsid $S today --show > $T/standalone.log 2>&1 < /dev/null &
SP=$!
sleep 2.5
check "standalone: --show opens it" 'visible'
check "standalone, no Calendar helper: the events from g4-calendar --list" 'grep -q "[0-9] events today, from g4-calendar --list" $T/standalone.log'
$S x xdotool key Escape; sleep 1.5
check "standalone: quits once it's closed" '! kill -0 $SP 2> /dev/null'
# Opened from the menu bar before the session's --daemon started: that --daemon returns at
# once, and the open one stays, as the daemon.
setsid $S today --show > $T/standalone.log 2>&1 < /dev/null &
SP=$!
sleep 2.5
timeout 5 $S today --daemon
check "a --daemon started while one is open returns at once" '[ $? -eq 0 ]'
$S x xdotool key Escape; sleep 1.5
check "...and the open one stays running after it closes" 'kill -0 $SP 2> /dev/null'
$S today --toggle; sleep 1.5
check "...and opens again when asked" 'visible'
$S today --hide; sleep 1
kill $SP 2> /dev/null

kill "$(cat $T/met.pid)" 2> /dev/null
echo "$pass passed, $fail failed"
