#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-dm's tests, natively in the forge VM (x86_64 Debian, systemd-logind standing in
# for elogind): the real g4-dm and g4-login, on Xvfb (or Xorg's dummy driver on vt7),
# the throwaway account g4locktest (never a real one), a tiny test session, and the
# real PAM with faillock. Run from the repo root:
#   bin/forge run apps/dm/tests/vm.sh setup     the greeter account, PAM files, fonts, pointer (sudo)
#   bin/forge run apps/dm/tests/vm.sh build     compile g4-dm and g4-login into /tmp/g4dm/bin
#   bin/forge run apps/dm/tests/vm.sh test      everything (tests.sh), each with a fresh g4-dm
#   bin/forge run apps/dm/tests/vm.sh xorg      the login cycle again on real Xorg (dummy driver, vt7)
#   bin/forge run apps/dm/tests/vm.sh unsetup   take the test account's extras, PAM files and the rest away
set -u
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
T=/tmp/g4dm
BR=$HOME/work/buildroot-ppc
U=g4locktest
PASS='Tasman-27-ok'

case "${1:-}" in
setup)
	sudo mkdir -p $T/bin $T/out $T/share/g4linux/wallpapers
	sudo chmod 755 $T $T/bin $T/share
	sudo chmod 1777 $T/out
	id $U >/dev/null 2>&1 || sudo useradd -m -u 4242 -c "Test Person" -s /bin/bash $U
	printf '%s:%s\n' $U "$PASS" | sudo chpasswd
	# The login window's own account, as acct-user/g4-greeter makes it.
	id g4-greeter >/dev/null 2>&1 || sudo useradd -r -U -M -d /dev/null -s /usr/sbin/nologin -c "G4 Linux login window" g4-greeter
	# An account whose shell isn't a login shell (must be refused).
	id g4dmnologin >/dev/null 2>&1 || sudo useradd -m -u 4243 -s /usr/sbin/nologin g4dmnologin
	printf 'g4dmnologin:%s\n' "$PASS" | sudo chpasswd
	# Debian's PAM in place of Gentoo's system-local-login, with faillock as Gentoo has it,
	# and its account checks as Gentoo's system-auth has them (pam_unix "required", so
	# its reasons, an expired account say, reach g4-dm: Debian's common-account turns
	# them all into pam_deny's). pam-daemon.sh stands in for Gentoo's pam_openrc.
	sudo tee /etc/pam.d/g4-dm > /dev/null <<-'EOF'
	#%PAM-1.0
	# g4-dm's test service (Debian's stack, with faillock as Gentoo's system-auth has it)
	auth	requisite	pam_nologin.so
	auth	requisite	pam_faillock.so preauth deny=3 unlock_time=600
	auth	[success=1 default=ignore]	pam_unix.so nullok
	auth	[default=die]	pam_faillock.so authfail deny=3 unlock_time=600
	auth	sufficient	pam_faillock.so authsucc deny=3 unlock_time=600
	auth	requisite	pam_deny.so
	account	required	pam_nologin.so
	account	required	pam_unix.so
	account	required	pam_faillock.so
	session	required	pam_limits.so
	session	required	pam_env.so readenv=1 envfile=/etc/default/locale
	@include common-session
	session	optional	pam_exec.so /tmp/g4dm/bin/pam-daemon.sh
	EOF
	sudo tee /etc/pam.d/g4-dm-autologin > /dev/null <<-'EOF'
	#%PAM-1.0
	auth	required	pam_nologin.so
	auth	requisite	pam_succeed_if.so uid >= 1000 quiet
	auth	required	pam_permit.so
	account	required	pam_nologin.so
	account	required	pam_unix.so
	account	required	pam_faillock.so
	password	required	pam_deny.so
	session	required	pam_limits.so
	@include common-session
	session	optional	pam_exec.so /tmp/g4dm/bin/pam-daemon.sh
	EOF
	# G4 Linux's font, pointer and wallpaper from the build root, for the login window.
	sudo mkdir -p /usr/local/share/fonts/g4dm-test
	sudo cp -r $BR/usr/share/fonts/inter/. /usr/local/share/fonts/g4dm-test/
	sudo fc-cache -s > /dev/null 2>&1
	[ -e /usr/share/icons/macOS ] || sudo cp -r $BR/usr/share/icons/macOS /usr/share/icons/macOS
	sudo cp $BR/usr/share/g4linux/wallpapers/tasman.jpg $T/share/g4linux/wallpapers/
	sudo chmod -R a+rX $T/share
	# ~/.profile must apply to the session: it leaves a mark.
	sudo sh -c "grep -q G4DM_PROFILE /home/$U/.profile 2>/dev/null || echo 'export G4DM_PROFILE=ran' >> /home/$U/.profile"
	echo "set up" ;;
