# G4 Linux's boot screen: the rainbow G4 fills with colour as the PowerBook starts.
EAPI=8

inherit toolchain-funcs

DESCRIPTION="G4 Linux's boot screen: the G4 fills with colour as the services start"
SRC_URI="velocity-${P}.tar.gz"
S="${WORKDIR}/splash"
LICENSE="GPL-2 CC-BY-SA-4.0"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror test"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}" velocity-splash
}

src_install() {
	emake DESTDIR="${D}" PREFIX="${EPREFIX}/usr" install
	newinitd velocity-splash.initd velocity-splash
}
