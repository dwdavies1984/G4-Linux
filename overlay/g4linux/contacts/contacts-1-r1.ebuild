# Contacts: G4 Linux's address book, in the spirit of the Mac's (macOS 10.15's): groups,
# the people with search, and the card (picture, name, company, phones, emails,
# addresses, birthday, notes), edited in place; vCards kept in step with iCloud,
# Fastmail and other CardDAV servers (g4-contacts). Mail reads the same folders, or
# asks g4-contacts --emails. The tarball carries apps/dav, shared with Calendar.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Contacts: G4 Linux's address book, with CardDAV sync"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/contacts"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
IUSE="keyring"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	net-libs/libsoup:3.0
	dev-libs/libxml2:=
	keyring? ( app-crypt/libsecret )
"
RDEPEND="${DEPEND}
	net-libs/glib-networking
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" LIBSECRET=$(usex keyring 1 0)
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
