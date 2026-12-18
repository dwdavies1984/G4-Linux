# Copyright 2023-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux revision of Gentoo's cups-filters-2.0.1-r1: the filters that turn what a
# program prints into what a printer takes, rendering with MuPDF (on the disc already)
# rather than Ghostscript or Poppler. A driverless printer (IPP Everywhere, AirPrint,
# Mopria) takes PDF (pdftopdf only), PWG raster (pdftopdf, mupdftopwg) or Apple raster
# (then pwgtoraster); a PostScript printer gets mutool's PostScript (libppd's pdftops).
# One small program per filter in place of the "universal" one, whose chains end in
# Ghostscript. Gentoo's ebuild always builds the Poppler filters and points at gs.

EAPI=8

inherit flag-o-matic

DESCRIPTION="Cups filters"
HOMEPAGE="https://wiki.linuxfoundation.org/openprinting/cups-filters"
SRC_URI="https://github.com/OpenPrinting/cups-filters/releases/download/${PV}/${P}.tar.xz"

LICENSE="Apache-2.0"
SLOT="0"
KEYWORDS="ppc"
IUSE="foomatic +mupdf postscript poppler"
REQUIRED_USE="|| ( mupdf postscript poppler )"

RDEPEND="
	net-print/libcupsfilters
	net-print/libppd
	>=net-print/cups-1.7.3
	mupdf? ( >=app-text/mupdf-1.15 )
	postscript? ( app-text/ghostscript-gpl[cups] )
	poppler? ( app-text/poppler[utils] )
"
DEPEND="${RDEPEND}"
BDEPEND="
	>=sys-devel/gettext-0.18.3
	virtual/pkgconfig
"

# The tests are composed of:
# - built program
# - test case itself: filter/test.sh
#
# The latter is not wired up, and it becomes immediately evident why.
# Bow to this reality and don't claim we can run anything. As a side
# effect, don't compile in src_test, that which we never use.
RESTRICT="test"

PATCHES=(
	"${FILESDIR}"/${PN}-2.0.1-CVE-2025-64524.patch
)

src_configure() {
	# https://github.com/OpenPrinting/cups-filters/issues/605 (bug #944074)
	append-cflags -std=gnu17

	local myeconfargs=(
		--enable-imagefilters
		--enable-driverless
		--localstatedir="${EPREFIX}"/var
		--with-fontdir="fonts/conf.avail"
		$(use_enable poppler)
		$(use_enable postscript ghostscript)
		$(use_enable mupdf mutool)
		--with-gs-path="${EPREFIX}"/usr/bin/gs
		--with-mutool-path="${EPREFIX}"/usr/bin/mutool
		--with-ippfind-path="${EPREFIX}"/usr/bin/ippfind
		# The universal filter's chains need Ghostscript; without it, each filter
		# is its own program.
		$(use_enable postscript universal-cups-filter)
		$(use_enable !postscript individual-cups-filters)

		$(use_enable foomatic)
	)

	econf "${myeconfargs[@]}"
}
