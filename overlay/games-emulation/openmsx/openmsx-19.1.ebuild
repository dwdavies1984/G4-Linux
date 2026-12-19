# Copyright 1999-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux's openMSX: 19.1, the last release with the SDL (software) renderer beside the
# OpenGL 2 one, from Gentoo's openmsx-20.0-r2 ebuild. openMSX 20 draws only with OpenGL 2.1,
# which the Radeon 9000 and 9200 (R200: OpenGL 1.3) don't have; 19.1 runs on every G4, and
# where OpenGL 2 can't start it switches to the SDL renderer by itself. (19.1 also handles
# big-endian pixel formats; 20.0 uploads its frames as little-endian bytes.) Newer versions
# are masked in G4 Linux's profile.

EAPI=8

PYTHON_COMPAT=( python3_{11..14} )

inherit desktop python-any-r1 readme.gentoo-r1 toolchain-funcs xdg

DESCRIPTION="MSX emulator that aims for perfection"
HOMEPAGE="https://openmsx.org/"
SRC_URI="https://github.com/openMSX/openMSX/releases/download/RELEASE_${PV//./_}/${P}.tar.gz"

LICENSE="GPL-2"
SLOT="0"
KEYWORDS="~ppc"
IUSE="+joystick"

RDEPEND="dev-lang/tcl:0=
	media-libs/alsa-lib
	media-libs/freetype:2
	media-libs/libogg
	media-libs/libpng:0=
	media-libs/libsdl2[joystick=,sound,video]
	media-libs/libtheora:=
	media-libs/libvorbis
	media-libs/sdl2-ttf
	>=media-libs/glew-1.3.2:0=
	virtual/zlib:=
	virtual/opengl"
DEPEND="${RDEPEND}"
BDEPEND="${PYTHON_DEPS}"

DOC_CONTENTS="openMSX starts the free C-BIOS machines as they are. To use a real MSX (MSX-BASIC
and the rest), put its system ROMs in ~/.openMSX/share/systemroms (or ${EPREFIX}/usr/share/${PN}/systemroms)."

PATCHES=(
	# GCC 15 (Gentoo bug #958161): as Gentoo's openmsx-20.0-template.patch
	"${FILESDIR}"/${P}-template.patch
	# GCC 16: <cstdint> no longer comes with the other standard headers (as 20.0 has it)
	"${FILESDIR}"/${P}-cstdint.patch
	# A PowerPC Mac's keyboard: the Mac's bindings (Command-O for the menu, Command-S and
	# Command-R to save and load a state), as openMSX has them on macOS, and Command-Q to quit
	"${FILESDIR}"/${P}-mac-keys.patch
)

src_prepare() {
	default
	sed -i -e 's/-fsanitize=address//' build/flavour-unittest.mk || die
	sed -i -e '/SYMLINK/s:true:false:' build/custom.mk || die # Can't be overridden
	sed -i -e 's/GPL\.txt//' doc/node.mk || die

	# Build system only configured to use bundled version - but not from the
	# directory it's distributed in
	cp "${S}/Contrib/catch2/catch.hpp" "${S}/src/unittest" || die
}

my_emake() {
	emake \
		V=1 \
		CXX="$(tc-getCXX)" \
		CXXFLAGS="${CXXFLAGS}" \
		LDFLAGS="${LDFLAGS}" \
		LINK_FLAGS_PREFIX= \
		OPENMSX_STRIP=false \
		"${@}"
}

src_compile() {
	# (The flavour src_install names: on PowerPC openMSX's own default is "ppc", and install
	# with "opt" then compiled the whole program a second time. Our CXXFLAGS rule either way.)
	my_emake \
		INSTALL_SHARE_DIR="${EPREFIX}/usr/share/${PN}" \
		OPENMSX_FLAVOUR=opt
}

src_install() {
	my_emake \
		INSTALL_BINARY_DIR="${ED}/usr/bin" \
		INSTALL_SHARE_DIR="${ED}/usr/share/${PN}" \
		INSTALL_DOC_DIR="${ED}/usr/share/doc/${PF}" \
		OPENMSX_FLAVOUR=opt \
		install

	# G4 Linux's initial settings (full screen at 1x: ~50 frames a second drawn on a G4,
	# against ~33 for the 2x window), and a first-start word on the Mac's keys.
	insinto /usr/share/${PN}
	newins "${FILESDIR}"/g4-settings.xml settings.xml
	insinto /usr/share/${PN}/scripts
	newins "${FILESDIR}"/g4-keys-hint.tcl g4_keys_hint.tcl

	einstalldocs
	readme.gentoo_create_doc

	local i
	for i in 16 32 48 64 128 256 ; do
		newicon -s "${i}" "share/icons/openMSX-logo-${i}.png" "${PN}.png"
	done
	make_desktop_entry "${PN}" "openMSX"
}

pkg_postinst() {
	readme.gentoo_print_elog
	xdg_pkg_postinst
}
