#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Calendar's alerts (g4-calendar --daemon) with a stand-in notification service
# (fake-notifications.py), on a bus and in a home of their own: an alert due in a
# moment, one missed while the Mac was off, one too old to give, a repeating event's,
# a reminder's (Reminders' alerts, linked into the same helper), Snooze and Show.
# Run in the VM after calendar-app.sh build:  bin/forge run scripts/tests/calendar-alerts.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
G=${G4CAL_BIN:-/tmp/g4cal/build/apps/calendar/g4-calendar}
T=/tmp/g4cal-alerts
rm -rf $T && mkdir -p $T/home $T/stub $T/runtime && chmod 700 $T/runtime
export HOME=$T/home XDG_DATA_HOME=$T/home/.local/share XDG_CONFIG_HOME=$T/home/.config XDG_CACHE_HOME=$T/home/.cache
export XDG_STATE_HOME=$T/home/.local/state XDG_RUNTIME_DIR=$T/runtime TZ=Pacific/Auckland LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8
export G4_CALENDAR_SNOOZE_SECONDS=8 PATH=$T/stub:$PATH
pass=0 fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass + 1)); else echo "FAIL $1"; fail=$((fail + 1)); fi; }
# "Show" runs g4-calendar --show: a stand-in notes what it was asked.
printf '#!/bin/sh\necho "$@" >> %s/shown\n' $T > $T/stub/g4-calendar && chmod +x $T/stub/g4-calendar

utc() { date -u -d "@$1" +%Y%m%dT%H%M%SZ; }
now=$(date +%s)
C=$XDG_DATA_HOME/g4linux/calendars/local-test
mkdir -p $C && echo Home > $C/displayname
ev() {  # uid summary start end trigger [rrule]
	printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:%s\r\n%sBEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:Reminder\r\nTRIGGER:%s\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' \
		"$1" "$(utc $3)" "$(utc $4)" "$2" "${6:+RRULE:$6$'\r\n'}" "$5" > $C/$1.ics
}
ev soon "Soon meeting" $((now + 900 + 25)) $((now + 4500)) -PT15M
ev missed "Missed while off" $((now + 600)) $((now + 4200)) -PT20M
ev old "Long over" $((now - 10800)) $((now - 7200)) -PT15M
ev daily "Daily check-in" $((now - 86400 * 3 + 300 + 20)) $((now - 86400 * 3 + 1200)) -PT5M "FREQ=DAILY;COUNT=10"
# A reminder, due in a moment (Reminders' own folder).
R=$XDG_DATA_HOME/g4linux/reminders/test-list
mkdir -p $R && echo Reminders > $R/displayname
printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VTODO\r\nUID:todo-1\r\nDTSTAMP:20261201T000000Z\r\nSUMMARY:Buy milk\r\nDUE:%s\r\nEND:VTODO\r\nEND:VCALENDAR\r\n' "$(utc $((now + 35)))" > $R/todo-1.ics
# The helper last looked an hour ago (the Mac was off since).
mkdir -p $XDG_STATE_HOME/g4linux && printf '[Alerts]\nlast-look=%s\n' $((now - 3600)) > $XDG_STATE_HOME/g4linux/calendar-alerts.ini

dbus-daemon --session --fork --print-address=3 --print-pid=4 3>$T/bus 4>$T/bus.pid
export DBUS_SESSION_BUS_ADDRESS=$(cat $T/bus)
echo snooze > $T/press
python3 $REPO/scripts/tests/fake-notifications.py $T/notes.log $T/press > $T/fake.log 2>&1 &
sleep 1
$G --daemon > $T/daemon.log 2>&1 &
sleep 4
ok "a missed alert is given when the helper starts" 'grep -q "Missed while off" $T/notes.log'
ok "Show and Snooze are offered" 'grep "Missed while off" $T/notes.log | head -1 | grep -q "\"snooze\", \"Snooze\""'
ok "one long over isn't given" '! grep -q "Long over" $T/notes.log'
sleep 12
ok "snoozed, it comes again" '[ "$(grep -c "Missed while off" $T/notes.log)" -ge 2 ]'
echo default > $T/press
sleep 40
ok "an alert due now is given on time" 'grep -q "Soon meeting" $T/notes.log'
ok "a repeating event's alert" 'grep -q "Daily check-in" $T/notes.log'
ok "a reminder's alert, from the same helper" 'grep -q "Buy milk" $T/notes.log'
sleep 2
ok "Show opens Calendar at the event" 'grep -q -- "--show" $T/shown 2>/dev/null'
ok "only one helper runs at a time" '$G --daemon; [ $? = 0 ]'
ok "each alert given once" '[ "$(grep -c "Soon meeting" $T/notes.log)" = 1 ]'
# Started again: nothing said twice.
kill $(pgrep -f "^$G --daemon") 2>/dev/null; sleep 1
n=$(wc -l < $T/notes.log)
$G --daemon > $T/daemon2.log 2>&1 & sleep 5
ok "started again, nothing is said twice" '[ "$(wc -l < $T/notes.log)" = "$n" ]'
kill $(pgrep -f "^$G --daemon") $(pgrep -f "fake-notifications.py $T") 2>/dev/null
kill $(cat $T/bus.pid) 2>/dev/null
echo "--- notifications:"; cut -c1-150 $T/notes.log
echo "alert tests: $pass passed, $fail failed"
