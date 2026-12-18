# Help Improve G4 Linux, installed with every Mac from G4 Linux 27 on (desktop-6), and from
# the App Store on earlier releases:
# reports, and help sessions in which the G4 Linux team works on the Mac over the
# internet while its owner watches (g4-help, g4-help-agent).
# r1: a session can last up to 48 hours when /etc/g4linux/help.conf says hours=N.
# help-4: a command that times out no longer holds the session if something it
# started (setsid) still has its output.
EAPI=8
inherit toolchain-funcs

DESCRIPTION="Help Improve G4 Linux: send a report, or let the G4 Linux team tune this Mac"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/help"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="x11-libs/gtk+:3[X]"
RDEPEND="${DEPEND}
	dev-lang/python:*
	dev-libs/openssl
	sys-auth/polkit
	g4linux/installer
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	dobin g4-help g4-help-agent
	exeinto /usr/libexec/g4linux
	doexe g4-help-stop
	newinitd g4-help.initd g4-help
	# The G4 Linux team's key: the agent acts on nothing it hasn't signed.
	insinto /usr/share/g4linux/keys
	doins g4linux-help.pub
	insinto /usr/share/polkit-1/actions
	doins org.g4linux.help.policy
	insinto /usr/share/g4linux/menu.d
	newins menu.conf help.conf
	insinto /Applications/Utilities
	insopts -m0755
	doins "Help Improve G4 Linux.desktop"
	keepdir /var/lib/g4-help
}

pkg_postinst() {
	# Carries a session on after a restart (it does nothing otherwise).
	[[ -z ${ROOT} ]] && rc-update add g4-help default >/dev/null 2>&1
	elog "Help Improve G4 Linux is in Applications > Utilities, and in Programs > System."
}

pkg_prerm() {
	[[ -z ${ROOT} ]] && /usr/bin/g4-help-agent stop >/dev/null 2>&1
	[[ -z ${ROOT} ]] && rc-update del g4-help default >/dev/null 2>&1
	return 0
}
