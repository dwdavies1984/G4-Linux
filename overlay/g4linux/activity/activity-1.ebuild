# Activity Monitor: G4 Linux's view of what the Mac is doing, in the spirit of the Mac's:
# every process with its processor, memory, energy and disk use, sortable and searchable;
# the processor, memory, energy (battery, Energy Saver, clocks), disks and network below;
# Inspect, Quit and Force Quit (g4-activity). Another user's process is quit through
# pkexec and a small helper that signals only a process it has checked. In place of htop
# in a Terminal window.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Activity Monitor: G4 Linux's processes, processor, memory, energy, disks and network"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/activity"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
"
RDEPEND="${DEPEND}
	sys-auth/polkit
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
