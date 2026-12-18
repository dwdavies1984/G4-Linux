# Radio, from the App Store: internet radio from around the world, light enough for
# any G4 (g4-radio). Its stations come from radio-browser.info.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="Radio: internet radio from around the world, light enough for any G4"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/radio"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	media-libs/gstreamer:1.0
	dev-libs/json-glib
	net-libs/libsoup:3.0
"
RDEPEND="${DEPEND}
	media-libs/gst-plugins-base:1.0
	media-plugins/gst-plugins-soup:1.0
	media-plugins/gst-plugins-libav:1.0
	media-plugins/gst-plugins-opus:1.0
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	dobin g4-radio
	insinto /usr/share/g4linux/menu.d
	newins menu.conf radio.conf
	insinto /Applications
	insopts -m0755
	doins Radio.desktop
}
