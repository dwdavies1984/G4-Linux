# Notes: G4 Linux's notes, in the spirit of the Mac's: folders, a list of notes, and the
# note itself, with titles, headings, lists, checklists and pictures, kept in SQLite on
# the Mac and saved as you type (g4-notes).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Notes: G4 Linux's notes, with checklists and pictures, kept on the Mac"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/notes"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	dev-db/sqlite:3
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
