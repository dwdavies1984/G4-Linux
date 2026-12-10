# G4 Linux's look: the rainbow G4 logo, the fetch, and later the splash and themes.
EAPI=8

DESCRIPTION="G4 Linux's artwork and look: the rainbow G4 fetch logo and its settings"
SRC_URI="velocity-${P}.tar.gz"
S="${WORKDIR}/branding"
LICENSE="GPL-2"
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
	insinto /usr/share/velocity
	doins fetch/g4-logo.txt
	insinto /etc/xdg/fastfetch
	doins fetch/config.jsonc
	exeinto /usr/libexec/velocity
	doexe fetch/fetch-info
}
