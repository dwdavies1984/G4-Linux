# G4 Linux: VLC, built after the rest because of its Qt 6 interface.
EAPI=8

DESCRIPTION="G4 Linux's VLC media player, with DVD menus and skins"
LICENSE="metapackage"
SLOT="0"
KEYWORDS="ppc"

RDEPEND="
	velocity/desktop
	>=media-video/vlc-3.0.24[gui,skins,dvd]
	media-libs/libdvdcss
"
