#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings (apps/settings) on a headless screen in the forge VM (x86-64):
# Xvfb :78, the build root's G4 theme, icons and Inter, a scratch home in /tmp/g4s,
# and a pretend system (G4_SETTINGS_ROOT) with G4 Linux's wallpapers, the drift saver,
# a backlight, a battery, os-release and the zone files.
#   scripts/tests/settings-app.sh build          compile g4-settings, g4-settingsd, the helpers, drift, vmshot
#   scripts/tests/settings-app.sh root           make the pretend system and the scratch home
#   scripts/tests/settings-app.sh start [ARGS]   start Xvfb (once) and g4-settings ARGS
#   scripts/tests/settings-app.sh shot NAME      screenshot -> out/settings/NAME.png
#   scripts/tests/settings-app.sh x CMD...       run a command (xdotool...) with the test's environment
#   scripts/tests/settings-app.sh stop | log
# Run in the VM: bin/forge run scripts/tests/settings-app.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
SRC=$REPO/apps/settings
T=/tmp/g4s
B=$T/build
R=$T/root
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/settings
DPY=${G4S_DISPLAY:-:78}
mkdir -p $T/home $T/config/gtk-3.0 $T/runtime $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export G4_SETTINGS_ROOT=$R G4_SETTINGS_NO_UNIQUE=1 TZ=Pacific/Auckland PATH=$T/bin:$PATH
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' > $T/config/gtk-3.0/settings.ini

