# Font Book: G4 Linux's fonts, in the spirit of the Mac's Font Book (g4-fontbook). Every
# outline font fontconfig knows, by family and style: All Fonts, the computer's, yours,
# English and Fixed Width; Sample, Repertoire (every character), Custom and Info (the
# font's own names, kind, languages, version, designer and copyright). Fonts installed
# for you (~/.local/share/fonts) with + or by dropping them on the window or opening a
# font file, and removed to the Trash; any font turned off and on for every program (a
# fontconfig <rejectfont> of its own), except those G4 Linux draws itself with.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Font Book: G4 Linux's fonts, to see, install, remove and turn off"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/fontbook"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/pango
	media-libs/fontconfig
	media-libs/freetype:2
	dev-libs/glib:2
"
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
