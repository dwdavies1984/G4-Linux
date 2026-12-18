#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The productivity apps' screenshots in the modern layout (out/modern/APP/), at 1024x768 (the 12-inch) and
# 1280x854 (the 15-inch), Light and Dark, and each beside its reference picture where there is one
# (MOD_REF: a folder of reference pictures named ...-Light-Mail.png, ...-Dark-Notes.png and so on; none: no pairs).
# Mail's needs the test mail server running (scripts/tests/mail-server.sh setup, then start).
# Run in the VM: bin/forge run scripts/tests/modern-productivity-screens.sh [APP...]
S=/Users/dylandavies/Git/PowerBookG4/scripts/tests/modern-productivity.sh
REF=${MOD_REF:-}
APPS=${*:-mail calendar contacts reminders notes stickies text}
X() { $S x "$@"; }
key() { X xdotool key --clearmodifiers "$@"; sleep .6; }

pair() {   # pair APP SHOT NAME (the reference's: Mail, Calendar...) MODE (Light or Dark)
	[ -n "$REF" ] || return 0
	local r
	r=$(ls "$REF"/*-"$4"-"$3".png 2>/dev/null | head -1)
	[ -n "$r" ] && $S pair "$1" "$2" "$r" >/dev/null && echo "out/modern/$1/$2-vs.png"
}

notes_data() {
	rm -rf /tmp/g4pro/home/.local/share/g4linux/notes /tmp/g4pro/home/.config/g4linux/notes.ini
	local st='new,type=Shopping,return,type=Milk and bread from the dairy,return,check,type=Feijoas,return,type=Flat whites,save'
	st="$st,new,type=Recipes to try,return,type=Pavlova for Christmas day,return,type=Kumara chips,save"
	st="$st,new,type=Weekend in Golden Bay,return,type=Leave early on Friday and take the coast road over the hill.,return,type=Packing,heading,return,check,type=Tent and sleeping bags,checked,return,type=Snorkel gear,return,type=Sunscreen,checked,return,body,table,cell=Day,cell=Plan,cell=Friday,cell=Drive over Takaka Hill,cell=Saturday,lastcell=Abel Tasman coast walk,save,quit"
	G4_NOTES_TEST="$st" $S start notes >/dev/null; sleep 34; $S stop notes >/dev/null
}

$S build $APPS | grep -v "exit=0 warnings=0"
$S home >/dev/null
case " $APPS " in *" notes "*) notes_data ;; esac
for size in 1024x768 1280x854; do
	for mode in Light Dark; do
		export MOD_SIZE=$size MOD_DARK=$([ $mode = Dark ] && echo 1 || echo 0)
		sfx=$(echo $mode | tr A-Z a-z)-${size%x*}
		for app in $APPS; do
			case $app in
			mail)
				pgrep -f "dovecot -c /tmp/g4mail/srv" >/dev/null || { echo "mail: the test mail server isn't running"; continue; }
				MOD_SETTLE=6 $S start mail >/dev/null
				X xdotool mousemove 360 300 click 1; sleep 2
				$S shot mail viewer-$sfx; pair mail viewer-$sfx Mail $mode
				key ctrl+n; sleep 2; $S shot mail compose-$sfx ;;
			calendar)
				$S start calendar --view week --date 2026-12-17 >/dev/null
				$S shot calendar week-$sfx; pair calendar week-$sfx Calendar $mode
				key ctrl+3; $S shot calendar month-$sfx
				key ctrl+4; $S shot calendar year-$sfx ;;
			contacts)
				$S start contacts >/dev/null; sleep .5
				$S shot contacts card-$sfx; pair contacts card-$sfx Contacts $mode ;;
			reminders)
				G4_REMINDERS_TEST="go=0" $S start reminders >/dev/null; sleep 1.5
				$S shot reminders list-$sfx; pair reminders list-$sfx Reminders $mode
				G4_REMINDERS_TEST="go=all" $S start reminders >/dev/null; sleep 1.5; $S shot reminders all-$sfx ;;
			notes)
				$S start notes >/dev/null; sleep 1.5
				$S shot notes list-$sfx; pair notes list-$sfx Notes $mode
				G4_NOTES_TEST="gallery" $S start notes >/dev/null; sleep 2.5; $S shot notes gallery-$sfx
				G4_NOTES_TEST="list" $S start notes >/dev/null; sleep 1.5 ;;
			stickies)
				$S start stickies >/dev/null; sleep 1
				X xdotool mousemove 200 250 click 1; sleep .6
				$S shot stickies front-$sfx; pair stickies front-$sfx Stickies $mode ;;
			text)
				G4_TEXT_TEST='type=Kia ora from Aotearoa\nText writes rich text as TextEdit does: fonts and sizes; bold and italic; colours; alignment; line spacing and lists.\nThings to try\nChoose a font from the bar\nDrag the ruler to indent\nShift-Command-T makes it plain\n,line=1,bold,fontbigger,fontbigger,fontbigger,centre,line=2,italic,line=3,bold,line=4,bullets,line=5,bullets,line=6,bullets,line=2' \
					$S start text >/dev/null; sleep 30
				$S shot text rich-$sfx; pair text rich-$sfx TextEdit $mode
				$S start text "/tmp/g4pro/home/Documents/From a Mac.rtf" >/dev/null; sleep 1.5; $S shot text mac-rtf-$sfx
				$S start text /tmp/g4pro/home/Documents/Welcome.txt >/dev/null; sleep 1.5; $S shot text plain-$sfx ;;
			esac
		done
	done
done
$S stop >/dev/null
echo done
