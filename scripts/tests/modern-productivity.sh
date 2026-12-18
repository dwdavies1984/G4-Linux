#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The productivity apps (Mail, Calendar, Contacts, Reminders, Notes, Stickies, Text) in the modern
# layout, on a headless screen in the forge VM (x86-64): Xvfb :191 at 1024x768 (the 12-inch) or
# 1280x854 (the 15-inch), G4 Linux's window manager, the working copy's G4 theme (Light, or Dark
# with MOD_DARK=1) with the menus in the menu bar as in the session, the build root's icons and
# Inter, a session bus of its own, and a scratch home in /tmp/g4pro with made-up data only.
#   modern-productivity.sh build APP...       compile g4-APP (mail calendar contacts reminders notes stickies text)
#   modern-productivity.sh home               a fresh scratch home with each app's made-up data
#   modern-productivity.sh start APP [ARGS]   the screen (MOD_SIZE=1024x768 or 1280x854), bus, g4-wm, then g4-APP ARGS
#   modern-productivity.sh shot APP NAME      screenshot -> out/modern/APP/NAME.png
#   modern-productivity.sh pair APP NAME REF  NAME beside the reference picture REF (a path) -> NAME-vs.png
#   modern-productivity.sh x CMD...           a command (xdotool...) with the test's environment
#   modern-productivity.sh stop [APP] | quit | log APP
# Run in the VM: bin/forge run scripts/tests/modern-productivity.sh build notes
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4pro
B=$T/build
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/modern
DPY=${MOD_DISPLAY:-:191}
SIZE=${MOD_SIZE:-1024x768}
mkdir -p $T/home $T/runtime $T/share/themes $OUT
chmod 700 $T/runtime
# The working copy's theme, so the shots show today's shared rules.
[ -e $T/share/themes/G4 ] || ln -s $REPO/branding/desktop/theme $T/share/themes/G4
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_DATA_HOME=$T/home/.local/share
export XDG_CACHE_HOME=$T/home/.cache XDG_STATE_HOME=$T/home/.local/state XDG_RUNTIME_DIR=$T/runtime
export XDG_DATA_DIRS=$T/share:$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export TZ=Pacific/Auckland PATH=$B/bin:$PATH G4_TEXT_DATA=$B/apps/text
export SSL_CERT_FILE=/tmp/g4mail/srv/ca.pem G4_MAIL_ISPDB=https://localhost:10443/v1.1/   # (the test mail server's authority)
for a in MAIL CALENDAR CONTACTS REMINDERS NOTES STICKIES TEXT; do export G4_${a}_NO_UNIQUE=1; done
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><dir>$BR/usr/share/fonts/jetbrains-mono</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
[ -f $T/bus ] && export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"

