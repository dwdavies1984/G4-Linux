# Copyright 1999-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux's Aisleriot (no longer in Gentoo): GNOME's patience games, its last GTK 3 release,
# card faces drawn with librsvg's C API, the rules in guile 3.0. Without sound (libcanberra
# isn't on the disc) and without its own help pages (yelp).

EAPI=8

inherit gnome2-utils meson xdg

DESCRIPTION="Aisleriot: over 80 patience games, Klondike and FreeCell among them"
HOMEPAGE="https://gitlab.gnome.org/GNOME/aisleriot"
SRC_URI="https://download.gnome.org/sources/aisleriot/3.22/${P}.tar.xz"

LICENSE="GPL-3+ LGPL-3+ FDL-1.3 CC-BY-4.0 CC0-1.0 OFL-1.1"
SLOT="0"
KEYWORDS="~ppc"

RDEPEND="
	>=dev-libs/glib-2.32:2
	>=x11-libs/cairo-1.10
	>=x11-libs/gtk+-3.18:3
	>=gnome-base/librsvg-2.32:2
	dev-scheme/guile:3.0
"
DEPEND="${RDEPEND}"
BDEPEND="
	dev-libs/libxml2
	dev-util/glib-utils
	dev-util/itstool
	sys-devel/gettext
	virtual/pkgconfig
"

src_configure() {
	local emesonargs=(
		-Dguile=3.0
		-Ddocs=false
		-Dsound=false
		-Dgconf=false
		-Dbinreloc=false
		-Ddbg=false
		-Ddbgui=false
		-Dtheme_kde=false
		-Dtheme_pysol=false
		-Dtheme_svg_qtsvg=false
		-Dtheme_svg_rsvg=true
		-Dtheme_fixed=true
	)
	meson_src_configure
}

pkg_postinst() {
	xdg_pkg_postinst
	gnome2_schemas_update
}

pkg_postrm() {
	xdg_pkg_postrm
	gnome2_schemas_update
}
