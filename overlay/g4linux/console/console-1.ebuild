# Console: G4 Linux's logs, in the spirit of the Mac's Console (g4-console). The
# session's log (what the desktop's programs say), the kernel's messages (/dev/kmsg),
# sysklogd's /var/log/messages and /var/log/syslog, the login window's and the X server's
# logs and the rest of /var/log: Type, Time, Process and Message, the one chosen in full;
# followed as they're written (inotify: nothing runs while nothing is), searched, and
# filtered to Errors and Faults. A log only root may read is read through pkexec
# (g4-console-read, org.g4linux.console). GTK 3 and GLib only.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Console: G4 Linux's logs, followed, searched and filtered to the errors"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/console"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	dev-libs/glib:2
"
RDEPEND="${DEPEND}
	media-fonts/inter
	media-fonts/jetbrains-mono
	sys-auth/polkit
	sys-apps/util-linux
	sys-apps/coreutils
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
