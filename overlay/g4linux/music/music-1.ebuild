# Music: G4 Linux's music player, in the spirit of iTunes 7: songs, albums, a cover
# view drawn with OpenGL 1.x, and internet radio (g4-music).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Music: G4 Linux's music player, with a cover view and internet radio"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/music"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	media-libs/gstreamer:1.0
	media-libs/gst-plugins-base:1.0
	media-libs/taglib
	dev-libs/json-glib
	net-libs/libsoup:3.0
	media-libs/libglvnd[X]
"
# (FFmpeg's decoders, gst-plugins-libav, play mp3, aac, alac, flac and wma too; cdparanoia
# reads audio CDs, and opus, vorbis, lame and flac encode them when a CD is imported;
# gst-plugins-ugly's ASF demuxer opens WMA.)
RDEPEND="${DEPEND}
	media-plugins/gst-plugins-soup:1.0
	media-plugins/gst-plugins-libav:1.0
	media-plugins/gst-plugins-opus:1.0
	media-plugins/gst-plugins-cdparanoia:1.0
	media-plugins/gst-plugins-lame:1.0
	media-plugins/gst-plugins-flac:1.0
	media-libs/gst-plugins-ugly:1.0
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
