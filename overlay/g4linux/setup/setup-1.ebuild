# Install G4 Linux and the Setup Assistant, new in G4 Linux 27. g4-installer is the live
# CD's installer, launched from its Dock: the steps down the left as the Mac's installers
# have them (Introduction, Licence, Destination, Installation, Summary), a face on
# g4-install (--probe, --answers), which still asks its own questions in text for Macs
# started with safe graphics. g4-setup-assistant asks, before the first login, for the
# region, keyboard (read from the Mac's own), Wi-Fi and the account, making the login
# keychain from its password (the g4-setup-assistant service, while the installer's
# /etc/g4linux/setup-pending is there); and after the welcome film, Light or Dark, the
# wallpaper and Help Improve G4 Linux. GTK 3 and GLib only: no new libraries.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="G4 Linux's graphical installer and Setup Assistant"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/setup"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	dev-libs/glib:2
	x11-libs/gtk+:3[X]
	x11-libs/libX11
"
# g4-install does the work; xinit and xauth start the assistant's X before the login
# window; setxkbmap tries the keyboard chosen; the keychain is made with g4-keychaind.
RDEPEND="${DEPEND}
	g4linux/installer
	g4linux/keychain
	x11-apps/setxkbmap
	x11-apps/xauth
	x11-apps/xinit
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
	newinitd g4-setup-assistant.initd g4-setup-assistant
}
