# Disk Utility: G4 Linux's disk tool, after Catalina's: erase and format (MS-DOS FAT32,
# ExFAT, Mac OS Extended, ext4; MBR, GUID or Apple Partition Map), partition removable
# disks, First Aid, burn discs at a chosen (slow) speed and verify them, restore an image
# to a USB stick (a G4 Linux start-up stick), and disk images (g4-diskutil). Through
# udisks, and a narrow root helper run by pkexec; never the disk G4 Linux runs from.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Disk Utility: erase, partition and check disks, burn discs, make start-up sticks"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/diskutil"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	>=dev-libs/glib-2.70:2
	x11-libs/gtk+:3[X]
	sys-fs/udisks:2
"
# The helper's tools: parted, mkfs and fsck for each format (diskdev_cmds for Mac OS
# Extended), cdrskin (libburn) and xorriso (libisoburn) for discs and ISO images.
RDEPEND="${DEPEND}
	sys-auth/polkit
	sys-apps/util-linux
	sys-block/parted
	sys-fs/dosfstools
	sys-fs/exfatprogs
	sys-fs/e2fsprogs
	sys-fs/hfsutils
	sys-fs/diskdev_cmds
	dev-libs/libburn
	dev-libs/libisoburn
	media-fonts/inter
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" all
}

src_install() {
	# The polkit policy names the helper at /usr/libexec/g4-diskutil-helper.
	emake DESTDIR="${D}" PREFIX=/usr LIBEXECDIR=/usr/libexec install
}
