# Mail: G4 Linux's email program, laid out as Mac OS X 10.15's (mailboxes, the message
# list, the message): IMAP with IDLE and SMTP, only ever over TLS (post-quantum where
# the server offers it), a SQLite cache that keeps tens of thousands of messages quick,
# and HTML shown in WebKit with JavaScript off and remote content blocked (g4-mail).
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Mail: G4 Linux's email program, with IMAP IDLE, SMTP and TLS only"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/mail"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
# webkit: HTML messages in WebKitGTK (else shown as text); keyring: passwords in the
# Secret Service (else a file only the user can read)
IUSE="+webkit keyring"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	dev-db/sqlite:3
	dev-libs/openssl:=
	net-misc/curl[ssl]
	webkit? ( net-libs/webkit-gtk:4.1 )
	keyring? ( app-crypt/libsecret )
"
# (bubblewrap puts WebKit's web process in a sandbox, as the browser's is)
RDEPEND="${DEPEND}
	media-fonts/inter
	webkit? ( sys-apps/bubblewrap )
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" WEBKIT=$(usex webkit 1 0) LIBSECRET=$(usex keyring 1 0)
}

src_test() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" WEBKIT=$(usex webkit 1 0) LIBSECRET=$(usex keyring 1 0) check
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