gtk_settings() {
	mkdir -p $HOME/.config/gtk-3.0
	printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' > $HOME/.config/gtk-3.0/settings.ini
	printf 'gtk-shell-shows-menubar = true\ngtk-shell-shows-app-menu = true\ngtk-decoration-layout = close,minimize,maximize:\n' >> $HOME/.config/gtk-3.0/settings.ini
	[ "${MOD_DARK:-0}" = 1 ] && printf 'gtk-application-prefer-dark-theme = true\n' >> $HOME/.config/gtk-3.0/settings.ini
	return 0
}
ours() { [ -f $T/xvfb.pid ] && kill -0 "$(cat $T/xvfb.pid)" 2>/dev/null; }
screen() {
	# Our own screen only, at the size asked for (a new size: a new screen and window manager).
	if [ -e /tmp/.X11-unix/X${DPY#:} ] && ! ours; then echo "display $DPY belongs to something else: set MOD_DISPLAY"; exit 1; fi
	if ours && [ "$(cat $T/size 2>/dev/null)" != "$SIZE" ]; then
		pkill -f "$B/bin/g4-" 2>/dev/null; pkill -f "$T/wm/g4-wm" 2>/dev/null; pkill -f "$T/desk.py" 2>/dev/null
		kill "$(cat $T/xvfb.pid)"; rm -f $T/xvfb.pid; sleep 1
	fi
	if ! ours; then
		setsid Xvfb $DPY -screen 0 ${SIZE}x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		echo $! > $T/xvfb.pid; echo $SIZE > $T/size
		sleep 2
		# The default wallpaper (Aoraki at sunset), as a desktop window under everything.
		convert $REPO/branding/art/wallpapers/g4/aoraki-dusk.jpg -resize ${SIZE}^ -gravity center -extent $SIZE $T/wall.png
		cat > $T/desk.py <<'PY'
import sys, gi
gi.require_version('Gtk', '3.0')
from gi.repository import Gtk, Gdk
w = Gtk.Window(); w.set_type_hint(Gdk.WindowTypeHint.DESKTOP); w.set_decorated(False)
w.add(Gtk.Image.new_from_file(sys.argv[1])); w.move(0, 0); w.show_all(); Gtk.main()
PY
		setsid python3 $T/desk.py $T/wall.png > /dev/null 2>&1 < /dev/null &
	fi
	if [ ! -f $T/bus ] || ! dbus-send --session --dest=org.freedesktop.DBus --print-reply / org.freedesktop.DBus.ListNames >/dev/null 2>&1; then
		dbus-daemon --session --fork --print-address=1 > $T/bus < /dev/null
		export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
	fi
	# g4-wm's Light or Dark (g4-settingsd's root property in the session)
	if [ "${MOD_DARK:-0}" = 1 ]; then xprop -root -f _G4_APPEARANCE 8u -set _G4_APPEARANCE "dark accent=#0a84ff"
	else xprop -root -f _G4_APPEARANCE 8u -set _G4_APPEARANCE "light accent=#007aff"; fi
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
}
ics_todo() {   # ics_todo DIR UID SUMMARY [EXTRA-LINES]
	printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//G4 Linux//test//EN\r\nBEGIN:VTODO\r\nUID:%s\r\nDTSTAMP:20261218T080000Z\r\nSUMMARY:%s\r\n%bSTATUS:NEEDS-ACTION\r\nEND:VTODO\r\nEND:VCALENDAR\r\n' \
		"$2" "$3" "${4:-}" > "$1/$2.ics"
}

case "${1:-}" in
build)
	shift; mkdir -p $B/bin $B/apps
	for app in "$@"; do
		rm -rf $B/apps/$app && cp -a $REPO/apps/$app $B/apps/
		case $app in calendar) rm -rf $B/apps/dav $B/apps/reminders; cp -a $REPO/apps/dav $REPO/apps/reminders $B/apps/ ;; esac
		(cd $B/apps/$app && make clean >/dev/null 2>&1; make -j8 CFLAGS="-O1 -g" LIBSECRET=0 > build.log 2>&1
		 echo "$app: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head -20)
		ln -sf $B/apps/$app/g4-$app $B/bin/g4-$app
	done
	[ -x $T/vmshot ] || gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	if [ ! -x $T/wm/g4-wm ] || [ -n "${MOD_WM:-}" ]; then
		mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	fi ;;
home)
	pkill -f "$B/bin/g4-" 2>/dev/null; sleep .3
	rm -rf $T/home && mkdir -p $T/home/Documents && gtk_settings
	D=$T/home/.local/share/g4linux
	# Calendar: a pleasant week from Monday 14 December, in Work (calendar-data.py).
	python3 $REPO/scripts/tests/calendar-data.py week $T/week.ics 2026-12-14
	g4-calendar --list 2026-12-17 > /dev/null 2>&1
	g4-calendar --import $T/week.ics --calendar Work > /dev/null 2>&1
	# Contacts: a few made-up people, one with a birthday this week.
	C=$T/cards.vcf; : > $C
	card() { printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nUID:%s\r\nN:%s;%s;;;\r\nFN:%s %s\r\n%bEND:VCARD\r\n' "$1" "$3" "$2" "$2" "$3" "$4" >> $C; }
	card a1 Aroha Ngata 'ORG:Kauri Software Ltd;\r\nTITLE:Design Lead\r\nTEL;TYPE=CELL:+64 21 555 0199\r\nTEL;TYPE=WORK:+64 4 555 0100\r\nEMAIL;TYPE=WORK:aroha@kauri.example\r\nEMAIL;TYPE=HOME:aroha.ngata@example.org\r\nADR;TYPE=WORK:;;Level 3, 120 Cuba Street;Wellington;;6011;New Zealand\r\nURL:https://kauri.example\r\nBDAY:1988-12-19\r\nNOTE:Met at Webstock. Likes flat whites.\r\n'
	card a2 Tama Wiremu 'TEL;TYPE=CELL:+64 27 555 0142\r\nEMAIL;TYPE=HOME:tama@example.org\r\n'
	card a3 Sophie Martin 'ORG:Nelson Library;\r\nEMAIL;TYPE=WORK:sophie@library.example\r\n'
	card a4 Liam Chen 'TEL;TYPE=CELL:+64 22 555 0177\r\n'
	card a5 Mere Parata 'EMAIL;TYPE=HOME:mere@example.org\r\nBDAY:1975-03-02\r\n'
	card a6 James O\'Connor 'TEL;TYPE=HOME:+64 3 555 0123\r\n'
	card a7 Priya Patel 'ORG:Tasman District Council;\r\nEMAIL;TYPE=WORK:priya@tdc.example\r\n'
	card a8 Hemi Walker 'TEL;TYPE=CELL:+64 21 555 0110\r\n'
	g4-contacts --import $C > /dev/null 2>&1
	# Reminders: three lists, a dozen reminders (today, scheduled, flagged, one with notes).
	R=$D/reminders; mkdir -p $R/reminders $R/garden $R/trip
	printf 'Reminders\n' > $R/reminders/displayname; printf '#009ddc\n' > $R/reminders/color
	printf 'Garden\n' > $R/garden/displayname; printf '#61bb46\n' > $R/garden/color
	printf 'Golden Bay trip\n' > $R/trip/displayname; printf '#f5821f\n' > $R/trip/color
	ics_todo $R/reminders r1 'Pick up the dry cleaning' 'DUE:20261218T173000\r\n'
	ics_todo $R/reminders r2 'Call the plumber' 'DUE:20261219T090000\r\nPRIORITY:1\r\nDESCRIPTION:Ask about the hot water cylinder\r\n'
	ics_todo $R/reminders r3 'Buy feijoas' 'X-G4LINUX-FLAGGED:TRUE\r\n'
	ics_todo $R/reminders r4 'Renew the car rego' 'DUE;VALUE=DATE:20261215\r\n'
	ics_todo $R/reminders r5 'Book the dentist'
	ics_todo $R/garden g1 'Mow the lawn' 'DUE;VALUE=DATE:20261219\r\n'
	ics_todo $R/garden g2 'Prune the lemon tree'
	ics_todo $R/garden g3 'Plant the kumara' 'X-G4LINUX-FLAGGED:TRUE\r\n'
	ics_todo $R/garden g4 'Order compost'
	ics_todo $R/trip t1 'Book the campsite at Totaranui' 'DUE;VALUE=DATE:20261220\r\n'
	ics_todo $R/trip t2 'Check the tides'
	ics_todo $R/trip t3 'Pack the snorkel gear'
	# Stickies: four notes on the desktop.
	mkdir -p $D/stickies
	cat > $D/stickies/stickies.ini <<'INI'
[n1]
colour=yellow
x=60
y=70
width=300
height=250
size=0
folded=false
floating=false
see-through=false
text=Make a note of it!\n\nStickies keep notes on your desktop: a phone number, a list, a word to remember.\n\n• Drag the bar along the top to move a note.\n• Double-click the bar to fold it away.
[n2]
colour=blue
x=420
y=120
width=230
height=170
size=0
folded=false
floating=false
see-through=false
text=Ring Mum back\n\nAnd book the car in for its WOF on Monday.
[n3]
colour=green
x=470
y=330
width=220
height=180
size=0
folded=false
floating=false
see-through=false
text=Wi-Fi at the bach:\nkiwi-sun-2027
[n4]
colour=pink
x=120
y=400
width=250
height=150
size=0
folded=false
floating=false
see-through=false
text=Ideas for the weekend:\n• Abel Tasman coast walk\n• Wharariki Beach
INI
	# Text: a document.
	printf 'Kia ora from Aotearoa\n\nText is G4 Linux'"'"'s own text editor: one window for each document, and nothing in the way.\n\nThings to try:\n  • Command-F finds, and Command-G finds the next one.\n  • Command-S saves.\n' > $T/home/Documents/Welcome.txt
	# Text: a rich text document as a Mac's TextEdit writes one (a bold Helvetica heading, italic, a red word, a list, Menlo).
	printf '%s\n' '{\rtf1\ansi\ansicpg1252\cocoartf2513' \
	'\cocoatextscaling0\cocoaplatform0{\fonttbl\f0\fswiss\fcharset0 Helvetica;\f1\fswiss\fcharset0 Helvetica-Bold;\f2\fnil\fcharset0 Menlo-Regular;}' \
	'{\colortbl;\red255\green255\blue255;\red251\green2\blue7;}' \
	'{\*\expandedcolortbl;;\cssrgb\c100000\c14913\c0;}' \
	'{\*\listtable{\list\listtemplateid1\listhybrid{\listlevel\levelnfc23\levelnfcn23\leveljc0\leveljcn0\levelfollow0\levelstartat1\levelspace360\levelindent0{\*\levelmarker \{disc\}}{\leveltext\leveltemplateid1\'"'"'01\uc0\u8226 ;}{\levelnumbers;}\fi-360\li720\lin720 }{\listname ;}\listid1}}' \
	'{\*\listoverridetable{\listoverride\listid1\listoverridecount0\ls1}}' \
	'\paperw11900\paperh16840\margl1440\margr1440\vieww11520\viewh8400\viewkind0' \
	'\pard\tx566\tx1133\tx1700\pardirnatural\qc\partightenfactor0' '' \
	'\f1\b\fs36 \cf0 Hello from a Mac\' \
	'\pard\tx566\tx1133\pardirnatural\partightenfactor0' '' \
	'\f0\b0\fs24 \cf0 Plain words, caf\'"'"'e9 au lait, ' '\i italic' '\i0 , and ' '\cf2 red' '\cf0 .\' \
	'\pard\tx220\tx720\pardirnatural\li720\fi-720\partightenfactor0' '\ls1\ilvl0' \
	"{\\listtext	\\uc0\\u8226 	}First item\\" "{\\listtext	\\uc0\\u8226 	}Second item\\" \
	'\pard\pardirnatural\partightenfactor0' '' '\f2 \cf0 print("kia ora")}' > $T/home/Documents/From\ a\ Mac.rtf
	# Mail: the test mail server's small mailbox (scripts/tests/mail-server.sh, a made-up person on 127.0.0.1)
	mkdir -p $T/home/.config/g4linux/mail $D/mail && chmod 700 $T/home/.config/g4linux/mail $D/mail
	printf '[Account a1]\nDescription=aroha@g4test.nz\nName=Aroha Ngata\nEmail=aroha@g4test.nz\nIncomingServer=localhost\nIncomingPort=10993\nIncomingSecurity=tls\nIncomingUser=aroha@g4test.nz\nOutgoingServer=localhost\nOutgoingPort=10465\nOutgoingSecurity=tls\nOutgoingUser=aroha@g4test.nz\nProvider=other\nServerSavesSent=false\nEnabled=true\n' \
		> $T/home/.config/g4linux/mail/accounts.conf
	printf 'a1\t%s\n' "$(printf '%s' 'pōhutukawa-2026' | base64)" > $D/mail/passwords && chmod 600 $D/mail/passwords
	echo "fresh home in $T/home" ;;
