#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# CalDAV sync tests for Calendar against a local Radicale (scripts/tests/calendar-app.sh
# radicale), with the made-up test user alice only. Run in the VM after
# calendar-app.sh build:   bin/forge run scripts/tests/calendar-sync.sh [big [N]]
# ("big" sends N events (5000 if not given) up and down again. Radicale takes each one
# more slowly as a calendar grows: 5000 take it about 40 minutes.)
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/calendar-app.sh
T=/tmp/g4cal
CALS=$T/home/.local/share/g4linux/calendars
SRV=http://127.0.0.1:5232
AUTH=alice:wonderland-test
pass=0 fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass + 1)); else echo "FAIL $1"; fail=$((fail + 1)); fi; }
cal() { $S cal "$@"; }
put() { curl -s -u $AUTH -X PUT --data-binary @- "$SRV/alice/$1" -H "Content-Type: text/calendar" -o /dev/null -w "%{http_code}"; }
ev() {  # uid summary start(UTC) end(UTC)
	printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' "$1" "$3" "$4" "$2"
}
server_count() { curl -s -u $AUTH -X PROPFIND -H "Depth: 1" "$SRV/alice/$1/" | grep -o '<D:href>[^<]*\.ics</D:href>\|<href>[^<]*\.ics</href>' | wc -l; }
acct_dir() { grep -l "href=.*$1" $CALS/*/.g4sync.ini 2>/dev/null | head -1 | xargs -r dirname; }

$S home > /dev/null
$S radicale-stop > /dev/null 2>&1; rm -rf $T/radicale; $S radicale > /dev/null
curl -s -u $AUTH -X MKCALENDAR "$SRV/alice/work/" -H "Content-Type: application/xml" --data \
	'<?xml version="1.0"?><c:mkcalendar xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav" xmlns:ic="http://apple.com/ns/ical/"><d:set><d:prop><d:displayname>Work (server)</d:displayname><ic:calendar-color>#ff9500</ic:calendar-color></d:prop></d:set></c:mkcalendar>' -o /dev/null
ok "put an event as another device would" '[ "$(ev phone-1 "Made on the phone" 20261218T010000Z 20261218T020000Z | put work/phone-1.ics)" = 201 ]'

# Wrong password first.
echo not-the-password | cal --add-account $SRV/ alice "Test Server" > /dev/null
out=$(cal --sync 2>&1)
ok "a wrong password is reported" 'echo "$out" | grep -q "turned down the user name or password"'
rm -f $T/home/.config/g4linux/accounts.ini $T/home/.config/g4linux/account-passwords

echo wonderland-test | cal --add-account $SRV/ alice "Test Server" > /dev/null
ok "the password file is the owner's alone" '[ "$(stat -c %a $T/home/.config/g4linux/account-passwords)" = 600 ]'
ok "no password in accounts.ini" '! grep -q wonderland $T/home/.config/g4linux/accounts.ini'
cal --sync > /dev/null
D=$(acct_dir /alice/work/)
ok "the server's calendar came down" '[ -n "$D" ] && [ "$(cat $D/displayname)" = "Work (server)" ] && [ "$(cat $D/color)" = "#ff9500" ]'
ok "its event too" 'cal --list 2026-12-18 | grep -q "Made on the phone"'

# Made here: sent up.
python3 $REPO/scripts/tests/calendar-data.py dst $T/dst.ics
cal --import $T/dst.ics --calendar "Work (server)" > /dev/null
cal --sync > /dev/null
ok "events made here are sent" '[ "$(server_count work)" = 8 ]'
ok "repeats survive the round trip" 'curl -s -u $AUTH $SRV/alice/work/dst-weekly.ics | grep -q "RRULE:FREQ=WEEKLY;COUNT=6"'

# Changed there: fetched.
ev phone-1 "Renamed on the phone" 20261218T010000Z 20261218T020000Z | put work/phone-1.ics > /dev/null
cal --sync > /dev/null
ok "a change on the server is fetched" 'cal --list 2026-12-18 | grep -q "Renamed on the phone"'

# Changed here: sent.
f=$(grep -l "UID:utc" $D/*.ics)
sed -i 's/SUMMARY:Server window/SUMMARY:Server window (moved here)/' $f
cal --sync > /dev/null
ok "a change here is sent" 'curl -s -u $AUTH $SRV/alice/work/utc.ics | grep -q "moved here"'

# Deleted here, and there.
rm -f $(grep -l "UID:anzac" $D/*.ics)
cal --sync > /dev/null
ok "deleted here, deleted there" '[ "$(curl -s -u $AUTH -o /dev/null -w %{http_code} $SRV/alice/work/anzac.ics)" = 404 ]'
curl -s -u $AUTH -X DELETE $SRV/alice/work/monthly-31.ics -o /dev/null
cal --sync > /dev/null
ok "deleted there, deleted here" '! grep -lq "UID:monthly-31" $D/*.ics'

# Both changed: the server's copy wins.
f=$(grep -l "UID:piano" $D/*.ics)
sed -i 's/SUMMARY:Piano lesson$/SUMMARY:Piano (changed here)/; s/SUMMARY:Piano lesson\r/SUMMARY:Piano (changed here)\r/' $f
curl -s -u $AUTH $SRV/alice/work/piano.ics | sed 's/SUMMARY:Piano lesson\r/SUMMARY:Piano (changed there)\r/' | put work/piano.ics > /dev/null
cal --sync > /dev/null
ok "a conflict keeps the server's copy" 'grep -q "changed there" $(grep -l "UID:piano" $D/*.ics)'

# A calendar made here on the account (as Calendar's New Calendar does).
N=$CALS/$(sed -n 's/^\[Account \(.*\)\]/\1/p' $T/home/.config/g4linux/accounts.ini)-new-test1234
mkdir -p $N && printf 'Holidays\n' > $N/displayname && printf '#34c759\n' > $N/color
printf '[Collection]\naccount=%s\ncreate=true\n' "$(sed -n 's/^\[Account \(.*\)\]/\1/p' $T/home/.config/g4linux/accounts.ini)" > $N/.g4sync.ini
cal --sync > /dev/null
ok "a new calendar is made on the server" 'curl -s -u $AUTH -X PROPFIND -H "Depth: 1" $SRV/alice/ | grep -q Holidays'

# A second computer: everything comes down the same.
cp -a $T/home $T/home-first
rm -rf $CALS $T/home/.cache
cal --sync > /dev/null
ok "a fresh computer gets the same events" '[ "$(cal --list 2027-03-01 2027-04-30 | sort)" = "$(HOME=$T/home-first XDG_DATA_HOME=$T/home-first/.local/share XDG_CACHE_HOME=$T/home-first/.cache XDG_CONFIG_HOME=$T/home-first/.config $S cal --list 2027-03-01 2027-04-30 | sort)" ]'
rm -rf $T/home-first

# Nothing changed: the second sync asks only for the collections (ctag unchanged).
out=$(cal --sync)
ok "an unchanged account fetches nothing" 'echo "$out" | grep -q "^fetched 0, sent 0, deleted 0"'

# The password never goes unencrypted to another computer.
printf '[Account insecure-1]\nname=Plain\nprovider=other\nuser=alice\ncaldav=http://192.0.2.1/dav/\ncarddav=\ncalendars=true\ncontacts=false\nrefresh-minutes=15\n' >> $T/home/.config/g4linux/accounts.ini
printf 'insecure-1=secret\n' >> $T/home/.config/g4linux/account-passwords
out=$(cal --sync 2>&1)
ok "plain http to another computer is refused" 'echo "$out" | grep -q "encrypted connection"'

# Cut short part way (the Mac sleeps): the next sync carries on, with nothing doubled.
python3 $REPO/scripts/tests/calendar-data.py big $T/mid.ics 400
sed -i 's/UID:big-/UID:mid-/' $T/mid.ics
D=$(acct_dir /alice/work/)
cal --import $T/mid.ics --calendar "Work (server)" > /dev/null
( cal --sync > /dev/null 2>&1 & p=$!; sleep 4; kill -9 $p 2>/dev/null; pkill -9 -f "g4-calendar --sync" ) ; sleep 1
before=$(server_count work)
cal --sync > /dev/null
ok "cut short after $before items, then finished" '[ "$(server_count work)" -ge 400 ]'
# (each file's first UID: one with an occurrence changed on its own has two UID lines)
uids() { for f in $D/*.ics; do grep -m1 "^UID:" $f; done; }
ok "no event doubled" '[ "$(uids | sort | uniq -d | wc -l)" = 0 ] && [ "$(ls $D/*.ics | wc -l)" = "$(uids | sort -u | wc -l)" ]'

if [ "${1:-}" = big ]; then
	BIG=${2:-5000}
	python3 $REPO/scripts/tests/calendar-data.py big $T/big.ics $BIG
	cal --import $T/big.ics --calendar "Work (server)" > /dev/null
	s=$(date +%s.%N); out=$(cal --sync); e=$(date +%s.%N)
	echo "$BIG up: $out ($(echo "$e - $s" | bc) s)"
	rm -rf $CALS $T/home/.cache
	s=$(date +%s.%N); out=$(cal --sync); e=$(date +%s.%N)
	echo "$BIG down: $out ($(echo "$e - $s" | bc) s)"
	ok "$BIG events down again" '[ $(ls $(acct_dir /alice/work/) | wc -l) -ge $BIG ]'
fi
echo "sync tests: $pass passed, $fail failed"