build)
	mkdir -p $T/build $T/shell
	cp "$REPO"/apps/dm/*.c "$REPO"/apps/dm/*.h "$REPO"/apps/dm/Makefile $T/build/
	(cd $T/build && make -s clean && make -s CFLAGS="-O2 -g" 2>&1 | grep -E "warning|error")
	cp "$REPO"/shell/g4-login.c "$REPO"/shell/glass.h $T/shell/
	sed -i "s|#define DATA \"/usr/share/g4linux\"|#define DATA \"$T/share/g4linux\"|" $T/shell/g4-login.c
	(cd $T/shell && gcc -O2 -g -std=gnu11 -Wall -Wextra $(pkg-config --cflags gtk+-3.0 x11) -o g4-login g4-login.c \
		$(pkg-config --libs gtk+-3.0 x11) -lm 2>&1 | grep -E "warning|error")
	# the login keychain's service and command, for the keychain test (g4linux/keychain)
	mkdir -p $T/keychain && cp -a "$REPO"/apps/keychain/. $T/keychain/
	(cd $T/keychain && make -s clean && make -s CFLAGS="-O2 -g" 2>&1 | grep -E "warning|error")
	sudo install -m 755 $T/build/g4-dm $T/shell/g4-login "$REPO"/apps/dm/tests/session.sh "$REPO"/apps/dm/tests/power.sh \
		"$REPO"/apps/dm/tests/bad-greeter.sh "$REPO"/apps/dm/tests/pam-daemon.sh "$REPO"/apps/dm/tests/slow-reset-x.py \
		$T/keychain/g4-keychaind $T/keychain/g4-keychain $T/bin/
	ls -la $T/bin | awk 'NR > 1 {print $1, $5, $9}' ;;
test)
	shift; exec sudo bash "$REPO"/apps/dm/tests/tests.sh "$@" ;;
xorg)
	dpkg -s xserver-xorg-video-dummy > /dev/null 2>&1 ||
		sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q xserver-xorg-core xserver-xorg-video-dummy > $T/apt.log 2>&1
	# The dummy driver at the PowerBook 12-inch's size.
	sudo tee $T/xorg-dummy.conf > /dev/null <<-'EOF'
	Section "Device"
	    Identifier "dummy"
	    Driver "dummy"
	    VideoRam 16384
	EndSection
	Section "Monitor"
	    Identifier "monitor"
	    HorizSync 28-80
	    VertRefresh 48-75
	    Modeline "1024x768" 65.00 1024 1048 1184 1344 768 771 777 806 -hsync -vsync
	EndSection
	Section "Screen"
	    Identifier "screen"
	    Device "dummy"
	    Monitor "monitor"
	    DefaultDepth 24
	    SubSection "Display"
	        Depth 24
	        Modes "1024x768"
	    EndSubSection
	EndSection
	EOF
	shift; exec sudo env G4DM_XORG=1 bash "$REPO"/apps/dm/tests/tests.sh "${@:-cycle}" ;;
unsetup)
	sudo rm -f /etc/pam.d/g4-dm /etc/pam.d/g4-dm-autologin
	sudo rm -rf /usr/local/share/fonts/g4dm-test
	sudo userdel -r g4dmnologin 2>/dev/null
	sudo userdel g4-greeter 2>/dev/null
	sudo sed -i '/G4DM_PROFILE/d' /home/$U/.profile
	echo "removed (the macOS pointer in /usr/share/icons stays: the lock tests use it too)" ;;
*)
	sed -n '3,13p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
