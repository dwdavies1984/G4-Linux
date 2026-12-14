# G4 Linux: everyday apps.
# apps-4: Music, G4 Linux's own player with a cover view and radio (Audacious stays, for tracker and game music).
EAPI=8

DESCRIPTION="G4 Linux's everyday apps: music, video, PDFs, chat and more"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

RDEPEND="
	g4linux/desktop
	g4linux/music
	media-sound/audacious
	media-plugins/audacious-plugins
	media-sound/cmus
	media-video/mpv
	net-misc/yt-dlp
	media-libs/libdvdnav
	app-text/mupdf
	net-irc/weechat
	www-client/netsurf
	dev-util/geany
	sci-calculators/galculator
	app-dicts/myspell-en
	dev-lang/quickjs-ng
	net-p2p/qbittorrent
	media-libs/libavif
	media-libs/libheif
"
