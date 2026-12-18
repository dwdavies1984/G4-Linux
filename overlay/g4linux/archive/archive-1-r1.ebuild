# Archive Utility: G4 Linux's archive expander, in the spirit of the Mac's: open an
# archive and it is expanded beside itself; compress files and folders into a .zip
# (g4-archive). zip, tar and its compressed forms, 7z, RAR, cpio, ISO and more through
# libarchive; disk images (.dmg) through 7-Zip. The classic Mac's StuffIt (1.5 to 5),
# Compact Pro, BinHex, MacBinary, AppleSingle and HFS disk images are read by its own
# code (macarc.c and macdecomp.c, plain C, nothing new to depend on), keeping each
# file's resource fork in a "._" AppleDouble file beside it. Only StuffIt X needs The
# Unarchiver's unar (app-arch/unar), which Gentoo keywords for amd64 only: without it,
# it says so. In place of Xarchiver.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Archive Utility: G4 Linux's archive expander and zip maker"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/archive"
LICENSE="GPL-2+ LGPL-2.1+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	app-arch/libarchive[bzip2,lzma,zstd]
"
RDEPEND="${DEPEND}
	app-arch/7zip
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
