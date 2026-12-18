# shell-9-r2 (G4 Linux 27): Bluetooth in the menu bar on a Mac with an adapter (on and off,
# the devices paired, Connect to Network for a phone's Internet, Open Bluetooth Preferences…),
# BlueZ's default pairing agent (the Mac's alert for a device asking to pair), and the volume
# keys follow the sound output when it changes (Bluetooth headphones, a USB card). GLib's
# D-Bus only: nothing new.
# shell-9 (G4 Linux 27): the App Store as the Mac's (Discover, Create, Work, Play,
# Develop, Categories and Updates; an app's page with its screenshots, size and licence);
# the Mac's screenshots (Command-Shift-3 and 4, with the shutter's
# sound and the floating picture) and screen recording (Command-Shift-5's toolbar: ffmpeg,
# with the microphone through ALSA); Search (Command-Space); folders in the Dock (Documents
# and Downloads at first, and any folder dragged there).
# shell-8 (G4 Linux 27): notifications in the menu bar (org.freedesktop.Notifications,
# in place of dunst, which would take the name), the Lock Screen item runs g4-lock, the
# compositor reads g4-wm's frames (_G4_FRAME), and g4-login runs under g4-dm (--g4-dm:
# as its own unprivileged account; Shift held sent as the "basic" session; why a login
# was refused, on SIGUSR2) and logs in on Shift-Return.
# G4 Linux's menu bar and Dock (g4-shell), its login screen (g4-login), the
# App Store (g4-store), the compositor with its effects (g4-compositor), and Energy
# Saver (g4-power: the processor's and graphics core's speed for each power source), and
# System Information (g4-sysinfo, from About This Mac's More Info… and Activity).
EAPI=8
inherit toolchain-funcs

DESCRIPTION="G4 Linux's menu bar, Dock, wallpaper chooser, login screen and App Store"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/shell"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	x11-libs/cairo[X]
	x11-libs/libX11
	x11-libs/libXcomposite
	x11-libs/libXdamage
	x11-libs/libXfixes
	x11-libs/libXext
	x11-libs/libXrandr
	media-libs/libglvnd[X]
	media-libs/alsa-lib
"
RDEPEND="${DEPEND}
	media-fonts/inter
	media-video/ffmpeg[X,alsa]
	media-sound/alsa-utils
	!x11-misc/dunst
	net-misc/curl
	sys-auth/polkit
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
	dobin g4-shell g4-login g4-welcome g4-store g4-compositor g4-power g4-sysinfo
	insinto /usr/share/g4linux/shell
	doins dock.conf menu.conf store.conf
	# The App Store's screenshots of G4 Linux's own apps (NAME-1.jpg...; store.conf's
	# screenshots= names others).
	insinto /usr/share/g4linux/store/screens
	doins store-screens/*.jpg
	# The shutter, for screenshots (made by make-shutter.py: nothing recorded).
	insinto /usr/share/g4linux/sounds
	doins shutter.wav
	# Programs that packages add to the Programs menu (menu.conf's form).
	keepdir /usr/share/g4linux/menu.d
	# The App Store installs and removes with `g4`, as root, with the owner's password.
	insinto /usr/share/polkit-1/actions
	doins org.g4linux.store.policy
	# Energy Saver's settings, from the battery menu: the person at the Mac, no password.
	doins org.g4linux.power.policy
}
