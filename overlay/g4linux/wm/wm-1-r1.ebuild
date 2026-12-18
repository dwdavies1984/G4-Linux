# g4-wm: G4 Linux's own window manager, new in G4 Linux 27, in place of Window Maker:
# Mac OS X's frames (traffic lights, round top corners, shaped so they look right with
# or without the compositor), workspaces, the Dock's minimising, full screen and zoom,
# snapping and tiling (edges, corners, Command-Option keys, shared edges resized together),
# and the ICCCM and EWMH. Xlib, cairo and pango; no GTK.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="g4-wm: G4 Linux's window manager, with Mac OS X-style frames"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/wm"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	dev-libs/glib:2
	x11-libs/libX11
	x11-libs/libXext
	x11-libs/libXinerama
	x11-libs/libXrandr
	x11-libs/libXfixes
	x11-libs/libXcursor
	x11-libs/cairo[X]
	x11-libs/pango
"
# The title bar's font.
RDEPEND="${DEPEND}
	media-fonts/inter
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
