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
	# Software Update's choice of release (update.json's lines and "from"), and a year's
	# release in place: prepared as the Mac runs, installed at a restart with the previous
	# system kept to go back to, checked as the new one starts (docs/park/major-updates.md).
	exeinto /usr/libexec/g4linux
	doexe g4-update-pick g4-major g4-migrate
	insinto /usr/libexec/g4linux
	doins migrate-lib.sh
	keepdir /usr/libexec/g4linux/migrate.d/user
	if [[ -d migrate.d ]]; then
		exeinto /usr/libexec/g4linux/migrate.d
		find migrate.d -maxdepth 1 -name '*.sh' -exec doexe {} + || die
		if [[ -d migrate.d/user ]]; then
			exeinto /usr/libexec/g4linux/migrate.d/user
			find migrate.d/user -maxdepth 1 -name '*.sh' -exec doexe {} + || die
		fi
	fi
	newinitd g4-update-boot.initd g4-update-boot
	exeinto /etc/grub.d
	doexe 45_g4linux_update
	# Software from G4 Linux's repository: g4 search, install, remove, upgrade.
	dobin g4
	# Everything needed to find a hardware problem, in one file (and sent, if asked).
	dobin g4-report
	# Which of the two kernels a Mac needs (one processor, or two): for g4-install,
	# Software Update and GRUB's menu.
	exeinto /usr/libexec/g4linux
	doexe g4-kernel-flavour
	# The AirPort's firmware arrives by itself once any connection is up.
	insinto /lib/dhcpcd/dhcpcd-hooks
	newins wifi-firmware.dhcpcd-hook 70-g4-wifi-firmware
	newinitd g4-live.initd g4-live
	insinto /usr/share/g4linux/live
	doins live/{dock.conf,root_profile}
}
