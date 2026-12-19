# Mednafen, from the App Store, with g4-play to open its games: Mednafen has no window of
# its own to choose a game from, so g4-play's Open window does, one filter for each machine.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="Mednafen's games, opened from an Open window (g4-play)"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/play"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="x11-libs/gtk+:3[X]"
RDEPEND="${DEPEND}
	games-emulation/mednafen
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	dobin g4-play
	insinto /Applications
	insopts -m0755
	doins Mednafen.desktop
}