case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B && cp -a $SRC/. $B/ && cd $B || exit 1
	make -j8 CFLAGS="-O1 -g" all test-helper TEST_ROOT=$R > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -20
	# The drift saver, from the lock screen's source.
	mkdir -p $T/lock && cp -a $REPO/apps/lock/. $T/lock/ && (cd $T/lock && make -s savers/drift CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	# G4 Linux's window manager, so focus and dialogs behave as on the desktop.
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	ls -la $B/g4-settings $B/g4-settingsd $B/g4-settings-helper $B/g4-settings-helper-test $T/lock/savers/drift $T/wm/g4-wm | awk '{print $5, $9}' ;;
root)
	sudo rm -rf $R && mkdir -p $R/usr/share/g4linux/wallpapers/thumbs $R/usr/libexec/g4linux/savers $R/etc/g4linux \
		$R/sys/class/backlight/nv_backlight $R/sys/class/power_supply/AC $R/sys/class/power_supply/BAT0 \
		$R/usr/share/zoneinfo $R/proc/device-tree $R/etc/runlevels/default $R/run/g4linux $R/sys/class/net/wlan0/phy80211
	cp $REPO/branding/art/wallpapers/g4/*.jpg $R/usr/share/g4linux/wallpapers/
	cp $REPO/branding/art/wallpapers/g4/thumbs/*.jpg $R/usr/share/g4linux/wallpapers/thumbs/
	cp $REPO/branding/system/models.txt $R/usr/share/g4linux/
	cp $T/lock/savers/drift $REPO/apps/lock/savers/drift.saver $R/usr/libexec/g4linux/savers/
	# A saver that needs 3D it hasn't got (exit 3), and one that's only a description (no program: not listed).
	printf '#!/bin/sh\nexit 3\n' > $R/usr/libexec/g4linux/savers/cube; chmod +x $R/usr/libexec/g4linux/savers/cube
	printf '[Saver]\nName=Spinning Cube\nComment=A cube of your pictures, turning (3D).\nOpenGL=yes\n' > $R/usr/libexec/g4linux/savers/cube.saver
	printf '[Saver]\nName=Not Here\n' > $R/usr/libexec/g4linux/savers/ghost.saver
	printf 'adapter = automatic\nbattery = reduced\n' > $R/etc/g4linux/energy
	cp $REPO/apps/dm/login.conf $R/etc/g4linux/login.conf
	cp $REPO/branding/system/os-release $R/etc/os-release
	printf 'PowerBook6,2\0' > $R/proc/device-tree/model
	printf 'source=adapter\nmode=automatic\n' > $R/run/g4linux/power
	printf '16\n' > $R/sys/class/backlight/nv_backlight/max_brightness
	printf '11\n' > $R/sys/class/backlight/nv_backlight/actual_brightness
	printf 'raw\n' > $R/sys/class/backlight/nv_backlight/type
	printf '11\n' > $R/sys/class/backlight/nv_backlight/brightness
	printf 'Mains\n' > $R/sys/class/power_supply/AC/type; printf '1\n' > $R/sys/class/power_supply/AC/online
	printf 'Battery\n' > $R/sys/class/power_supply/BAT0/type; printf '84\n' > $R/sys/class/power_supply/BAT0/capacity
	printf 'Charging\n' > $R/sys/class/power_supply/BAT0/status
	cp /usr/share/zoneinfo/zone1970.tab /usr/share/zoneinfo/zone.tab $R/usr/share/zoneinfo/
	ln -s ../usr/share/zoneinfo/Pacific/Auckland $R/etc/localtime; echo Pacific/Auckland > $R/etc/timezone
	touch $R/etc/runlevels/default/chronyd
	mkdir -p $R/etc/init.d $R/bin $R/var/lib && touch $R/etc/init.d/chronyd
	# Stand-ins for the programs the helper runs: each notes how it was asked.
	for p in g4-setup usermod rc-service rc-update; do
		printf '#!/bin/sh\necho "%s $*" >> %s/ran\n' "$p" "$R" > $R/bin/$p; chmod 755 $R/bin/$p
	done
	# (rc-update's stand-in also adds and removes the runlevel's link, as the real one does.)
	printf 'case "$1" in add) touch %s/etc/runlevels/$3/$2 ;; del) rm -f %s/etc/runlevels/$3/$2 ;; esac\n' "$R" "$R" >> $R/bin/rc-update
	# The helper insists on directories only root can change, as on a real system.
	sudo chown -R root:root $R && sudo chmod -R go-w $R
	sudo chmod 666 $R/sys/class/backlight/nv_backlight/actual_brightness
	rm -rf $T/home $T/config/g4linux $T/bin && mkdir -p $T/home/Pictures/Wallpapers $T/config/gtk-3.0 $T/bin
	# A stand-in compositor: it notes the signals System Settings sends it.
	cat > $T/bin/g4-compositor <<'FX'
#!/bin/bash
trap 'echo usr1 >> /tmp/g4s/fx.log' USR1
trap 'echo term >> /tmp/g4s/fx.log; exit 0' TERM
echo started >> /tmp/g4s/fx.log
while :; do sleep 1 & wait $!; done
FX
	chmod 755 $T/bin/g4-compositor
	printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\n' > $T/config/gtk-3.0/settings.ini
	echo "pretend system in $R" ;;
polkit-on)
	# The test helper where the policy says, the policy, g4-power and its policy, and a
	# rule that lets this account do each action (logging which action pkexec asked about).
	sudo install -m 755 $B/g4-settings-helper-test /usr/libexec/g4-settings-helper
	sudo install -m 644 $SRC/org.g4linux.settings.policy /usr/share/polkit-1/actions/
	gcc -O2 -std=gnu11 -Wall -Wextra -o $T/g4-power $REPO/shell/g4-power.c -lm && sudo install -m 755 $T/g4-power /usr/bin/g4-power
	sudo install -m 644 $REPO/shell/org.g4linux.power.policy /usr/share/polkit-1/actions/
	# (polkit.log goes nowhere useful in polkit 126: the rule notes each action with logger.)
	printf 'polkit.addRule(function(action, subject) {\n\tif (subject.user == "%s" && action.id.indexOf("org.freedesktop.policykit.exec") == 0)\n\t\tpolkit.spawn(["/usr/bin/logger", "-t", "g4s-test", action.id]);\n\tif (action.id.indexOf("org.g4linux.") == 0) {\n\t\tpolkit.spawn(["/usr/bin/logger", "-t", "g4s-test", action.id]);\n\t\tif (subject.user == "%s") return polkit.Result.YES;\n\t}\n});\n' "$(id -un)" "$(id -un)" |
		sudo tee /etc/polkit-1/rules.d/49-g4s-test.rules > /dev/null
	sudo systemctl restart polkit; sleep 1; echo "polkit: on" ;;
polkit-off)
	sudo rm -f /usr/libexec/g4-settings-helper /usr/share/polkit-1/actions/org.g4linux.settings.policy /usr/bin/g4-power \
		/usr/share/polkit-1/actions/org.g4linux.power.policy /etc/polkit-1/rules.d/49-g4s-test.rules
	sudo rm -rf /etc/g4linux
	sudo systemctl restart polkit; echo "polkit: off" ;;
start)
	shift
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	# A window manager on this display (one answers _NET_SUPPORTING_WM_CHECK)?
	if [ -z "${G4S_NO_WM:-}" ] && ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	pkill -f "$B/g4-settings( |$)" 2>/dev/null; sleep .3
	setsid $B/g4-settings "$@" > $T/settings.log 2>&1 < /dev/null &
	for _ in $(seq 1 30); do xdotool search --name '^System Settings$' >/dev/null 2>&1 && break; sleep .3; done
	sleep 1.5; pgrep -f "$B/g4-settings" > /dev/null && echo started || { echo died; cat $T/settings.log; } ;;
shot)
	$T/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/settings/$2.png" ;;
x)
	shift; "$@" ;;
stop)
	pkill -f "$B/g4-settings( |$)"; echo stopped ;;
log)
	cat $T/settings.log ;;
*)
	sed -n '3,14p' "$0" ;;
esac
