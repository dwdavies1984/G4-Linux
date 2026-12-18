# Activity Monitor: G4 Linux's view of what the Mac is doing, in the spirit of the Mac's:
# every process with its processor, memory, energy and disk use, sortable and searchable;
# the processor, memory, energy (battery, Energy Saver, clocks), disks and network below;
# Inspect, Quit and Force Quit (g4-activity). Another user's process is quit through
# pkexec and a small helper that signals only a process it has checked. In place of htop
# in a Terminal window.
# 1-r2: the AltiVec meter knows the 7400 and 7410's events too (keyed on the PVR); where Linux
# can't count them (it has no 7400 counter driver yet) it says "Not available on this G4".
# 1-r1: All Processes at first (a choice is kept once made); a process that can't be dumped
# shown as its real user, not root; and AltiVec: how hard the
# vector unit is working, as a graph beside the CPU load and a % AltiVec column, from the
# G4's own counters through g4-activity-altivec (run only while the window is open).
# Counting every process needs CAP_PERFMON (perf_event_paranoid stays 2): a file capability
# on the helper, nothing set-user-ID. It opens its counters, then gives up every capability
# before it reads anything. The capability is an xattr (security.capability): the kernel
# keeps those on the CD's squashfs and on ext4 (CONFIG_SQUASHFS_XATTR, CONFIG_EXT4_FS_SECURITY),
# and the image, the CD and g4-install copy them (rsync -X). Where it is missing (a
# filesystem without them), the helper counts the person's own processes only.
EAPI=8
inherit fcaps toolchain-funcs xdg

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

# (fcaps: setcap, and a warning, not a fallback, where the filesystem can't keep it.)
FILECAPS=( cap_perfmon usr/libexec/g4linux/g4-activity-altivec )

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}

pkg_postinst() {
	fcaps_pkg_postinst
	xdg_pkg_postinst
}
