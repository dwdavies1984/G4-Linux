#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# CardDAV sync tests for Contacts against the local Radicale (calendar-app.sh radicale),
# with the made-up test user bob only; and a card's round trip keeping what Contacts
# doesn't show. Run in the VM after calendar-app.sh build:
#   bin/forge run scripts/tests/contacts-sync.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/calendar-app.sh
T=/tmp/g4cal
BOOKS=$T/home/.local/share/g4linux/contacts
SRV=http://127.0.0.1:5232
AUTH=bob:builder-test
pass=0 fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass + 1)); else echo "FAIL $1"; fail=$((fail + 1)); fi; }
put() { curl -s -u $AUTH -X PUT --data-binary @- "$SRV/bob/$1" -H "Content-Type: text/vcard" -o /dev/null -w "%{http_code}"; }
book_dir() { grep -l "href=.*/bob/people/" $BOOKS/*/.g4sync.ini 2>/dev/null | head -1 | xargs -r dirname; }

$S home > /dev/null
curl -s -o /dev/null http://127.0.0.1:5232/ || $S radicale > /dev/null
curl -s -u $AUTH -X DELETE "$SRV/bob/people/" -o /dev/null
curl -s -u $AUTH -X MKCOL "$SRV/bob/people/" -H "Content-Type: application/xml" --data \
	'<?xml version="1.0"?><d:mkcol xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:carddav"><d:set><d:prop><d:resourcetype><d:collection/><c:addressbook/></d:resourcetype><d:displayname>People</d:displayname></d:prop></d:set></d:mkcol>' -o /dev/null
card() {  # uid first last email
	printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nUID:%s\r\nN:%s;%s;;;\r\nFN:%s %s\r\nEMAIL;TYPE=INTERNET,HOME:%s\r\nX-SOCIALPROFILE;type=mastodon:https://mastodon.example/@%s\r\nEND:VCARD\r\n' "$1" "$3" "$2" "$2" "$3" "$4" "$2"
}
ok "a card put as a phone would" '[ "$(card tama-1 Tama Parata tama@example.org | put people/tama-1.vcf)" = 201 ]'

mkdir -p $T/home/.config/g4linux
printf '[Account bob-1]\nname=Test Server\nprovider=other\nuser=bob\ncaldav=\ncarddav=%s/\ncalendars=false\ncontacts=true\nrefresh-minutes=15\n' $SRV > $T/home/.config/g4linux/accounts.ini
printf '[Passwords]\nbob-1=builder-test\n' > $T/home/.config/g4linux/account-passwords
chmod 600 $T/home/.config/g4linux/account-passwords
$S contacts --sync > /dev/null
D=$(book_dir)
ok "the address book came down" '[ -n "$D" ] && [ "$(cat $D/displayname)" = People ]'
ok "and its card" '$S contacts --emails tama | grep -q "Tama Parata <tama@example.org>"'

# Made here: a card imported into the account's book is sent up.
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nUID:mere-1\r\nN:Ngata;Mere;;;\r\nFN:Mere Ngata\r\nTEL;TYPE=CELL:+64 21 555 0101\r\nEND:VCARD\r\n' > $T/mere.vcf
cp $T/mere.vcf $D/mere-1.vcf
$S contacts --sync > /dev/null
ok "a card made here is sent" 'curl -s -u $AUTH $SRV/bob/people/mere-1.vcf | grep -q "FN:Mere Ngata"'

# Changed there, fetched; changed here, sent, keeping what Contacts doesn't show.
card tama-1 Tama Parata tama.parata@example.org | put people/tama-1.vcf > /dev/null
$S contacts --sync > /dev/null
ok "a change on the server is fetched" '$S contacts --emails tama | grep -q "tama.parata@example.org"'
sed -i 's/^FN:Mere Ngata/FN:Mere Ngata-Smith/' $D/mere-1.vcf
$S contacts --sync > /dev/null
ok "a change here is sent" 'curl -s -u $AUTH $SRV/bob/people/mere-1.vcf | grep -q "Ngata-Smith"'
ok "lines Contacts doesn't show are kept" 'grep -q "X-SOCIALPROFILE" $D/tama-1.vcf'

# Deleted here, and there.
rm -f $D/mere-1.vcf
$S contacts --sync > /dev/null
ok "deleted here, deleted there" '[ "$(curl -s -u $AUTH -o /dev/null -w %{http_code} $SRV/bob/people/mere-1.vcf)" = 404 ]'
curl -s -u $AUTH -X DELETE $SRV/bob/people/tama-1.vcf -o /dev/null
$S contacts --sync > /dev/null
ok "deleted there, deleted here" '[ ! -f $D/tama-1.vcf ]'

# Birthdays: a card with one shows in Calendar's Birthdays calendar.
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nUID:hemi-1\r\nN:King;Hemi;;;\r\nFN:Hemi King\r\nBDAY:1980-02-29\r\nEND:VCARD\r\n' | put people/hemi-1.vcf > /dev/null
printf 'BEGIN:VCARD\r\nVERSION:4.0\r\nUID:ana-1\r\nN:Clarke;Ana;;;\r\nFN:Ana Clarke\r\nBDAY:--0704\r\nEND:VCARD\r\n' | put people/ana-1.vcf > /dev/null
$S contacts --sync > /dev/null
ok "a birthday on 29 February shows on the 28th in other years" '$S cal --list 2027-02-28 | grep -q "Hemi King’s Birthday"'
ok "and on the 29th in a leap year" '$S cal --list 2028-02-29 | grep -q "Hemi King’s Birthday"'
ok "a birthday without a year (vCard 4)" '$S cal --list 2027-07-04 | grep -q "Ana Clarke’s Birthday"'

echo "contacts sync tests: $pass passed, $fail failed"
