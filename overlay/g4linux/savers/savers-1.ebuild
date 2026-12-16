# Screen savers: G4 Linux's own, for its lock screen (g4linux/lock); new in G4 Linux 27.
# Aurora, Tasman, Southern Cross and Glass G4 show off the GeForce FX and Radeon chips
# of the G4 laptops in OpenGL 1.3 (with a gentle cairo version where there's no 3D);
# Photos pans and zooms through the Pictures folder. Each is a program in
# /usr/libexec/g4linux/savers with a NAME.saver description, as apps/lock/SAVERS.md says.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="G4 Linux's own screen savers: Aurora, Tasman, Southern Cross, Glass G4 and Photos"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/savers"
LICENSE="GPL-2"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/libX11
	media-libs/libglvnd[X]
	x11-libs/cairo[X]
	x11-libs/gdk-pixbuf:2[jpeg]
	dev-libs/glib:2
"
RDEPEND="${DEPEND}
	g4linux/lock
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
