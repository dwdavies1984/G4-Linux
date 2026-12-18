# G4 Linux: everyday apps.
# apps-5 (G4 Linux 27): no duplicates of G4 Linux's own apps: Audacious and cmus (Music), mpv's window
# (Videos), MuPDF (Pictures), NetSurf (Browser), Geany (Text), Galculator (Calculator) and VLC
# (Videos; it was its own set, g4linux/media) go. mpv and MuPDF stay as Videos' and Pictures'
# engines. libdvdcss comes here, for DVDs in Videos. Torrents (Transmission) is an App Store add-on:
# its window needs GTK 4, a second toolkit (one stack on the disc); qBittorrent, like VLC, brought Qt 6.
# WeeChat (chat in a terminal) is an App Store add-on too, so the disc fits a CD-R.
EAPI=8

DESCRIPTION="G4 Linux's everyday apps beyond its own: chat, torrents, spelling, picture formats"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

RDEPEND="
	g4linux/desktop
	g4linux/music
	net-misc/yt-dlp
	media-libs/libdvdnav
	media-libs/libdvdcss
	app-dicts/myspell-en
	dev-lang/quickjs-ng
	media-libs/libavif
	media-libs/libheif
"
