# claude-g4: G4 Linux's own Claude client.
EAPI=8

inherit toolchain-funcs

DESCRIPTION="Talk to Claude from a terminal: a small agent client written in C"
SRC_URI="${P}.tar.gz"
S="${WORKDIR}/${PN}"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror test"

DEPEND="
	dev-libs/cJSON
	net-misc/curl[ssl]
	sys-libs/readline:=
"
RDEPEND="${DEPEND}
	app-shells/bash
"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}"
}

src_install() {
	emake DESTDIR="${D}" PREFIX="${EPREFIX}/usr" install
	[[ -f README.md ]] && dodoc README.md
}
