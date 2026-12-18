# Files: G4 Linux's file browser, as Catalina's Finder: icons, list, columns, gallery and
# Cover Flow, tabs, tags, Recents, the preview pane, Quick View and Get Info, every
# change to files made through GIO (g4-files). Its session copy (g4-files --daemon)
# draws the desktop: ~/Desktop's files and the disks plugged in, over g4-shell's wallpaper.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Files: G4 Linux's file browser, with icon, list, column, gallery and Cover Flow views"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/files"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	>=dev-libs/glib-2.70:2
	x11-libs/gtk+:3[X]
	x11-libs/cairo[X]
	x11-libs/libX11
	x11-libs/pango
	x11-libs/gdk-pixbuf:2[jpeg]
"
# Its own thumbnails and volume handling: no Tumbler or thunar-volman. mutool (mupdf)
# for a PDF's first page in Quick View and Gallery; jpegtran (libjpeg-turbo) to turn
# JPEGs without loss (Rotate Left). Markup (g4linux/pictures), Share > Mail
# (g4linux/mail) and Compress (g4linux/archive) are offered when those are installed.
RDEPEND="${DEPEND}
	gnome-base/gvfs[udisks]
	gnome-base/librsvg
	media-fonts/inter
	app-text/mupdf
	media-libs/libjpeg-turbo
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
