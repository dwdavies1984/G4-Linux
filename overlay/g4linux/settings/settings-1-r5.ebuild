# System Settings: G4 Linux's own settings app (g4-settings), new in G4 Linux 27, after
# Mac OS X 10.15's: Show All's grid of panes, each opened in place with back and
# forward. Desktop & Dock, Displays, Sound, Keyboard & Trackpad, Energy Saver, Lock
# Screen, Users & Login, Wi-Fi, Date & Time and Software Update, each reading and
# writing the settings files the desktop already uses. g4-settingsd applies at each
# login what X forgets (g4-session starts it); what needs root goes through pkexec to
# g4-settings-helper, whose polkit actions are one for each task. libg4-appearance, a
# GTK 3 module g4-settingsd names in Gtk/Modules, switches Light and Dark in every GTK
# program without it reading its theme again.
# r4: Printers & Scanners, CUPS's printers and those nearby, in a module of its own
# (g4-settings-printers.so) so CUPS's library loads only when the pane is opened.
# r4 also: a Bluetooth pane (on and off, the devices paired and those nearby: pair, connect,
# disconnect, remove, their batteries; pairing's questions as sheets, through its own BlueZ agent
# in GLib's D-Bus), and Sound lists Bluetooth headphones and speakers, the output following them
# as they connect (g4-settingsd, over bluez-alsa's D-Bus). Nothing new to link: GIO is GLib's.
# r5: in Dark, g4-settingsd gives GTK programs the G4-Dark icons (icons-1-r6: WhiteSur's small
# action and place icons drawn light) and G4's in Light, switching them as it does the theme.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="System Settings: G4 Linux's settings app, with its login-time applier and root helper"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/settings"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	dev-libs/glib:2
	media-libs/alsa-lib
	net-print/cups
	x11-libs/gtk+:3[X]
	x11-libs/libX11
	x11-libs/libXi
	x11-libs/libXrandr
	x11-libs/libxkbfile
"
# pkexec and polkit for the helper; passwd and usermod (shadow); elogind for the
# backlight; XKB's rules for the layouts; Adwaita's symbols for the panes' pictures.
RDEPEND="${DEPEND}
	media-fonts/inter
	sys-apps/shadow
	sys-auth/elogind
	sys-auth/polkit
	x11-misc/xkeyboard-config
	x11-themes/adwaita-icon-theme
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	# (LIBDIR here too: g4-settingsd looks for libg4-appearance there)
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" PREFIX=/usr LIBEXECDIR=/usr/libexec \
		LIBDIR="/usr/$(get_libdir)"
}

src_install() {
	# (The polkit policy names the helper at /usr/libexec/g4-settings-helper.)
	# (libg4-appearance goes where GTK 3 looks for modules: /usr/lib*/gtk-3.0/modules.)
	emake DESTDIR="${D}" PREFIX=/usr LIBEXECDIR=/usr/libexec LIBDIR="/usr/$(get_libdir)" install
}
