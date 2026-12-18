# Copyright 2023-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux revision of Gentoo's libppd-2.1.1: its pdftops (PDF to PostScript, for a
# printer with a PostScript PPD) can draw with MuPDF's mutool (the mupdf flag), which
# is on the disc already, so G4 Linux needs neither Ghostscript nor Poppler for it.
# Gentoo's ebuild offers only those two.

EAPI=8

inherit libtool

DESCRIPTION="Legacy library for PPD files, split out of cups-filters"
HOMEPAGE="https://github.com/OpenPrinting/libppd"
SRC_URI="https://github.com/OpenPrinting/libppd/releases/download/${PV/_beta/b}/${P/_beta/b}.tar.xz"
S="${WORKDIR}"/${P/_beta/b}

LICENSE="Apache-2.0"
SLOT="0"
KEYWORDS="ppc"
IUSE="+mupdf postscript poppler"

# pdftops has various possible implementations, but the default
# really needs to be decent
REQUIRED_USE="|| ( mupdf postscript poppler )"

RDEPEND="
	>=net-print/cups-2
	net-print/libcupsfilters
	!<net-print/cups-filters-2.0.0
	virtual/zlib:=
	mupdf? ( >=app-text/mupdf-1.15 )
	postscript? ( >=app-text/ghostscript-gpl-9.09[cups] )
	poppler? ( >=app-text/poppler-0.32[utils] )
"
DEPEND="${RDEPEND}"
BDEPEND="
	>=sys-devel/gettext-0.18.3
	virtual/pkgconfig
"

src_prepare() {
	default
	elibtoolize
}

src_configure() {
	local renderer=hybrid
	use mupdf && renderer=mupdf
	use poppler && renderer=pdftops
	use postscript && renderer=hybrid
	local myeconfargs=(
		--localstatedir="${EPREFIX}"/var
		--with-cups-rundir="${EPREFIX}"/run/cups
		# This does build time checks for (preferred) tool interfaces.
		$(use_enable postscript ghostscript)
		$(use_enable poppler pdftops)
		$(use_enable poppler pdftocairo)
		$(use_enable mupdf mutool)
		--with-pdftops=${renderer}
		--with-mutool-path="${EPREFIX}"/usr/bin/mutool
		--with-pdftocairo-path="${EPREFIX}"/usr/bin/pdftocairo # from poppler
		--with-ippfind-path="${EPREFIX}"/usr/bin/ippfind
		# unpackaged
		--disable-acroread
	)

	econf "${myeconfargs[@]}"
}

src_install() {
	default
	find "${ED}" -name '*.la' -delete || die
}
