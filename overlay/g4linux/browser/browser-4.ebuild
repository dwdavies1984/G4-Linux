# G4 Linux's web browser: WebKitGTK in a small GTK 3 window, tuned for the G4.
EAPI=8

inherit toolchain-funcs xdg

DESCRIPTION="G4 Linux's web browser: WebKitGTK with tabs, an ad blocker and G4 tuning"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/browser"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror test"

DEPEND="
	net-libs/webkit-gtk:4.1
	x11-libs/gtk+:3
"
# The plug-ins play the web's sound and video: MP3, AAC, H.264, VP9 and the rest.
RDEPEND="${DEPEND}
	media-libs/gst-plugins-good:1.0
	media-plugins/gst-plugins-libav:1.0
	x11-libs/libnotify
	media-video/mpv
	net-misc/yt-dlp
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}"
}

src_install() {
	emake DESTDIR="${D}" PREFIX="${EPREFIX}/usr" install
}
