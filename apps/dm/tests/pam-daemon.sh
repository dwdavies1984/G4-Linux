#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# A stand-in for Gentoo's pam_openrc in the tests' PAM session stack (pam_exec, which
# Debian has, runs it as root): when a session opens it starts a daemon, detached and
# root's, with a child running as the person, as pam_openrc's supervise-daemon does
# for the person's own OpenRC services; when the session closes it stops it, and notes
# whether the session's own processes were still running at that moment.
O=/tmp/g4dm/out
[ "$PAM_USER" = g4locktest ] || exit 0
case "$PAM_TYPE" in
open_session)
	( setsid sh -c "echo \$\$ > $O/pam-daemon.pid; exec runuser -u g4locktest -- sleep 100077" \
		< /dev/null > /dev/null 2>&1 & ) ;;
close_session)
	if pgrep -u g4locktest -f "sleep 100001" > /dev/null; then
		echo "session running at close: yes"
	else
		echo "session running at close: no"
	fi >> $O/pam-daemon.log
	[ -s $O/pam-daemon.pid ] && kill "$(cat $O/pam-daemon.pid)" 2>/dev/null
	rm -f $O/pam-daemon.pid ;;
esac
exit 0
