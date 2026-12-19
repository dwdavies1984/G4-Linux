# Copyright 1999-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# G4 Linux's GNOME Sudoku: 44.0, its last GTK 3 release (45 and later are GTK 4 and
# libadwaita, which G4 Linux doesn't carry). It needs no introspection: the Vala bindings it
# uses come with Vala (GTK 3, json-glib), libgee and its own source (qqwing). Later versions
# are masked in G4 Linux's profile.

EAPI=8

inherit gnome.org gnome2-utils meson vala xdg

DESCRIPTION="GNOME Sudoku: the number puzzle, from easy to very hard, with hints"
HOMEPAGE="https://gitlab.gnome.org/GNOME/gnome-sudoku"

LICENSE="GPL-3+ CC-BY-SA-3.0"
SLOT="0"
KEYWORDS="~ppc"

RDEPEND="
	>=dev-libs/glib-2.40:2
	dev-libs/libgee:0.8=
	dev-libs/json-glib
	>=dev-libs/qqwing-1.3.4
	>=x11-libs/gtk+-3.24:3
"
DEPEND="${RDEPEND}"
BDEPEND="
	$(vala_depend)
	dev-libs/libxml2
	dev-util/glib-utils
	dev-util/itstool
	sys-devel/gettext
	virtual/pkgconfig
"

src_prepare() {
	default
	vala_setup
}

pkg_postinst() {
	xdg_pkg_postinst
	gnome2_schemas_update
}

pkg_postrm() {
	xdg_pkg_postrm
	gnome2_schemas_update
}
