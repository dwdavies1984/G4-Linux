# Freedoom from its official release files. Gentoo's own package rebuilds the
# game data with tools that are masked on big-endian machines; the released
# WAD files are the same on every CPU, so G4 Linux installs those.
EAPI=8

DESCRIPTION="Freedoom: Phase 1 and 2, free game data for Doom engines"
HOMEPAGE="https://freedoom.github.io"
SRC_URI="https://github.com/freedoom/freedoom/releases/download/v${PV}/freedoom-${PV}.zip"
S="${WORKDIR}/freedoom-${PV}"
LICENSE="BSD"
SLOT="0"
KEYWORDS="ppc"

BDEPEND="app-arch/unzip"
RDEPEND="games-fps/chocolate-doom"

src_install() {
	insinto /usr/share/doom
	doins freedoom1.wad freedoom2.wad
	dodoc COPYING.txt CREDITS.txt CREDITS-MUSIC.txt NEWS.html README.html freedoom-manual-en.pdf
}
