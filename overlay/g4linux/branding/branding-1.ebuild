# G4 Linux's look: the rainbow G4 logo, the fetch, and later the splash and themes.
EAPI=8

DESCRIPTION="G4 Linux's artwork and look: the rainbow G4 fetch logo and its settings"
SRC_URI="g4-${P}.tar.gz"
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
	insinto /usr/share/g4linux
	doins fetch/g4-logo.txt
	insinto /etc/xdg/fastfetch
	doins fetch/config.jsonc
	exeinto /usr/libexec/g4linux
	doexe fetch/fetch-info
}
