# Pictures: G4 Linux's picture viewer, in the spirit of the Mac's Preview: the pictures in
# a folder one after another, zoom, rotate, full screen and slideshows, Info with the
# camera's details (g4-pictures). In place of Ristretto, and of MuPDF's viewer: PDFs open
# in it as Preview shows them (thumbnails, contents, search, copying text, printing).
# Markup on pictures and PDFs: draw, highlight, shapes, text, signatures, crop, turn and
# size; PDFs get real annotations, a JPEG only turned is turned losslessly (jpegtran).
# pictures-2: the PDF part, a module of its own (MuPDF) loaded only when a PDF is opened,
# so looking at photos costs no more than before; and Markup.
EAPI=8
inherit multilib toolchain-funcs xdg

DESCRIPTION="Pictures: G4 Linux's picture and PDF viewer, with slideshows and Markup"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/pictures"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/gdk-pixbuf:2[gif,jpeg,tiff]
	media-libs/libexif
	app-text/mupdf:=
	dev-libs/glib:2
"
RDEPEND="${DEPEND}
	gnome-base/librsvg:2
	media-libs/libjpeg-turbo
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" LIBDIR="/usr/$(get_libdir)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr LIBDIR="/usr/$(get_libdir)" install
}
