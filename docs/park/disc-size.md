# Tasman on a CD-R: what takes the space, and the trims

17 December. 2026.12.5 was 768 MB and needed a DVD. With Qt, VLC and the rest gone, and
the trims below, Tasman fits a 700 MB CD-R with room to spare.

## How it was measured (overlay/.shchk/disc/)

- **measure.py** works out the packages the image keeps, from the build root. That is
  the profile's system set and Tasman's four sets (system-3, desktop-4, apps-5, web-2),
  followed through each installed package's RDEPEND and PDEPEND, as `emerge --depclean`
  keeps them. On 2026.12.5's own tree it found 650 of the 656 packages that depclean
  actually kept; the six it missed are eselect modules and locale-gen, all tiny.
- Each package's files are counted less what forge/image.sh removes (documentation,
  info, other languages), and compressed as mksquashfs does: xz with the PowerPC filter
  and 1 MiB blocks. The same estimate over 2026.12.5's whole tree gave 719 MiB against
  its real 709 MiB, so it reads 1.4% high.
- Results are in out/disc/: packages.tsv and dirs.tsv. whatif.py gives each trim's
  saving, unowned.py the files no package owns, and single.py the single-user libraries.

## Tasman as the recipe stood (estimate)

| | MiB on the disc |
|---|---|
| 604 packages (calibrated) | 463 |
| Ours not built yet: WhiteSur ~6, WordNet and the pronunciations ~13, the 24 programs ~6 | ~25 |
| Files no package owns: Portage's repositories 56, stray distfiles 51, the package database 14, other kernels' modules 8, the rest ~6 | ~135 |
| **root.sfs** | **~622** |
| The CD around it: vmlinux 20, initramfs 1, GRUB ~2 | ~23 |
| **The disc** | **~645 MiB (676 MB)** |

An 80-minute CD-R holds 703 MiB. As the recipe stood it would just fit, with too little
headroom.

Largest packages: gcc 68.5, the kernel package 30 (three kernels), MuPDF 28 (its fonts),
WebKit 26, Perl 12.5, the colour emoji font 12.2, git 11.3, GRUB 11.1, Python 10.9, ICU
10.6, yt-dlp 10.3, FFmpeg 9.4, glibc 8.7, urw-fonts 8.6 and vim-core 8.5 (MiB). Mesa is
already built without LLVM (the profile's `media-libs/mesa -llvm`), so there is no LLVM
on the disc.

## Made (forge/image.sh, forge/portage): ~114 MiB, at no cost to anyone

| Trim | MiB | What it costs |
|---|---|---|
| Source tarballs left in /var/cache/distfiles | 51 | nothing: they leaked in after the copy step |
| Only this release's kernel (the build root keeps the earlier ones) | 20 | nothing |
| Other kernels' modules, owned by no package | 8 | nothing |
| MuPDF without Source Han Serif and DroidSansFallbackFull (`-DTOFU_CJK_EXT`, package.env) | ~18 | CJK text in a PDF or EPUB that doesn't embed its fonts is drawn in DroidSansFallback (sans) |
| URW fonts: Books' three faces as OpenType (they came four times over, 35 faces) | ~7.5 | nothing: Books offers only P052, C059 and Nimbus Roman |
| The thesaurus (/usr/share/mythes: LibreOffice's) | ~3.5 | nothing reads it |
| Static libraries and .la files (not GCC's own, nor *_nonshared.a) | ~4 | nothing links on the Mac |
| The white cursor theme (only macOS is used) | 2.6 | nothing |

That puts the disc at about **531 MiB (557 MB)**, roughly 170 MiB under a CD-R. The MuPDF
saving needs MuPDF rebuilt in the build root (package.env); the rest happen at the next
`bin/forge image`.

## Proposed: each one's saving and what it costs

| Trim | MiB | Costs a user |
|---|---|---|
| The compiler: GCC less its run-time libraries, and binutils | 57 + 6 (67 + 6 if g4-session runs `xrdb -nocpp`; xrdb needs cpp and cc1 otherwise) | no C or C++ compiling on the Mac until "Developer Tools" are added from the App Store |
| Portage's copy of the repositories (/var/db/repos/gentoo) | ~50 | g4-update fetches them with every update anyway. A store install before the first update would need `g4` to fetch the signed snapshot first (installer/g4) |
| Manual pages | 21.6 | `man` has nothing until a "Manual Pages" add-on |
| GTK 4 and gtkmm, for Transmission's window alone | 14.4 | a second toolkit for one program. Torrents could be transmission-daemon with a small GTK 3 window of ours (or its web page in Browser) |
| git, and with it Perl (weechat also needs `-perl`) | 11.3 + 12.8 | git from the App Store; weechat without Perl scripts |
| Headers (/usr/include) | 11.3 | with the compiler: nothing builds on the Mac without Developer Tools |
| WordNet as a download when Dictionary first opens | ~12 | Dictionary needs a connection the first time |
| The colour emoji font for a black and white one | ~10 | emoji in one colour |
| vim for nano (virtual/editor) | 10 | `vi` users add vim from the App Store |
| X bitmap fonts other than ISO 10646 and Latin-1 (font-misc-misc) | 3.3 | fonts.dir to be remade; xterm and the lock screen's last-resort text use these |

## Libraries that only one program uses (the standing rule: docs/plan-27.md §3a)

- **GTK 4 with gtkmm, glibmm, cairomm, pangomm and libsigc++**: only Transmission. Replace
  its window (see above); then no second toolkit.
- **pycryptodome and QuickJS (quickjs-ng)**: only yt-dlp (some extractors; YouTube's
  challenges). yt-dlp stays for the browser's YouTube.
- **urw-fonts**: only Books (trimmed to its three faces, above).
- **libopenmpt**: only FFmpeg's tracker-module support (`media-video/ffmpeg -openmpt`,
  0.9 MiB).
- **imlib2**: only scrot, which only Help sessions use (g4-shell takes the screenshots):
  0.5 MiB. Help could use `import` or g4-shell's own capture.
- **spirv-tools**: only Mesa (1.9 MiB). Check which of Mesa's features wants it at run
  time (Vulkan?), and leave it out if none of our chips use that.
- One program each, but its own feature (keep): vte (Terminal), gtksourceview (Text),
  taglib (Music), libheif (Pictures), libisoburn (Disk Utility's burning), libplacebo
  (mpv), cryptsetup (udisks), Mesa Amber (the older Radeons and GeForces).
