# Calculator: G4 Linux's calculator, in the spirit of the Mac's: Basic, Scientific and
# Programmer, a paper tape that prints and saves, and sums done in decimal, so 0.1 + 0.2
# is 0.3 (g4-calculator). In place of galculator.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Calculator: G4 Linux's calculator, basic, scientific or for programmers, with a paper tape"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/calculator"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
"
RDEPEND="${DEPEND}
	media-fonts/inter
	media-fonts/dejavu
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_test() {
	emake check
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
