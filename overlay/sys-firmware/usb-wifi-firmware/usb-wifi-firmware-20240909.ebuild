# Firmware for the common USB Wi-Fi sticks whose makers allow it to be passed
# on (Ralink, Atheros, Realtek, MediaTek): a G4 whose AirPort has no firmware
# yet can get online with one. A few files from linux-firmware, not all of it.
EAPI=8

DESCRIPTION="Firmware for common USB Wi-Fi sticks, for getting a G4 online"
HOMEPAGE="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git"
U="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain"
SRC_URI="
	${U}/rt2870.bin?h=${PV} -> usb-wifi-rt2870.bin-${PV}
	${U}/ath9k_htc/htc_9271-1.4.0.fw?h=${PV} -> usb-wifi-ath9k_htc-htc_9271-1.4.0.fw-${PV}
	${U}/ath9k_htc/htc_7010-1.4.0.fw?h=${PV} -> usb-wifi-ath9k_htc-htc_7010-1.4.0.fw-${PV}
	${U}/carl9170-1.fw?h=${PV} -> usb-wifi-carl9170-1.fw-${PV}
	${U}/mediatek/mt7601u.bin?h=${PV} -> usb-wifi-mediatek-mt7601u.bin-${PV}
	${U}/rtlwifi/rtl8188eufw.bin?h=${PV} -> usb-wifi-rtlwifi-rtl8188eufw.bin-${PV}
	${U}/rtlwifi/rtl8192cufw.bin?h=${PV} -> usb-wifi-rtlwifi-rtl8192cufw.bin-${PV}
	${U}/rtlwifi/rtl8192cufw_TMSC.bin?h=${PV} -> usb-wifi-rtlwifi-rtl8192cufw_TMSC.bin-${PV}
	${U}/rtlwifi/rtl8192eu_nic.bin?h=${PV} -> usb-wifi-rtlwifi-rtl8192eu_nic.bin-${PV}
	${U}/rtlwifi/rtl8723bu_nic.bin?h=${PV} -> usb-wifi-rtlwifi-rtl8723bu_nic.bin-${PV}
	${U}/rtlwifi/rtl8188fufw.bin?h=${PV} -> usb-wifi-rtlwifi-rtl8188fufw.bin-${PV}
"
S="${WORKDIR}"
LICENSE="linux-fw-redistributable GPL-2 BSD"
SLOT="0"
KEYWORDS="ppc"

src_unpack() { :; }

# newfw PATH: install linux-firmware's PATH from its download.
newfw() {
	insinto "/lib/firmware/$(dirname "$1")"
	newins "${DISTDIR}/usb-wifi-${1//\//-}-${PV}" "$(basename "$1")"
}

src_install() {
	newfw rt2870.bin
	newfw ath9k_htc/htc_9271-1.4.0.fw
	newfw ath9k_htc/htc_7010-1.4.0.fw
	newfw carl9170-1.fw
	newfw mediatek/mt7601u.bin
	newfw rtlwifi/rtl8188eufw.bin
	newfw rtlwifi/rtl8192cufw.bin
	newfw rtlwifi/rtl8192cufw_TMSC.bin
	newfw rtlwifi/rtl8192eu_nic.bin
	newfw rtlwifi/rtl8723bu_nic.bin
	newfw rtlwifi/rtl8188fufw.bin
	# Older kernels ask for it at the top level.
	dosym mediatek/mt7601u.bin /lib/firmware/mt7601u.bin
}
