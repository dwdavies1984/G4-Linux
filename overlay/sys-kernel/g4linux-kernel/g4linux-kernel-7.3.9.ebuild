# 7.3.9: Linux 7.3.9 (511 fixes upstream, FireWire's build_tree use-after-free among them),
#     with G4 Linux's patches 0001-0009 (0009 is upstream's 91b0c2dc7d3b, not yet in a stable).
# 7.3.9-r1 (G4 Linux 27): the desktops' drivers as modules (35-desktops.config), file
#     capabilities kept (EXT4_FS_SECURITY, SQUASHFS_XATTR), and a second flavour,
#     g4linux-kernel-smp, for the dual Power Macs.
# 7.3.9-r2: a quiet start says nothing before the splash: prom_init now reads the boot
#     arguments (0010 used a phandle test that skipped /chosen on a Mac).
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
#
# Two flavours, from this same file: sys-kernel/g4linux-kernel for every G4 with one
# processor, and sys-kernel/g4linux-kernel-smp (a copy of this file) for the dual
# Power Macs (kernel/build.sh --flavour smp). g4-install puts one on each Mac by the
# processors Open Firmware lists, and Software Update keeps it (g4-kernel-flavour).
# The image carries both; the installer copies only the Mac's own.
EAPI=8

# The kernel's own name (uname -r): 7.3.8-g4linux-r7 (kernel/kernel.env's revision),
# 7.3.9-g4linux-smp-r1 for the dual-processor flavour.
FLAVOUR=""
[[ ${PN} == *-smp ]] && FLAVOUR="-smp"
KV="${PV}-g4linux${FLAVOUR}"
[[ ${PR} != r0 ]] && KV+="-${PR}"
if [[ -n ${FLAVOUR} ]]; then
	DESCRIPTION="G4 Linux's kernel for the dual-processor Power Mac G4s, with its modules"
else
	DESCRIPTION="G4 Linux's kernel for every G4 Mac with one processor, with its modules"
fi
SRC_URI="${PN}-${PVR}.tar.xz"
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
