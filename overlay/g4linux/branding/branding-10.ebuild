# G4 Linux's look and settings: the artwork and wallpapers, the GTK theme,
# the fetch, Window Maker's settings, and the system's defaults.
EAPI=8

DESCRIPTION="G4 Linux's artwork, desktop session and system settings"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/branding"
LICENSE="GPL-2 CC-BY-SA-4.0"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

RDEPEND="
	app-misc/fastfetch
	dev-libs/openssl
"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_install() {
	insinto /usr/share/g4linux
	doins fetch/g4-logo.txt fetch/g4-logo-narrow.txt desktop/Xresources system/models.txt art/welcome-g4.png
	# Software Update trusts G4 Linux's release key (forge/release-key.sh).
	if [[ -f system/g4linux-release.gpg ]]; then
		insinto /usr/share/g4linux/keys
		doins system/g4linux-release.gpg system/g4linux-release.asc
	fi
	insinto /usr/share/g4linux/sounds
	doins sounds/welcome.wav
	insinto /usr/share/g4linux/icons
	doins art/icons/*.png art/menu-g4.png
	# The Dock's pictures, and G4 Linux's own wallpapers (a personal build
	# adds the Mac's).
	insinto /usr/share/g4linux/icons/apps
	doins art/apps/dock/*.png
	insinto /usr/share/g4linux/wallpapers
	doins art/wallpapers/g4/*.jpg
	doins art/wallpapers/mac-wallpapers.list
	insinto /usr/share/g4linux/wallpapers/thumbs
	doins art/wallpapers/g4/thumbs/*.jpg
	if [[ -d art/wallpapers/g4/large ]]; then
		insinto /usr/share/g4linux/wallpapers/large
		doins art/wallpapers/g4/large/*.jpg
	fi
	insinto /usr/share/g4linux/system
	doins system/{os-release,nftables.rules,sudoers,zram-init.conf,dhcpcd.conf,iwd.conf,iwd.confd}
	insinto /usr/share/g4linux/windowmaker
	doins desktop/windowmaker/*
	# Mesa's settings (branding-10): glxgears without waiting for the refresh.
	insinto /usr/share/drirc.d
	newins desktop/drirc 90-g4linux.conf

	# The look: G4 Linux's GTK theme, its icon theme (the Mac's icons when a
	# personal build has them), and the Mac pointer by default.
	insinto /usr/share/themes/G4
	doins -r desktop/theme/.
	insinto /usr/share/icons/G4
	doins desktop/icons/G4/index.theme
	insinto /usr/share/icons/default
	doins desktop/icons/default/index.theme
	insinto /usr/share/icons/G4-Own
	doins desktop/icons/G4-Own/index.theme
	insinto /usr/share/icons/G4-Own/128x128/apps
	local icon
	for icon in art/apps/128/*.png; do
		newins "${icon}" "g4-${icon##*/}"
	done

	# /Applications, as on the Mac: a launcher for each program, and Utilities.
	insinto /Applications
	insopts -m0755
	doins desktop/applications/*.desktop
	insinto /Applications/Utilities
	doins desktop/applications/Utilities/*.desktop
	insopts -m0644
	insinto /etc/skel/.config/gtk-3.0
	newins desktop/gtk-bookmarks bookmarks

	# The sound driver each Mac needs (snd-powermac for those snd-aoa declines).
	newinitd system/g4-sound.initd g4-sound
	# X's graphics driver for this Mac's chip: nouveau, radeon or fbdev (g4-graphics).
	newinitd system/g4-graphics.initd g4-graphics
	newinitd system/g4-power.initd g4-power
	exeinto /usr/libexec/g4linux
	doexe fetch/fetch-info system/g4-setup system/g4-graphics
	dobin desktop/g4-session

	insinto /etc/xdg/fastfetch
	doins fetch/config.jsonc
	insinto /etc/gnutls
	newins system/gnutls.config config
	insinto /etc/sysctl.d
	newins system/sysctl.conf 90-g4linux.conf
	# Modules for every start: the laptops' thermal and fan controller.
	insinto /usr/lib/modules-load.d
	newins system/modules-load.conf g4linux.conf
	insinto /etc/polkit-1/rules.d
	# Before polkit's own 50-default.rules, whose admin rule (root) would answer first.
	newins system/polkit.rules 40-g4linux.rules
	insinto /etc/gtk-3.0
	doins desktop/settings.ini
	insinto /etc/xdg/xfce4/xfconf/xfce-perchannel-xml
	doins desktop/thunar-volman.xml desktop/thunar.xml
	# Thunar's "Open Terminal Here" and the like: G4 Linux's Terminal.
	insinto /usr/share/xfce4/helpers
	doins desktop/xfce4/g4-terminal.desktop
	insinto /etc/xdg/xfce4
	doins desktop/xfce4/helpers.rc
	insinto /etc/X11/xorg.conf.d
	doins desktop/20-g4-input.conf desktop/30-g4-fonts.conf
	# Text drawn as Mac OS X drew it on an LCD, and the desktop's fonts for any
	# program that asks for sans-serif or monospace.
	insinto /etc/fonts/conf.d
	doins desktop/fonts/11-g4-rendering.conf
	insinto /etc/bash/bashrc.d
	newins desktop/bashrc-fetch.sh 90-g4-fetch.sh
	insinto /etc/xdg
	doins desktop/mimeapps.list

	# New accounts start Audacious in its Winamp-style skinned look. The
	# registry is in an older format on purpose: Audacious then takes only the
	# on/off choices from it and rescans its plugins.
	insinto /etc/skel/.config/audacious
	doins desktop/audacious/config desktop/audacious/plugin-registry
	# qBittorrent with its search tab, and no tray icon (the menu bar has none).
	insinto /etc/skel/.config/qBittorrent
	doins desktop/qBittorrent.conf
	insinto /etc/skel/.config/vlc
	doins desktop/vlc/vlcrc
	# mpv for a G4: XVideo, no frame dropping, web video as H.264 up to 480p.
	insinto /etc/mpv
	doins desktop/mpv.conf
	# The screen saver blanks the screen and then turns it off, as a Mac's
	# does, rather than running animations a G4 pays for in battery; it asks
	# for the password to come back.
	insinto /etc/skel
	newins desktop/xscreensaver .xscreensaver
}

pkg_postinst() {
	elog "G4 Linux's settings for the parts of the system other packages own"
	elog "(services, locale, login screen, Window Maker) are applied by"
	elog "    /usr/libexec/g4linux/g4-setup --image"
	elog "which the system image runs once. Run it again to restore them."
}
