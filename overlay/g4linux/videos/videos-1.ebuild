# Videos: G4 Linux's video player, in the spirit of macOS 10.15's QuickTime Player, with a
# library in the spirit of its TV app (g4-videos). mpv does the work, through libmpv's
# render API, with options chosen for a G4 (one decoding thread, late frames dropped,
# H.264's costliest filtering skipped where it barely shows, libswscale's AltiVec for the
# colours). Where you stopped is kept; screen recordings on the Desktop are in the library;
# thumbnails go in the freedesktop.org cache that Files and Photos use.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Videos: G4 Linux's video player and library"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/videos"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/libX11
	media-video/mpv:=[libmpv,xv]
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
