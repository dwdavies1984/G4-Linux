# The base of a G4 Linux PowerBook: boot, hardware, networking, admin tools.
# system-4 (G4 Linux 27, on a CD-R): git (and Perl with it), Vim, tmux, htop, WireGuard's tools
# and gentoolkit move to the App Store; nano stays the editor, Activity Monitor shows processes.
EAPI=8

DESCRIPTION="G4 Linux: the base system for the PowerBook G4"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

RDEPEND="
	sys-kernel/g4linux-kernel
	app-admin/sudo
	app-admin/sysklogd
	sys-process/cronie
	net-misc/chrony
	sys-apps/powerpc-utils
	sys-apps/pciutils
	sys-apps/usbutils
	app-laptop/pbbuttonsd
	sys-block/zram-init
	sys-block/parted
	sys-fs/hfsutils
	sys-fs/hfsplusutils
	sys-fs/dosfstools
	sys-fs/exfatprogs
	sys-fs/ntfs3g
	sys-boot/grub
	net-wireless/iwd
	net-misc/dhcpcd
	net-wireless/b43-fwcutter
	net-firewall/nftables
	net-misc/openssh
	net-misc/curl
	dev-libs/openssl
	app-editors/nano
	app-arch/unzip
	app-arch/7zip
	media-sound/alsa-utils
	dev-util/dialog
	g4linux/branding
	g4linux/claude-g4
	g4linux/installer
	g4linux/splash
	g4linux/wifi-firmware
"
