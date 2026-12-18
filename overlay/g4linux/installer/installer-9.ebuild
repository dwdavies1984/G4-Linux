# The G4 Linux installer and the live CD's session.
# 9: the live CD logs in through the login screen (g4-dm's autologin=), not startx.
# 8: the live CD opens Terminal, Files and Music, G4 Linux's own.
EAPI=8

DESCRIPTION="G4 Linux's installer (g4-install) and the live CD session"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/installer"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

RDEPEND="
	app-admin/sudo
	net-misc/curl
	sys-apps/iproute2
	dev-util/dialog
	net-misc/rsync
	sys-apps/powerpc-utils
	sys-apps/util-linux
	sys-block/parted
	sys-boot/grub[grub_platforms_ieee1275]
	sys-fs/e2fsprogs
	sys-fs/hfsutils
	net-wireless/b43-fwcutter
	app-crypt/gnupg
	app-arch/bzip2
	x11-terms/xterm
"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_install() {
	dosbin g4-install
	# Installs the larger package sets from the iMac (bin/forge serve), and
	# starts their programs from the dock and menus (or offers to fetch them).
	dobin g4-get g4-run g4-wifi-firmware g4-update
	# Software from G4 Linux's repository: g4 search, install, remove, upgrade.
	dobin g4
	# Everything needed to find a hardware problem, in one file (and sent, if asked).
	dobin g4-report
	# The AirPort's firmware arrives by itself once any connection is up.
	insinto /lib/dhcpcd/dhcpcd-hooks
	newins wifi-firmware.dhcpcd-hook 70-g4-wifi-firmware
	newinitd g4-live.initd g4-live
	insinto /usr/share/g4linux/live
	doins live/{dock.conf,root_profile}
}
