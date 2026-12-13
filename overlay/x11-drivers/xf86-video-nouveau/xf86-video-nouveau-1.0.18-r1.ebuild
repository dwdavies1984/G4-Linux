# Copyright 1999-2024 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux revision of Gentoo's xf86-video-nouveau-1.0.18, unchanged but for this note:
# built with G4 Linux's patch (forge/portage/patches/x11-drivers/xf86-video-nouveau) so
# that on 32 MB GeForce FX cards windows can be on the GPU, for zero-copy compositing.
# The revision is so Software Update installs the patched build over the plain one.

EAPI=8

XORG_DRI="always"
inherit xorg-3

DESCRIPTION="Accelerated Open Source driver for nVidia cards"
HOMEPAGE="
	https://nouveau.freedesktop.org/
	https://gitlab.freedesktop.org/xorg/driver/xf86-video-nouveau
"

KEYWORDS="amd64 ~arm64 ~loong ppc ppc64 ~riscv x86"

RDEPEND=">=x11-libs/libdrm-2.4.60[video_cards_nouveau]
	virtual/libudev:="
DEPEND="${RDEPEND}"
