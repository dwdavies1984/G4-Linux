# The login keychain (new in G4 Linux 27): g4-keychaind, the session's keychain service, which
# g4-dm starts at login with the login password (on a pipe), keeping the passwords of websites,
# Mail, Calendar and Contacts encrypted in ~/.local/share/g4linux/keychain.db (OpenSSL's scrypt
# and AES-256-GCM, in SQLite); g4-keychain, its command; and Passwords (g4-passwords), the Mac's
# Keychain Access: search, show and copy with the login password, delete, and Wi-Fi passwords
# through g4-settings-helper. No new libraries. docs/park/keychain.md in the source tree.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="G4 Linux's login keychain, and Passwords, its Keychain Access"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	dev-db/sqlite:3
	dev-libs/glib:2
	dev-libs/openssl:=
	x11-libs/gtk+:3[X]
"
# g4-lock-auth checks the login password for Show and Copy (g4linux/lock); g4-settings-helper's
# wifi-password reads iwd's passwords (g4linux/settings); g4-dm starts the service at login.
RDEPEND="${DEPEND}
	g4linux/dm
	g4linux/lock
	g4linux/settings
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake -C keychain CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
	emake -C passwords CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	emake -C keychain DESTDIR="${D}" PREFIX=/usr install
	emake -C passwords DESTDIR="${D}" PREFIX=/usr install
}
