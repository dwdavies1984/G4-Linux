# Microcode for the ATI Radeons in G4 laptops, which radeon loads to draw
# faster: R100 (Radeon 7500), R200 (Radeon 9000 and 9200) and R300 (Mobility
# Radeon 9600 and 9700). Three files from linux-firmware, not all 500 MB of it.
EAPI=8

DESCRIPTION="Radeon R100-R300 microcode, for the ATI graphics in G4 laptops"
HOMEPAGE="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git"
U="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/radeon"
SRC_URI="
	${U}/R100_cp.bin?h=${PV} -> radeon-R100_cp-${PV}.bin
	${U}/R200_cp.bin?h=${PV} -> radeon-R200_cp-${PV}.bin
	${U}/R300_cp.bin?h=${PV} -> radeon-R300_cp-${PV}.bin
"
S="${WORKDIR}"
LICENSE="linux-fw-redistributable"
SLOT="0"
KEYWORDS="ppc"

src_unpack() { :; }

src_install() {
	insinto /lib/firmware/radeon
	local chip
	for chip in R100 R200 R300; do
		newins "${DISTDIR}/radeon-${chip}_cp-${PV}.bin" "${chip}_cp.bin"
	done
}
