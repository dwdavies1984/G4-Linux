# What is not G4 Linux's to publish, for a personal build only: Apple's
# wallpapers, icons and San Francisco fonts, and Broadcom's Wi-Fi firmware.
# Made from personal/ by forge/overlay.sh; never in a public release, whose
# image check refuses it.
EAPI=8
inherit font xdg-utils

DESCRIPTION="A personal G4 Linux's extras: Apple's wallpapers, icons and fonts, Wi-Fi firmware"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/personal"
LICENSE="all-rights-reserved"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror bindist strip"

RDEPEND="
	sys-firmware/b43-firmware
	g4linux/branding
"

pkg_nofetch() {
	einfo "${A} is made from the personal/ folder of a G4 Linux source tree by forge/overlay.sh."
}

src_install() {
	# The Mac's wallpapers, beside G4 Linux's own.
	insinto /usr/share/g4linux/wallpapers
	doins wallpapers/*.jpg
	insinto /usr/share/g4linux/wallpapers/thumbs
	doins wallpapers/thumbs/*.jpg
	insinto /usr/share/g4linux/wallpapers/large
	doins wallpapers/large/*.jpg
	# The chooser shows these instead of G4 Linux's abstract wallpapers.
	insinto /usr/share/g4linux/wallpapers
	doins wallpapers/hidden.list

	# The Mac's icons: the G4-Mac theme (G4 Linux's icon theme prefers it),
	# the Dock's pictures, and each G4 laptop for "About This PowerBook".
	insinto /usr/share/icons
	doins -r icons/G4-Mac
	insinto /usr/share/g4linux/icons/mac
	doins icons/dock/*.png
	insinto /usr/share/g4linux/icons/models
	doins icons/models/*.png

	# San Francisco, wherever the desktop asks for Inter or JetBrains Mono.
	insinto /usr/share/fonts/apple-sf
	doins fonts/*.ttf
	insinto /etc/fonts/conf.d
	doins fonts/90-g4-mac-fonts.conf
}

pkg_postinst() {
	font_pkg_postinst
	xdg_icon_cache_update
}

pkg_postrm() {
	font_pkg_postrm
	xdg_icon_cache_update
}
