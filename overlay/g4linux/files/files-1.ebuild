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
	x11-libs/gtk+:3[X]
	dev-libs/glib:2
	media-libs/libglvnd[X]
"
RDEPEND="${DEPEND}
	gnome-base/gvfs
	xfce-base/tumbler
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
