# Calendar: G4 Linux's calendar, in the spirit of the Mac's (macOS 10.15's): Day, Week,
# Month and Year, events made by dragging, repeats and alerts, time zones done right,
# and calendars kept in step with iCloud, Fastmail and other CalDAV servers (g4-calendar).
# Its helper, g4-calendar --daemon (started with the session), gives Calendar's and
# Reminders' alerts and syncs in the background. The tarball carries apps/dav, the
# CalDAV/CardDAV code it shares with Contacts.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Calendar: G4 Linux's calendar, with CalDAV sync and alerts"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/calendar"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
IUSE="keyring"
RESTRICT="fetch mirror"

# (libical reads the system's time zones, sys-libs/timezone-data; libsoup's HTTPS
# comes from glib-networking. keyring: passwords in a Secret Service keyring, where
# one runs, rather than in a file only the person can read.)
DEPEND="
	x11-libs/gtk+:3[X]
	dev-libs/libical:=
	net-libs/libsoup:3.0
	dev-libs/libxml2:=
	g4linux/reminders
	keyring? ( app-crypt/libsecret )
"
RDEPEND="${DEPEND}
	net-libs/glib-networking
	sys-libs/timezone-data
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" AR="$(tc-getAR)" OBJCOPY="$(tc-getOBJCOPY)" PKG_CONFIG="$(tc-getPKG_CONFIG)" \
		LIBSECRET=$(usex keyring 1 0)
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
