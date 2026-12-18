# The Mac Look, from the App Store: Apple's San Francisco fonts and Mac wallpapers,
# fetched from Apple to the Mac as it installs (g4-mac-look), for its owner's own
# use. G4 Linux carries only the tool that fetches them.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="The Mac Look: Apple's San Francisco fonts and Mac wallpapers, fetched from Apple, and Mac-style icons (WhiteSur)"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/mac-look"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="x11-libs/gdk-pixbuf:2[jpeg]"
RDEPEND="${DEPEND}
	app-arch/7zip
	media-libs/fontconfig
	net-misc/curl
	gnome-base/librsvg
	x11-libs/gtk+:3
	g4linux/branding
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	dobin g4-mac-look g4-fit-wallpaper
	insinto /usr/share/g4linux/mac-look
	doins 90-g4-mac-look.conf
}

pkg_postinst() {
	[[ -n ${ROOT} ]] && return
	# Apple's files, fetched now, on this Mac: about 300 MB.
	if ! /usr/bin/g4-mac-look install; then
		ewarn "Not all of the Mac Look arrived. When this Mac is online: sudo g4-mac-look install"
	fi
}

pkg_prerm() {
	[[ -z ${ROOT} ]] && /usr/bin/g4-mac-look remove
	return 0
}
