# icons-1-r1: Launchpad's Dock picture (WhiteSur's view-app-grid, a tile of coloured squares).
# Mac-style icons for G4 Linux 27: WhiteSur, Vince Liu's GPL-3 icon theme drawn after
# macOS's, as part of the system (it was the Mac Look add-on's, downloaded on the Mac),
# and the Dock's 128-pixel pictures made from it at build time. It lives as "WhiteSur",
# apart from the Mac Look's G4-MacLook, so taking the Mac Look away can't take it too.
EAPI=8
inherit xdg

MY_PV="2026-09-10"
DESCRIPTION="Mac-style icons for G4 Linux: WhiteSur, and the Dock's pictures made from it"
HOMEPAGE="https://github.com/vinceliuice/WhiteSur-icon-theme"
SRC_URI="https://github.com/vinceliuice/WhiteSur-icon-theme/archive/refs/tags/${MY_PV}.tar.gz -> WhiteSur-icon-theme-${MY_PV}.tar.gz"
S="${WORKDIR}/WhiteSur-icon-theme-${MY_PV}"
LICENSE="GPL-3"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="binchecks strip"

BDEPEND="
	app-shells/bash
	gnome-base/librsvg
"

src_install() {
	bash ./install.sh -d "${ED}/usr/share/icons" -n WhiteSur >/dev/null || die "WhiteSur's install.sh failed"
	# (It makes -dark and -light siblings too: the first is the one G4 Linux uses.)
	rm -rf "${ED}"/usr/share/icons/WhiteSur-{dark,light} || die
	[[ -d ${ED}/usr/share/icons/WhiteSur ]] || die "no WhiteSur theme"

	# The Dock's pictures: NAME, then the icons to try for it, first found wins.
	local theme="${ED}/usr/share/icons/WhiteSur" dock="${ED}/usr/share/g4linux/icons/dock" name pick c f
	mkdir -p "${dock}" || die
	while read -r name pick; do
		for c in ${pick}; do
			f=$(find "${theme}/apps/scalable" "${theme}/places/scalable" "${theme}/apps" "${theme}/places" -name "${c}.svg" 2>/dev/null | head -n 1)
			[[ -n ${f} ]] || continue
			rsvg-convert -w 128 -h 128 -o "${dock}/${name}.png" "${f}" && break
		done
	done <<-EOF
	files system-file-manager
	launchpad view-app-grid
	browser safari web-browser
	mail mail-client internet-mail thunderbird
	terminal utilities-terminal
	chat empathy
	music rhythmbox audacious
	vlc vlc
	store system-software-install
	update system-software-update
	settings preferences-system
	activity utilities-system-monitor
	archives file-roller
	pictures eog
	editor accessories-text-editor
	calculator gnome-calculator accessories-calculator galculator
	torrents transmission qbittorrent
	trash user-trash
	trash-full user-trash-full
	EOF
	dodoc README.md
}
