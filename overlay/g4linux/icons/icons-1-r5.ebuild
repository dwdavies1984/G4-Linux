# icons-1-r5: the App Store's "A" (and Software Update's) and Photos' petals go too: G4 Linux's
#             own App Store, Software Update and Photos, matched by picture, not only by name
#             (g4_replace); the build stops if a copy of a replaced picture is left. And
#             Passwords (a key on its ring) and Sound Mixer (faders) in place of another
#             program's keyhole-in-a-ring mark and a music note with a gear, the keyhole's
#             one-colour glyphs too (g4_replace_files); Passwords' own name shows the key
#             at every size, its small padlocks and keyhole tile too (g4_own_name).
# icons-1-r4: G4 Linux's own Files, Browser and Mail (files/make-own-icons.py) in place of
#             WhiteSur's Finder face, Safari compass and Mail, and their one-colour glyphs
#             (g4_own_icons); the Dock's
#             list without programs G4 Linux no longer has.
# icons-1-r3: no Apple logo anywhere: WhiteSur's few icons that draw it (start-here, the
#             iMac of "computer", folder-apple, the iPod mini) made neutral (g4_no_apple_logo).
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

# No Apple logo in G4 Linux's interface (Dylan's rule). WhiteSur draws it in a few icons,
# in every size folder they have (and many names link to them): start-here and its KDE and
# Whisker Menu names (the logo itself), computer and gnome-dev-computer (an iMac with it on
# its chin), folder-apple, and the iPod mini. Each becomes a neutral one: G4 Linux's own mark
# (files/, from branding/art/menu-g4.svg) for start-here, the laptop beside it for the
# computer, the plain folder, the iPod without the logo. Done before the symbolic icons are
# pre-rendered, so their pictures come from these.
g4_no_apple_logo() {
	local ws=$1 f d n
	while IFS= read -r -d '' f; do
		d=${f%/*}; n=${f##*/}; n=${n%.svg}
		case ${n} in
		start-here|start-here-kde|start-here-kde-plasma)
			rm -f "${f}" && cp "${FILESDIR}/g4-start-here.svg" "${f}" || die ;;
		start-here-symbolic|start-here-kde-symbolic|start-here-kde-plasma-symbolic)
			rm -f "${f}" && cp "${FILESDIR}/g4-start-here-symbolic.svg" "${f}" || die ;;
		xfce4-whiskermenu)
			# (in the status folders it's the logo; in apps it's Xfce's own, left be)
			[[ $(readlink "${f}") == start-here* ]] || continue
			rm -f "${f}" && cp "${FILESDIR}/g4-start-here-symbolic.svg" "${f}" || die ;;
		folder-apple)
			rm -f "${f}" || die; [[ -e ${d}/folder.svg ]] && ln -s folder.svg "${f}" ;;
		folder-apple-symbolic)
			rm -f "${f}" || die; [[ -e ${d}/folder-symbolic.svg ]] && ln -s folder-symbolic.svg "${f}" ;;
		computer)
			rm -f "${f}" || die; [[ -e ${d}/computer-laptop.svg ]] && ln -s computer-laptop.svg "${f}" ;;
		multimedia-player-ipod-mini*)
			rm -f "${f}" || die; [[ -e ${d}/gnome-dev-ipod.svg ]] && ln -s gnome-dev-ipod.svg "${f}" ;;
		esac
	done < <(find "${ws}" \( -name 'start-here*.svg' -o -name 'xfce4-whiskermenu.svg' -o -name 'folder-apple*.svg' \
		-o -name 'computer.svg' -o -name 'multimedia-player-ipod-mini*.svg' \) -print0)
	# What's left must hold none of them: the logo's path in start-here, and the files by name.
	grep -rlF "0.55189-0.68713" "${ws}" && die "Apple's logo is still in WhiteSur's start-here"
	f=$(find "${ws}" \( -name 'folder-apple*.svg' -o -name 'computer.svg' -o -name 'multimedia-player-ipod-mini*.svg' \) -type f)
	[[ -z ${f} ]] || die "an icon with Apple's logo is still a picture of its own: ${f}"
	einfo "WhiteSur's icons with Apple's logo made neutral"
}

