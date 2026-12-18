# The base of a G4 Linux PowerBook: boot, hardware, networking, admin tools.
# system-5: finding things on the local network by name (DNS-SD and .local, as Bonjour does):
# Avahi and nss-mdns, 1.8 MB installed, 0.2 MB of the disc. Printing finds printers with them
# (CUPS, the print dialog), and they serve whatever else looks for a Mac or a printer by name
# (ssh to a .local name, Help sessions, a future AirPlay or file sharing). Avahi only looks and
# says nothing about this Mac (no publishing: g4-setup's printing()); its glib and libevent are
# on the disc already.
# system-5 also: Bluetooth. BlueZ (bluetoothd, bluetoothctl) and bluez-alsa (headphones and
# speakers through ALSA); new with them: media-libs/sbc, the A2DP codec. Both start only on a
# Mac with an adapter (udev).
# system-4 (G4 Linux 27, on a CD-R): git (and Perl with it), Vim, tmux, htop, WireGuard's tools
# and gentoolkit move to the App Store; nano stays the editor, Activity Monitor shows processes.
# The kernel isn't asked for here: a Mac has one of two (sys-kernel/g4linux-kernel, or
# g4linux-kernel-smp on a dual Power Mac), named in its world file by g4-install and kept
# there by Software Update (/usr/libexec/g4linux/g4-kernel-flavour --keep).
EAPI=8

DESCRIPTION="G4 Linux: the base system for the G4 Macs"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

RDEPEND="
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
	net-dns/avahi
	sys-auth/nss-mdns
	net-wireless/b43-fwcutter
	net-firewall/nftables
	net-misc/openssh
	net-misc/curl
	dev-libs/openssl
	app-editors/nano
	app-arch/unzip
	app-arch/7zip
	media-sound/alsa-utils
	net-wireless/bluez
	media-sound/bluez-alsa
	dev-util/dialog
	g4linux/branding
	g4linux/claude-g4
	g4linux/installer
	g4linux/splash
	g4linux/wifi-firmware
"
