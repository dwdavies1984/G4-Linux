# Photos: G4 Linux's photo library, as macOS 10.15's (g4-photos): Years, Months, Days and
# All Photos, favourites, albums, Recently Deleted (the Trash), Import from a camera's card
# (new ones only), one photo at a time with Info, lossless Rotate, and a slideshow. The
# pictures stay where they are in ~/Pictures; an index of them is kept in SQLite.
# Thumbnails go in the freedesktop.org cache that Files uses too.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Photos: G4 Linux's photo library"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/photos"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

# (jpegtran, for turning a JPEG without loss, comes with libjpeg-turbo.)
DEPEND="
	x11-libs/gtk+:3[X]
	dev-db/sqlite:3
	media-libs/libjpeg-turbo:=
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
