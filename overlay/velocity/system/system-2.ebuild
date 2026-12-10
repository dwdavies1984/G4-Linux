# The base of a G4 Linux PowerBook: boot, hardware, networking, admin tools.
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
	net-vpn/wireguard-tools
	net-misc/openssh
	net-misc/curl
	dev-libs/openssl
	app-editors/nano
	app-editors/vim
	app-misc/tmux
	sys-process/htop
	app-portage/gentoolkit
	dev-vcs/git
	app-arch/unzip
	app-arch/7zip
	media-sound/alsa-utils
	dev-util/dialog
	velocity/branding
	velocity/claude-g4
	velocity/installer
	velocity/splash
"
