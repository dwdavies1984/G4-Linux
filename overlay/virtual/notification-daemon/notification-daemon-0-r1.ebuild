# Copyright 1999-2025 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2
#
# G4 Linux: Gentoo's virtual, with G4 Linux's menu bar first. g4linux/shell (shell-8 on)
# is the notification daemon (org.freedesktop.Notifications, in the menu bar) and blocks
# dunst, which would take the name; libnotify's PDEPEND on this virtual kept dunst, so an
# update from 2026.12.5 stopped at the block. With the shell counting, dunst goes.

EAPI=7

DESCRIPTION="Virtual for notification daemon dbus service"
SLOT="0"
KEYWORDS="~alpha amd64 arm arm64 ~loong ~mips ppc ppc64 ~riscv ~sparc x86"
IUSE="gnome kde"

RDEPEND="
	gnome? ( || ( x11-misc/notification-daemon
		gnome-base/gnome-shell ) )
	kde? ( kde-plasma/plasma-workspace )
	!gnome? ( !kde? ( || (
		g4linux/shell
		x11-misc/notification-daemon
		gnome-extra/cinnamon
		gui-apps/mako
		xfce-extra/xfce4-notifyd
		x11-misc/notify-osd
		x11-misc/dunst
		>=x11-wm/awesome-3.4.4[dbus]
		x11-wm/enlightenment
		x11-misc/mate-notification-daemon
		lxqt-base/lxqt-notificationd
		net-misc/eventd[notification] ) ) )"
