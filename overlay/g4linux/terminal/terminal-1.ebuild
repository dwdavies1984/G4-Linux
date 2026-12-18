# Terminal: G4 Linux's terminal, in the spirit of the Mac's: profiles, tabs, and the
# options of xfce4-terminal that G4 Linux uses, so it can stand in for it (g4-terminal).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Terminal: G4 Linux's terminal, with profiles, tabs and a Mac's shortcuts"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/terminal"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/vte:2.91
"
RDEPEND="${DEPEND}
	media-fonts/jetbrains-mono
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
