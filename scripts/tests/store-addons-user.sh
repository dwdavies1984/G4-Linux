#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# App Store add-ons tried on a disc's own system, without an emulated Mac: the disc's root
# unpacked into the forge VM ($WORK/store/troot) and its PowerPC programs run there through
# qemu-user, as the live account, on a screen of their own (Xvfb :91) with the session's
# bus, look (g4-settingsd) and window manager (g4-wm). Light on memory: no guest RAM to set
# aside, so it can run beside big builds. Every process it starts is in a process group
# listed in $WORK/store/trun.pids, and only those are ever signalled.
#   bin/forge run scripts/tests/store-addons-user.sh unpack ISO   the disc's root, unpacked
#   ... up | down                      the screen and session, started or stopped
#   ... install NAME                   $WORK/store/payload/NAME.tar (an add-on and what it needs
#                                      beyond the disc, unpacked from its packages) put in
#   ... user CMD                       CMD run as live, waited for
#   ... bg CMD                         CMD started as live and left running (a window)
#   ... stopbg GROUP                   one such program stopped
#   ... shot FILE.png                  the screen
#   ... appearance light|dark          Light or Dark, as System Settings sets it
#   ... keys KEY... | type TEXT        keyboard (xdotool's names: ctrl+s, Return...)
#   ... click X Y                      the mouse
#   ... windows                        the windows open, by name
#   ... mem PID                        a program's own memory (its PowerPC pages only)
#   ... idle NAME CMD                  CMD started, left idle a minute, measured, stopped
set -u
WORK=${WORK:-$HOME/work}
S=$WORK/store; R=$S/troot; DPY=91; PIDS=$S/trun.pids
as_live() {   # as_live CMD: CMD in the root as live, on the screen, with the session's bus
	sudo chroot --userspec=live:live --groups=live,audio,video,users "$R" /usr/bin/env -i \
		HOME=/home/live USER=live LOGNAME=live SHELL=/bin/bash QEMU_CPU=7447a DISPLAY=:$DPY \
		LANG=en_NZ.UTF-8 XDG_RUNTIME_DIR=/run/user/1000 NO_AT_BRIDGE=1 \
		DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus \
		PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin /bin/bash -c "cd; $1"
}
started() {   # started LOG CMD: CMD as live in a process group of its own, recorded
	setsid bash -c "$(declare -f as_live); R=$R DPY=$DPY; as_live \"\$1\"" sh "$2" > "$1" 2>&1 &
	echo $! >> "$PIDS"; echo $!
}
case "${1:-}" in
unpack)
	# On disk ($WORK), not /tmp: the forge VM's /tmp is memory.
	mkdir -p "$S"; sudo rm -rf "$R"
	isoinfo -R -i "$2" -x /g4linux/root.sfs > "$S/root.sfs" &&
		nice -n 10 sudo unsquashfs -q -n -p 2 -d "$R" "$S/root.sfs"; rm -f "$S/root.sfs"
	sudo du -sh "$R" ;;
up)
	if ! grep -q '^live:' "$R/etc/passwd"; then
		echo 'live:x:1000:1000:Live:/home/live:/bin/bash' | sudo tee -a "$R/etc/passwd" > /dev/null
		echo 'live:x:1000:' | sudo tee -a "$R/etc/group" > /dev/null
	fi
	sudo mkdir -p "$R/home/live" "$R/run/user/1000" "$R/tmp/.X11-unix"
	sudo chown 1000:1000 "$R/home/live" "$R/run/user/1000"; sudo chmod 700 "$R/run/user/1000"; sudo chmod 1777 "$R/tmp"
	mountpoint -q "$R/proc" || sudo mount -t proc proc "$R/proc"
	for m in sys dev; do mountpoint -q "$R/$m" || { sudo mount --rbind "/$m" "$R/$m"; sudo mount --make-rslave "$R/$m"; }; done
	mountpoint -q "$R/tmp/.X11-unix" || sudo mount --bind /tmp/.X11-unix "$R/tmp/.X11-unix"
	: > "$PIDS"
	setsid Xvfb :$DPY -screen 0 1024x768x24 -nolisten tcp > "$S/xvfb.log" 2>&1 & echo $! >> "$PIDS"
	sleep 2
	started "$S/bus.log" 'dbus-daemon --session --address=unix:path=/run/user/1000/bus --nofork --nopidfile' > /dev/null
	sleep 3
	started "$S/settingsd.log" /usr/libexec/g4-settingsd > /dev/null
	started "$S/wm.log" g4-wm > /dev/null
	sleep 20; echo "up: $(wc -l < "$PIDS") process groups" ;;
down)
	while read -r g; do [ -n "$g" ] && sudo kill -- -"$g" 2>/dev/null; done < "$PIDS"
	sleep 3
	while read -r g; do [ -n "$g" ] && sudo kill -9 -- -"$g" 2>/dev/null; done < "$PIDS"
	: > "$PIDS"
	for m in tmp/.X11-unix proc sys dev; do mountpoint -q "$R/$m" && sudo umount -l "$R/$m"; done
	echo down ;;
install)
	sudo tar -x -C "$R" -f "$S/payload/$2.tar" && sudo chroot "$R" /usr/bin/env QEMU_CPU=7447a /sbin/ldconfig &&
		echo "installed $2" ;;
user) as_live "$2" ;;
bg) echo "started group $(started "$S/bg-$(date +%s).log" "$2")" ;;
stopbg) sudo kill -- -"$2" 2>/dev/null; sed -i "/^$2\$/d" "$PIDS" ;;
shot) DISPLAY=:$DPY import -window root "$2" && echo "$2" ;;
appearance)
	as_live "mkdir -p ~/.config/g4linux && echo mode=$2 > ~/.config/g4linux/appearance"; sleep 15 ;;
keys) shift; DISPLAY=:$DPY xdotool key --delay 200 "$@" ;;
type) DISPLAY=:$DPY xdotool type --delay 60 "$2" ;;
click) DISPLAY=:$DPY xdotool mousemove "$2" "$3" click 1 ;;
windows) DISPLAY=:$DPY xdotool search --onlyvisible --name . getwindowname %@ 2> /dev/null ;;
mem)
	# qemu-user maps the PowerPC program's pages where it would have them (below 4 GiB);
	# QEMU's own code, heap and translated code lie above, and are left out.
	sudo awk '
	/^[0-9a-f]+-[0-9a-f]+ / { split($1, a, "-"); guest = (length(a[1]) <= 8) }
	guest && /^Rss:/ { rss += $2 } guest && /^Pss:/ { pss += $2 }
	guest && /^Private_(Clean|Dirty):/ { priv += $2 }
	END { printf "rss %.1f MB  pss %.1f MB  private %.1f MB\n", rss/1024, pss/1024, priv/1024 }' "/proc/$2/smaps" ;;
idle)
	g=$(started "$S/bg-$(date +%s).log" "$3")
	sleep 75
	p=$(ps -o pid=,args= -g "$g" | awk '/qemu-binfmt/ && !/sudo/ {print $1; exit}')
	echo "$2: $("$0" mem "$p")"
	"$0" stopbg "$g" ;;
*) sed -n '3,24p' "$0"; exit 2 ;;
esac
