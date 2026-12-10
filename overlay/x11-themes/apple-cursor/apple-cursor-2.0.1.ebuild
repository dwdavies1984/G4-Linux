# The Mac's pointer for X, with its spinning wait wheel: an open-source
# recreation (macOS and macOS-White).
EAPI=8

DESCRIPTION="macOS-style X cursors, an open-source recreation"
HOMEPAGE="https://github.com/ful1e5/apple_cursor"
SRC_URI="https://github.com/ful1e5/apple_cursor/releases/download/v${PV}/macOS.tar.xz -> ${P}-macOS.tar.xz"
S="${WORKDIR}"
LICENSE="GPL-3"
SLOT="0"
KEYWORDS="ppc"

src_install() {
	# Many of the cursors are links to others: copy them as they are.
	mkdir -p "${ED}/usr/share/icons" || die
	cp -a macOS macOS-White "${ED}/usr/share/icons/" || die
}
