# G4 Linux: everyday apps.
EAPI=8

DESCRIPTION="G4 Linux's everyday apps: music, video, PDFs, chat, Doom and more"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

RDEPEND="
	velocity/desktop
	media-sound/audacious
	media-plugins/audacious-plugins
	media-sound/cmus
	media-video/mpv
	net-misc/yt-dlp
	media-libs/libdvdnav
	app-text/mupdf
	net-irc/weechat
	games-fps/chocolate-doom
	velocity/freedoom
	www-client/netsurf
	dev-util/geany
	sci-calculators/galculator
	app-dicts/myspell-en
	dev-lang/quickjs-ng
	net-p2p/qbittorrent
	media-libs/libavif
	media-libs/libjxl
	media-libs/libheif
"
