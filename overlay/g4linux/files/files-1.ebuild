# Files: G4 Linux's file browser, in the spirit of Leopard's: icons, list, columns and
# covers, Quick View and Get Info, every change to files made through GIO (g4-files).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Files: G4 Linux's file browser, with icon, list, column and cover views"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/files"
LICENSE="GPL-2"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	>=dev-libs/glib-2.70:2
	x11-libs/gtk+:3[X]
	x11-libs/cairo[X]
	x11-libs/pango
	x11-libs/gdk-pixbuf:2[jpeg]
"
# Its own thumbnails and volume handling: no Tumbler or thunar-volman. mutool (mupdf)
# for a PDF's first page in Quick View.
RDEPEND="${DEPEND}
	gnome-base/gvfs[udisks]
	gnome-base/librsvg
	media-fonts/inter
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
