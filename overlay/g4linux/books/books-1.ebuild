# Books: G4 Linux's e-book reader, in the spirit of the Mac's Books (g4-books). A library
# of the EPUBs and PDFs in ~/Books by their covers, with Reading Now (the book you're
# reading, and how far through) and the Library (all, books, PDFs, by author; search;
# sorted by recent, title or author). The reader lays EPUBs out itself with Pango, a page
# at a time (no web engine: a book opens in a fraction of a second and takes some
# megabytes): one page or two, or scrolling; text size, four fonts, White, Sepia, Gray
# and Night; contents, bookmarks, and the place kept. PDFs open in Pictures.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Books: G4 Linux's e-book reader and library, for EPUBs and PDFs"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/books"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	app-arch/libarchive:=
	dev-libs/libxml2:=
	dev-libs/glib:2
	x11-libs/pango
	x11-libs/cairo
"
# The faces the reader offers: P052 (Palatino), C059 (Century Schoolbook) and Nimbus
# Roman (Times), from URW's base 35; DejaVu Serif; and Inter. PDFs open in Pictures, and
# their covers on the shelf are drawn by MuPDF's mutool (which Pictures brings).
RDEPEND="${DEPEND}
	media-fonts/urw-fonts
	media-fonts/dejavu
	media-fonts/inter
	g4linux/pictures
	app-text/mupdf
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
