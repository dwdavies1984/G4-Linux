# Voice Memos: G4 Linux's voice recorder, in the spirit of the Mac's: record from the
# microphone (ALSA, through GStreamer) with the waveform drawn as it comes, then play,
# scrub, trim, rename and delete; Opus files in ~/Music/Voice Memos (g4-voicememos).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Voice Memos: G4 Linux's voice recorder, with a waveform, trim and Opus files"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/voicememos"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	media-libs/gstreamer:1.0
	media-libs/gst-plugins-base:1.0[alsa,ogg]
"
# (alsasrc, oggmux and the decoders are gst-plugins-base's; Opus encodes the voice, and
# Vorbis, also base's, stands in where Opus isn't there.)
RDEPEND="${DEPEND}
	media-plugins/gst-plugins-opus:1.0
	media-libs/gst-plugins-base:1.0[vorbis]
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
