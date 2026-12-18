# Stickies: G4 Linux's sticky notes, in the spirit of the Mac's: small coloured notes on
# the desktop, with a bar to drag and fold them, Float on Top and see-through, kept as
# they're typed and back at the next login (g4-stickies, g4-stickies --login).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Stickies: G4 Linux's coloured notes on the desktop"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/stickies"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
"
RDEPEND="${DEPEND}"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
