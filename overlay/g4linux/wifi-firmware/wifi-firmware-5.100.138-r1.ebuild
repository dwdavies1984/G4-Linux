# The AirPort Extreme's firmware (Broadcom's, for the b43 driver), carried switched
# off: the installer, or the Wi-Fi menu's "Turn On Wi-Fi", puts it in place when the
# Mac's owner says yes (g4-wifi-firmware). It is cut from Broadcom's driver with
# b43-fwcutter, as Gentoo's sys-firmware/b43-firmware does.
EAPI=8

DESCRIPTION="Broadcom's firmware for the AirPort Extreme (b43), turned on when its owner says yes"
HOMEPAGE="https://wireless.docs.kernel.org/en/latest/en/users/drivers/b43.html"
SRC_URI="https://sources.openwrt.org/broadcom-wl-${PV}.tar.bz2"
S="${WORKDIR}/broadcom-wl-${PV}"
LICENSE="Broadcom"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="mirror binchecks strip"

BDEPEND="net-wireless/b43-fwcutter"

src_install() {
	local d=/usr/share/g4linux/wifi-firmware
	mkdir -p "${ED}${d}" || die
	b43-fwcutter -w "${ED}${d}" linux/wl_apsta.o || die
	# b43-fwcutter makes its folder root's alone (0750): readable by all, as firmware is,
	# so the menu bar (as its owner) can see Wi-Fi's firmware is in place. (r1)
	chmod -R u=rwX,go=rX "${ED}${d}" || die
	[[ -e ${ED}${d}/b43/ucode5.fw ]] || die "no firmware for the BCM4306"
}
