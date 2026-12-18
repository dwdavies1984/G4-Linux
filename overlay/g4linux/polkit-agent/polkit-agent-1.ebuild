# Password prompts: G4 Linux's polkit agent (g4-polkit-agent), in place of
# polkit-gnome's; new in G4 Linux 27. "Software Update wants to make changes. Enter
# your password to allow this.", as the Mac asks.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="G4 Linux's password prompt for administrators' tasks (a polkit agent)"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/polkit"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	sys-auth/polkit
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
