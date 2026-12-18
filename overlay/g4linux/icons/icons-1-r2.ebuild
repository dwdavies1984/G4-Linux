# icons-1-r2: symbolic icons pre-rendered (see g4_symbolic_pngs).
# icons-1-r1: Launchpad's Dock picture (WhiteSur's view-app-grid, a tile of coloured squares).
# Mac-style icons for G4 Linux 27: WhiteSur, Vince Liu's GPL-3 icon theme drawn after
# macOS's, as part of the system (it was the Mac Look add-on's, downloaded on the Mac),
# and the Dock's 128-pixel pictures made from it at build time. It lives as "WhiteSur",
# apart from the Mac Look's G4-MacLook, so taking the Mac Look away can't take it too.
EAPI=8
inherit multiprocessing xdg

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
	x11-libs/gtk+:3
	x11-themes/adwaita-icon-theme
"

# Symbolic icons pre-rendered, at the sizes G4 Linux's programs draw them (SYMBOLIC_SIZES),
# with GTK's own gtk-encode-symbolic-svg: NAME.symbolic.png beside the theme's SVGs. GTK
# takes such a picture before the SVG in the same folder, and colours it as it would the
# SVG (Light, Dark, the accent, warnings), but without librsvg: on a G4 an icon takes
# 0.8 ms rather than 8-14 (System Settings' 15 at its start: 13.5 ms, not 200). The SVGs
# stay, for the sizes not rendered. 16 px only: the size nearly all of them are drawn at
# (36 of the 52 G4 Linux's programs draw, in 17 programs); at 16 the picture GTK would take
# is known for certain (its own folder's, else its symbolic folder's), and each comes out
# the same as the SVG would, to the pixel, in Light, Dark and the accent (400 checked).
# (System Settings' panes, at 30, it keeps in a cache of its own.)
SYMBOLIC_SIZES="16"

# g4_symbolic_pngs SVGDIR OUTDIR SIZE: each *-symbolic.svg in SVGDIR rendered into
# OUTDIR at SIZE (but for those already there), several at once.
g4_symbolic_pngs() {
	local from=$1 to=$2 size=$3
	mkdir -p "${to}" || die
	find "${from}" -maxdepth 1 -name '*-symbolic.svg' \( -type f -o -type l \) -print0 |
		xargs -0 -r -P "$(makeopts_jobs)" -I{} sh -c '
			n=${1##*/}; n=${n%.svg}
			[ -e "$2/${n}.symbolic.png" ] || gtk-encode-symbolic-svg -o "$2" "$1" "$3x$3" 2>/dev/null || :
		' _ {} "${to}" "${size}" || die
}

# The folder SECTION (Fixed, SIZE px) in THEME's index.theme, listed just before BEFORE
# (so that at that size GTK finds it first), if it isn't there.
g4_index_dir() {
	local index=$1 section=$2 size=$3 context=$4 before=$5
	grep -q "^\[${section}\]" "${index}" && return
	sed -i -e "s|^Directories=\(.*\)\b${before}\b|Directories=\1${section},${before}|" "${index}" || die
	printf '\n[%s]\nSize=%s\nContext=%s\nType=Fixed\n' "${section}" "${size}" "${context}" >> "${index}" || die
}

src_install() {
	bash ./install.sh -d "${ED}/usr/share/icons" -n WhiteSur >/dev/null || die "WhiteSur's install.sh failed"
	# (It makes -dark and -light siblings too: the first is the one G4 Linux uses.)
	rm -rf "${ED}"/usr/share/icons/WhiteSur-{dark,light} || die
	[[ -d ${ED}/usr/share/icons/WhiteSur ]] || die "no WhiteSur theme"

	# Its symbolic icons, pre-rendered into its SIZE folders (listed before its symbolic
	# ones, so GTK finds them first at that size): those of the folder itself first (GTK
	# would have taken them there), then those of the symbolic folder.
	local ws="${ED}/usr/share/icons/WhiteSur" aw="${EPREFIX}/usr/share/icons/Adwaita" ctx name size n svg d
	for size in ${SYMBOLIC_SIZES}; do
		for ctx in "${ws}"/*/symbolic; do
			[[ -d ${ctx} ]] || continue
			name=${ctx%/symbolic}; name=${name##*/}
			g4_index_dir "${ws}/index.theme" "${name}/${size}" "${size}" "${name^}" "${name}/symbolic"
			[[ -d ${ws}/${name}/${size} ]] && g4_symbolic_pngs "${ws}/${name}/${size}" "${ws}/${name}/${size}" "${size}"
			g4_symbolic_pngs "${ctx}" "${ws}/${name}/${size}" "${size}"
		done
	done
	# Its icon cache made again, with the new folders (install.sh made one before them, and
	# GTK goes by the cache: what isn't in it isn't looked for).
	gtk-update-icon-cache -q -f -t "${ws}" || die
	# Adwaita's symbolic icons too (Gentoo's adwaita-icon-theme), into Adwaita's own
	# SIZExSIZE folders, which its index.theme lists before its symbolic ones: ours, beside
	# Gentoo's files. All of them, though WhiteSur has most of the names: a personal build's
	# Mac icons (G4-Mac) come before WhiteSur and inherit Adwaita, so there Adwaita's are
	# the ones drawn. (587 pictures, 0.15 MB.)
	local aw="${EPREFIX}/usr/share/icons/Adwaita"
	for size in ${SYMBOLIC_SIZES}; do
		for ctx in "${aw}"/symbolic/*; do
			[[ -d ${ctx} ]] || continue
			name=${ctx##*/}
			grep -q "^\[${size}x${size}/${name}\]" "${aw}/index.theme" || continue
			g4_symbolic_pngs "${ctx}" "${ED}/usr/share/icons/Adwaita/${size}x${size}/${name}" "${size}"
		done
	done
	n=$(find "${ED}/usr/share/icons" -name '*.symbolic.png' | wc -l)
	einfo "${n} symbolic icons pre-rendered at ${SYMBOLIC_SIZES} px"
	[[ ${n} -gt 100 ]] || die "too few symbolic icons pre-rendered (${n})"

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
