# Copyright 1999-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux's QuakeSpasm (not in Gentoo): the Quake engine as it was, with modern fixes, on
# SDL2 and OpenGL 1 (fast on the GeForce FX and the Radeon 9000/9200), big-endian clean. It
# comes with the shareware episode (games-fps/quake1-demodata), so it plays at once; the full
# game's files go in ~/.quakespasm/id1.

EAPI=8

inherit desktop toolchain-funcs

DESCRIPTION="The Quake engine, close to the original, with modern fixes"
HOMEPAGE="https://quakespasm.sourceforge.net/"
SRC_URI="https://downloads.sourceforge.net/project/quakespasm/Source/${P}.tar.gz"
S="${WORKDIR}/${P}/Quake"

LICENSE="GPL-2"
SLOT="0"
KEYWORDS="~ppc"

DEPEND="
	media-libs/libsdl2[joystick,opengl,sound,video]
	media-libs/libogg
	media-libs/libvorbis
	media-sound/mpg123-base
	virtual/opengl
"
RDEPEND="${DEPEND}
	games-fps/quake1-demodata[symlink]
"
BDEPEND="virtual/pkgconfig"

src_compile() {
	tc-export CC PKG_CONFIG
	# (CFLAGS from the environment: the Makefile adds its own to them, which a CFLAGS on
	# make's command line would override.)
	emake USE_SDL2=1 DO_USERDIRS=1 MP3LIB=mpg123 VORBISLIB=vorbis DEBUG=0 STRIP=true
}

src_install() {
	dobin quakespasm
	# (Beside the shareware episode, where -basedir points: its console font and menus.)
	insinto /usr/share/quake1
	doins quakespasm.pak
	newicon -s 512 ../Misc/QuakeSpasm_512.png quakespasm.png
	make_desktop_entry "quakespasm -basedir /usr/share/quake1" "Quake" quakespasm "Game;ActionGame;"
	dodoc ../Quakespasm.txt
}
