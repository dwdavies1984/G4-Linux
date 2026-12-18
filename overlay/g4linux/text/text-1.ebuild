# Text: G4 Linux's text editor, in the spirit of the Mac's: one window per document,
# plain text in a pleasant font, with syntax colours for code and settings (g4-text).
# It takes the place of XFCE's Mousepad.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Text: G4 Linux's plain-text editor, one window per document"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/text"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/gtksourceview:4
"
RDEPEND="${DEPEND}
	media-fonts/jetbrains-mono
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
}
