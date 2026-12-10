# The G4 Linux installer and the live CD's session.
EAPI=8

DESCRIPTION="G4 Linux's installer (velocity-install) and the live CD session"
SRC_URI="velocity-${P}.tar.gz"
S="${WORKDIR}/installer"
LICENSE="GPL-2"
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
	dosbin velocity-install
	# Installs the larger package sets from the iMac (bin/forge serve), and
	# starts their programs from the dock and menus (or offers to fetch them).
	dobin velocity-get velocity-run velocity-wifi-firmware velocity-update
	# The AirPort's firmware arrives by itself once any connection is up.
	insinto /lib/dhcpcd/dhcpcd-hooks
	newins wifi-firmware.dhcpcd-hook 70-velocity-wifi-firmware
	newinitd velocity-live.initd velocity-live
	insinto /usr/share/velocity/live
	doins live/{dock.conf,xinitrc,bash_profile,root_profile}
}