# G4 Linux's own pictures in place of WhiteSur's look-alikes of other companies' designs: the
# Finder's face, Safari's compass and Mail (r4), the App Store's "A" and Photos' petals (r5),
# and the password manager's keyhole mark and Sound Mixer's music note (r5, later). Files,
# Browser, Mail, Photos, Passwords and Sound Mixer are drawn by files/make-own-icons.py in
# WhiteSur's tile; App Store and Software Update are G4 Linux's own already (branding/art/apps).
#
# g4_replace WS OURS NAME...: the pictures these names show in WhiteSur (each name's file in
# its app folders, or the file it links to) are to become files/OURS.svg, and so is every
# other copy of the same picture anywhere in the theme, found by content (g4_replace_all
# does it, in one pass for them all). Every name that links to them (system-software-install,
# org.gnome.Photos, multimedia-photo-manager, shotwell and the rest) then shows ours, at
# every size. The build stops if a copy of any of them is left, or if a name doesn't show ours.
declare -gA G4_REPLACE=()        # a picture's sha256 -> the file of ours that replaces it
declare -ga G4_REPLACE_NAMES=()  # NAME:OURS, to check afterwards
declare -ga G4_REPLACE_FILES=()  # FILE:OURS, to check afterwards
g4_app_svgs() {   # g4_app_svgs WS NAME: NAME.svg in WhiteSur's app (and preferences) folders, NUL-separated
	find "$1" \( -path '*/apps/scalable/*' -o -path '*/apps@2x/scalable/*' -o -path '*/preferences/*' \) -name "$2.svg" -print0
}
g4_replace() {
	local ws=$1 ours=$2 n f t sum found=0
	shift 2
	for n in "$@"; do
		G4_REPLACE_NAMES+=("${n}:${ours}")
		while IFS= read -r -d '' f; do
			found=1
			t=$(readlink -f "${f}") || continue
			[[ -f ${t} ]] || continue
			cmp -s "${t}" "${FILESDIR}/${ours}.svg" && continue    # (ours already)
			sum=$(sha256sum < "${t}") || die
			G4_REPLACE[${sum%% *}]=${ours}
		done < <(g4_app_svgs "${ws}" "${n}")
	done
	[[ ${found} = 1 ]] || die "WhiteSur has none of: $*"
}
g4_replace_files() {   # g4_replace_files WS OURS FILE...: as g4_replace, for these files of the theme (glyphs)
	local ws=$1 ours=$2 f t sum
	shift 2
	for f in "$@"; do
		G4_REPLACE_FILES+=("${f}:${ours}")
		t=$(readlink -f "${ws}/${f}") && [[ -f ${t} ]] || die "WhiteSur has no ${f}"
		cmp -s "${t}" "${FILESDIR}/${ours}.svg" && continue    # (ours already)
		sum=$(sha256sum < "${t}") || die
		G4_REPLACE[${sum%% *}]=${ours}
	done
}
# g4_own_name WS OURS NAME: NAME shows files/OURS.svg at every size, in every folder (its
# small fixed-size pictures too), where those pictures are other names' as well: each of
# NAME's files becomes its own copy of ours, and the other names keep theirs. (The build
# stops if another name links to one of NAME's files: that one would change too.)
g4_own_name() {
	local ws=$1 ours=$2 name=$3 f k=0
	[[ -z $(find "${ws}" -type l \( -lname "${name}.svg" -o -lname "*/${name}.svg" \)) ]] ||
		die "other names link to ${name}'s pictures now: look again"
	while IFS= read -r -d '' f; do
		rm -f "${f}" && cp "${FILESDIR}/${ours}.svg" "${f}" || die
		k=$((k + 1))
	done < <(find "${ws}" -name "${name}.svg" ! -path '*/scalable/*' ! -path '*/symbolic/*' -print0)
	[[ ${k} -gt 0 ]] || die "WhiteSur has no small ${name}"
	while IFS= read -r -d '' f; do
		cmp -s "$(readlink -f "${f}")" "${FILESDIR}/${ours}.svg" || die "${f#${ws}/} doesn't show G4 Linux's own ${ours#g4-}"
	done < <(find "${ws}" -name "${name}.svg" -print0)
}
g4_replace_all() {
	local ws=$1 sum f n ours
	# One pass over the whole theme: each file that is one of those pictures becomes ours.
	while read -r sum f; do
		ours=${G4_REPLACE[${sum}]:-}
		[[ -n ${ours} ]] && { cp "${FILESDIR}/${ours}.svg" "${f}" || die; }
	done < <(find "${ws}" -type f -name '*.svg' -print0 | xargs -0 sha256sum)
	# None of them left anywhere, and every name shows ours.
	while read -r sum f; do
		[[ -n ${G4_REPLACE[${sum}]:-} ]] && die "${f#${ws}/} is still a picture G4 Linux replaces (${G4_REPLACE[${sum}]})"
	done < <(find "${ws}" -type f -name '*.svg' -print0 | xargs -0 sha256sum)
	for n in "${G4_REPLACE_NAMES[@]}"; do
		ours=${n#*:}; n=${n%%:*}
		while IFS= read -r -d '' f; do
			cmp -s "$(readlink -f "${f}")" "${FILESDIR}/${ours}.svg" || die "${f#${ws}/} doesn't show G4 Linux's own ${ours#g4-}"
		done < <(g4_app_svgs "${ws}" "${n}")
	done
	for f in "${G4_REPLACE_FILES[@]}"; do
		ours=${f##*:}; f=${f%:*}
		cmp -s "$(readlink -f "${ws}/${f}")" "${FILESDIR}/${ours}.svg" || die "${f} doesn't show G4 Linux's own ${ours#g4-}"
	done
}

g4_own_icons() {
	local ws=$1
	g4_replace "${ws}" g4-files system-file-manager
	g4_replace "${ws}" g4-browser web-browser safari
	g4_replace "${ws}" g4-mail mail-client
	g4_replace "${ws}" g4-store system-software-install softwarecenter softwarecenter-debian softwarecenter-ubuntu software-properties
	g4_replace "${ws}" g4-update system-software-update
	g4_replace "${ws}" g4-photos multimedia-photo-manager shotwell
	# Passwords' keyhole (1password, seahorse, keyring-manager and the rest link to it) and its
	# one-colour glyphs (Passwords' sidebar asks for dialog-password-symbolic); Sound Mixer's
	# note (pavucontrol, kmix, preferences-sound and the rest). Its 16-24 pixel speakers are
# generic and stay.
	g4_replace "${ws}" g4-passwords dialog-password
	g4_replace_files "${ws}" g4-passwords-symbolic status/symbolic/dialog-password-symbolic.svg apps/symbolic/seahorse-symbolic.svg
	g4_replace "${ws}" g4-mixer multimedia-volume-control
	g4_replace_all "${ws}"
	# Passwords' (and the password prompt's) name at 16-32 pixels: WhiteSur's padlocks, and at
	# 32 a link to the grey keyhole tile gtk-dialog-authentication shares. Those stay theirs.
	g4_own_name "${ws}" g4-passwords dialog-password
	# Files' own name, for anything that asks the theme for it.
	ln -sf file-manager.svg "${ws}/apps/scalable/g4-files.svg" || die
	# Files' and Browser's one-colour glyphs (menus, sidebars): the Finder's face and Safari's
	# compass, each one file that nautilus-symbolic, internet-web-browser-symbolic and the rest
	# link to. (Before the 16-pixel pictures are made from the symbolic icons, below.) The App
	# Store's and Photos' one-colour glyphs are generic (squares, a camera): left be.
	cp "${FILESDIR}/g4-files-symbolic.svg" "${ws}/apps/symbolic/system-file-manager-symbolic.svg" || die
	cp "${FILESDIR}/g4-browser-symbolic.svg" "${ws}/apps/symbolic/web-browser-symbolic.svg" || die
	local n want
	for n in nautilus-symbolic:g4-files-symbolic org.gnome.Nautilus-symbolic:g4-files-symbolic \
		internet-web-browser-symbolic:g4-browser-symbolic; do
		want=${n#*:}; n=${n%%:*}
		cmp -s "$(readlink -f "${ws}/apps/symbolic/${n}.svg")" "${FILESDIR}/${want}.svg" ||
			die "${n} doesn't show G4 Linux's own ${want#g4-}"
	done
	einfo "G4 Linux's own Files, Browser, Mail, App Store, Software Update, Photos, Passwords and Sound Mixer in place of WhiteSur's"
}

src_install() {
	bash ./install.sh -d "${ED}/usr/share/icons" -n WhiteSur >/dev/null || die "WhiteSur's install.sh failed"
	# (It makes -dark and -light siblings too: the first is the one G4 Linux uses.)
	rm -rf "${ED}"/usr/share/icons/WhiteSur-{dark,light} || die
	[[ -d ${ED}/usr/share/icons/WhiteSur ]] || die "no WhiteSur theme"
	g4_no_apple_logo "${ED}/usr/share/icons/WhiteSur"
	g4_own_icons "${ED}/usr/share/icons/WhiteSur"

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
	browser web-browser
	mail mail-client
	terminal utilities-terminal
	music rhythmbox
	store system-software-install
	update system-software-update
	settings preferences-system
	activity utilities-system-monitor
	archives file-roller
	pictures eog
	editor accessories-text-editor
	calculator gnome-calculator accessories-calculator
	trash user-trash
	trash-full user-trash-full
	EOF
	dodoc README.md
}
