# Lock screen: G4 Linux's lock screen and screen saver (g4-lock), in place of
# xscreensaver; new in G4 Linux 27. The locker holds the keyboard and covers the
# screen; the lock screen people see (g4-lock-ui), the password check (g4-lock-auth,
# PAM) and the screen savers (/usr/libexec/g4linux/savers) are its children.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="G4 Linux's lock screen and screen saver, with savers that plug in"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/lock"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	sys-libs/pam
	x11-libs/libX11
	x11-libs/libXext
	x11-libs/libXScrnSaver
	x11-libs/libXrandr
	x11-libs/libXcomposite
	x11-libs/cairo[X]
	x11-libs/pango
	x11-libs/gdk-pixbuf:2[jpeg]
	dev-libs/glib:2
"
RDEPEND="${DEPEND}
	sys-auth/pambase
	media-fonts/inter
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
	# pbbuttonsd runs /etc/power/event.d at each power event: the lid closing locks
	# the screen there (if the person asked for that).
	dosym ../../../usr/libexec/g4-lock/pbbuttonsd-event /etc/power/event.d/g4-lock
	dodoc SAVERS.md
}
