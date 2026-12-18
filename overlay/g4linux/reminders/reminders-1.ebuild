# Reminders: G4 Linux's reminders, in the spirit of the Mac's: lists with colours, the
# smart lists (Today, Scheduled, All, Flagged), due dates and times, notes, priority,
# flags and subtasks, kept as iCalendar to-dos (vdir) for Calendar and CalDAV to share,
# with alerts through the desktop's notifications (g4-reminders, g4-reminders --daemon).
# The alerts are also a small library (pkg-config g4-reminders), so one daemon, such as
# Calendar's, can give them for both.
EAPI=8
inherit multilib toolchain-funcs xdg

DESCRIPTION="Reminders: G4 Linux's to-do lists, with alerts when they're due"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/reminders"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	dev-libs/libical:=
	dev-libs/glib:2
"
RDEPEND="${DEPEND}"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)" AR="$(tc-getAR)" LIBDIR="/usr/$(get_libdir)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr LIBDIR="/usr/$(get_libdir)" install
}
