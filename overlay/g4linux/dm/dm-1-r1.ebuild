# g4-dm: G4 Linux's own display manager, new in G4 Linux 27, in place of WDM (the last
# user of Window Maker's WINGs library). It starts X on vt7, runs the login window
# (g4-login, g4linux/shell) as its own unprivileged account, checks the password with
# PAM (faillock, nologin and expiry as at the console), opens the session through
# elogind, and starts afresh at logout. C and PAM; no GTK. OpenRC starts it through
# Gentoo's display-manager service: DISPLAYMANAGER="g4-dm" in /etc/conf.d/display-manager
# (g4-setup writes it).
EAPI=8
inherit toolchain-funcs

DESCRIPTION="g4-dm: G4 Linux's display manager (its login screen)"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/dm"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="sys-libs/pam"
# The login window: g4-login with --g4-dm (shell-8). elogind registers the session
# (pam_elogind, in system-login); display-manager-init is the OpenRC service.
RDEPEND="${DEPEND}
	acct-user/g4-greeter
	>=g4linux/shell-8
	gui-libs/display-manager-init
	sys-auth/elogind[pam]
	sys-auth/pambase
	x11-base/xorg-server
"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}

pkg_postinst() {
	if ! grep -qs '^DISPLAYMANAGER="g4-dm"' "${EROOT}"/etc/conf.d/display-manager; then
		elog "To use g4-dm, set DISPLAYMANAGER=\"g4-dm\" in /etc/conf.d/display-manager"
		elog "(g4-setup does), then: rc-service display-manager restart"
	fi
}
