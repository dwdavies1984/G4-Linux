# G4 Linux's web browser: WebKitGTK in a small GTK 3 window, tuned for the G4.
EAPI=8

inherit toolchain-funcs xdg

DESCRIPTION="G4 Linux's web browser: WebKitGTK with tabs, an ad and tracker blocker and G4 tuning"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/browser"
# The blocker's lists are EasyList's and EasyPrivacy's (browser/blocklist/LICENSE).
LICENSE="GPL-2+ || ( GPL-3 CC-BY-SA-3.0 )"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror test"

# libsoup is WebKit's own (the public suffix list; Reader's fetches); libxml2 is WebKit's
# too, and Calendar's and Contacts' (Reader parses pages with it).
DEPEND="
	net-libs/webkit-gtk:4.1
	net-libs/libsoup:3.0
	dev-libs/libxml2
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

# The blocker's lists are compiled here, once, by the WebKit the browser runs with (a G4
# would take minutes at first launch). WebKit writes them in the CPU's byte order, so
# this has to run as PowerPC code: in the build root, under qemu, about two minutes.
# A newer WebKit later is fine: the browser has it compile them again for itself.
src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}" \
		g4-browser compile-blocklists
	HOME="${T}" XDG_CACHE_HOME="${T}/cache" emake filters
}

src_install() {
	emake DESTDIR="${D}" PREFIX="${EPREFIX}/usr" install
}
