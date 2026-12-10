# G4 Linux's menu bar and Dock (g4-shell) and its login screen (g4-login).
EAPI=8
inherit toolchain-funcs

DESCRIPTION="G4 Linux's menu bar, Dock, wallpaper chooser and login screen"
SRC_URI="velocity-${P}.tar.gz"
S="${WORKDIR}/shell"
LICENSE="GPL-2"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/cairo[X]
	x11-libs/libX11
	media-libs/alsa-lib
"
RDEPEND="${DEPEND}
	media-fonts/inter
	velocity/branding
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	dobin g4-shell g4-login g4-welcome
	insinto /usr/share/velocity/shell
	doins dock.conf menu.conf
}
