# 7.3.9: Linux 7.3.9 (511 fixes upstream, FireWire's build_tree use-after-free among them),
#     with G4 Linux's patches 0001-0009 (0009 is upstream's 91b0c2dc7d3b, not yet in a stable).
# r7: the root cause of r6's oops: a fence found already passed let go of its channel (0009).
#     And each revision is now its own kernel (7.3.8-g4linux-r7) in its own slot, so an
#     update keeps the one before in GRUB's menu, as a new version always did.
# r6: nouveau fence sync no longer reads through a dead channel (an oops that killed X).
# r5: no rfkill: b43 read the AirPort Extreme's (absent) hardware Wi-Fi switch as off.
# r4: USB storage built in, so the live system starts from a USB stick.
# r3: nouveau fixes for the GeForce FX and GeForce4: GPU sync between programs on
# big-endian, a retried command submission left unrelocated (GPU faults), and more.
# G4 Linux's kernel, as a package, so Software Update can bring a new one.
# Made from the forge's kernel build (bin/forge kernel) by forge/overlay.sh.
# Each version and revision has its own slot: the previous kernel stays in
# GRUB's menu until the next update, in case a new one does not start.
EAPI=8

# The kernel's own name (uname -r): 7.3.8-g4linux-r7 (kernel/kernel.env's revision).
KV="${PV}-g4linux"
[[ ${PR} != r0 ]] && KV+="-${PR}"
DESCRIPTION="G4 Linux's kernel for the PowerBook G4 and iBook G4, with its modules"
SRC_URI="g4linux-kernel-${PVR}.tar.xz"
S="${WORKDIR}"
LICENSE="GPL-2"
SLOT="${PVR}"
KEYWORDS="ppc"
RESTRICT="fetch mirror strip binchecks"

pkg_nofetch() {
	einfo "${A} is made from the forge's kernel build by forge/overlay.sh."
}

src_install() {
	# The tarball must hold this revision's kernel, or its files would be misnamed.
	[[ $(<release) == "${KV}" ]] || die "the tarball holds kernel $(<release), not ${KV}"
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