start)
	app=$2; shift 2
	gtk_settings; screen
	# one app on the screen at a time (MOD_KEEP=1: the others stay)
	if [ -n "${MOD_KEEP:-}" ]; then pkill -f "$B/bin/g4-$app" 2>/dev/null; else pkill -f "$B/bin/g4-" 2>/dev/null; fi; sleep .3
	setsid ${MOD_GDB:+gdb -q -batch -ex run -ex bt --args} $B/bin/g4-$app "$@" > $T/$app.log 2>&1 < /dev/null &
	for _ in $(seq 1 40); do xdotool search --onlyvisible --pid $! >/dev/null 2>&1 && break; sleep .3; done
	sleep ${MOD_SETTLE:-1.5}; pgrep -f "$B/bin/g4-$app" > /dev/null && echo started || { echo died; cat $T/$app.log; } ;;
shot)
	ours || { echo "not our screen"; exit 1; }
	mkdir -p $OUT/$2; $T/vmshot $OUT/$2/$3.png ${4:-} ${5:-} ${6:-} ${7:-} && echo "out/modern/$2/$3.png" ;;
pair)
	# ours on the left, the reference on the right, the same height
	a=$OUT/$2/$3.png; r=$4
	h=$(identify -format %h "$a")
	convert "$a" \( "$r" -resize x$h \) -background '#202020' -splice 12x0 +append $OUT/$2/$3-vs.png && echo "out/modern/$2/$3-vs.png" ;;
x)
	shift; "$@" ;;
stop)
	if [ -n "${2:-}" ]; then pkill -f "$B/bin/g4-$2"; else pkill -f "$B/bin/g4-"; fi; echo stopped ;;
quit)
	pkill -f "$B/bin/g4-"; ours && { pkill -f "$T/wm/g4-wm"; pkill -f "$T/desk.py"; kill "$(cat $T/xvfb.pid)"; rm -f $T/xvfb.pid; }
	[ -f $T/bus ] && { dbus-send --session --dest=org.freedesktop.DBus / org.freedesktop.DBus.Exit 2>/dev/null; rm -f $T/bus; }
	echo quit ;;
log)
	cat $T/$2.log ;;
*)
	sed -n '3,15p' "$0" ;;
esac
