# Pictures: G4 Linux's picture viewer, in the spirit of the Mac's: the pictures in a
# folder one after another, zoom, rotate, full screen and slideshows, Info with the
# camera's details (g4-pictures). In place of Ristretto.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Pictures: G4 Linux's picture viewer, with slideshows and the camera's details"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/pictures"
LICENSE="GPL-2"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/gdk-pixbuf:2[gif,jpeg,tiff]
	media-libs/libexif
"
RDEPEND="${DEPEND}
	gnome-base/librsvg:2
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
