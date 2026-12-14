# r7: the root cause of r6's oops: a fence found already passed let go of its channel (0009).
# r6: nouveau fence sync no longer reads through a dead channel (an oops that killed X).
# r5: no rfkill: b43 read the AirPort Extreme's (absent) hardware Wi-Fi switch as off.
# r4: USB storage built in, so the live system starts from a USB stick.
# r3: nouveau fixes for the GeForce FX and GeForce4: GPU sync between programs on
# big-endian, a retried command submission left unrelocated (GPU faults), and more.
# G4 Linux's kernel, as a package, so Software Update can bring a new one.
# Made from the forge's kernel build (bin/forge kernel) by forge/overlay.sh.
# Each version has its own slot: the previous kernel stays in GRUB's menu
# until the next update, in case a new one does not start.
EAPI=8

KV="${PV}-g4linux"
DESCRIPTION="G4 Linux's kernel for the PowerBook G4 and iBook G4, with its modules"
SRC_URI="g4linux-kernel-${PV}.tar.xz"
S="${WORKDIR}"
LICENSE="GPL-2"
SLOT="${PV}"
KEYWORDS="ppc"
RESTRICT="fetch mirror strip binchecks"

pkg_nofetch() {
	einfo "${A} is made from the forge's kernel build by forge/overlay.sh."
}

src_install() {
	insinto /boot
	newins vmlinux "vmlinux-${KV}"
	newins System.map "System.map-${KV}"
	newins config "config-${KV}"
	# The modules, wherever this system keeps them (merged /usr or not).
	local moddir=/lib/modules
	[[ -L ${EROOT}/lib ]] && moddir=/usr/lib/modules
	dodir "${moddir}"
	cp -a "modules/lib/modules/${KV}" "${ED}${moddir}/" || die
}

pkg_postinst() {
	[[ -n ${ROOT} && ${ROOT} != / ]] && return
	depmod -a "${KV}" || ewarn "depmod failed"
	# An installed machine: GRUB's menu from the kernels in /boot. (Not on the
	# live CD or while the system image is being made: they have no menu.)
	if [[ -f /boot/grub/grub.cfg ]]; then
		grub-mkconfig -o /boot/grub/grub.cfg || ewarn "Could not update GRUB's menu: run grub-mkconfig -o /boot/grub/grub.cfg"
	fi
}
