# Rot watch

18 December 2026. The build root's Gentoo tree of 13 December 2026; G4 Linux's sets as the tree has them (system-4, desktop-5, apps-5, web-2), the profile's system set and the kernel: 508 packages from Gentoo and 24 of our own or our copies (27 of ours not built yet). Made by scripts/rot-watch.sh: run it with each release.

## Masked in Gentoo (1), or gone from its tree (0)

| Package | Removal | Gentoo's reason | Needed by | Suggested action |
|---|---|---|---|---|
| net-libs/webkit-gtk-2.52.6-r410 | not for removal | CVE infested versions but the last ones that still work on big endian  | g4linux/web | Masked, not for removal: we unmask it knowingly (forge/portage/package.unmask); check the reason still holds, each release. |

## No ppc keyword (3)

| Package | Its ppc keyword | The tree's best for ppc | Needed by | Suggested action |
|---|---|---|---|---|
| media-fonts/jetbrains-mono-2.304 | none | no version with ppc | g4linux/desktop | Ask Gentoo's ppc team to keyword it (it runs on the G4), keeping our package.accept_keywords line until then; or carry it in overlay/. |
| media-libs/libde265-1.1.3 | none | no version with ppc | media-libs/libheif (g4linux/apps) | Ask Gentoo's ppc team to keyword it (it runs on the G4), keeping our package.accept_keywords line until then; or carry it in overlay/. |
| media-libs/libheif-1.23.7 | none | no version with ppc | g4linux/apps | Ask Gentoo's ppc team to keyword it (it runs on the G4), keeping our package.accept_keywords line until then; or carry it in overlay/. |

## No maintainer, with open bugs (8 of the 14 with no maintainer)

| Package | Open bugs | The most pressing | Needed by | Suggested action |
|---|---|---|---|---|
| media-libs/alsa-lib | 5 | [#826930](https://bugs.gentoo.org/826930) media-libs/alsa-lib: consumers fail to build with…; [#978040](https://bugs.gentoo.org/978040) media-libs/alsa-lib-1.2.16 referencing /var/tmp/portage in… | app-laptop/pbbuttonsd (g4linux/system) | Fails to build with newer tools: a last-rites mask may follow; keep a fix in forge/portage/patches/ or a replacement in mind. |
| media-sound/alsa-utils | 5 | [#963903](https://bugs.gentoo.org/963903) media-sound/alsa-utils: alsa-info.sh requires app-text/tree; [#959401](https://bugs.gentoo.org/959401) media-sound/alsa-utils-1.2.14 requires gettext-0.22.5 according to… | g4linux/system | No one looks after it in Gentoo: watch it; offer a fix upstream if it bites us. |
| dev-libs/json-c | 3 | [#979435](https://bugs.gentoo.org/979435) <dev-libs/json-c-0.19: Multiple vulnerabilities; [#971604](https://bugs.gentoo.org/971604) =dev-libs/json-c-0.18 fails: -- Detecting C compiler ABI info CMake… | dev-libs/elfutils (@system) | Security bug open: check whether our build is affected, and patch it in forge/portage/patches/ if it is. |
| x11-terms/xterm | 3 | [#689080](https://bugs.gentoo.org/689080) x11-terms/xterm-351: fails to start with 'open ttydev: I/O error' on…; [#933302](https://bugs.gentoo.org/933302) sys-libs/ncurses-6.4_p20240414 with x11-terms/xterm-390:… | g4linux/desktop | No one looks after it in Gentoo: watch it; offer a fix upstream if it bites us. |
| dev-libs/libbytesize | 2 | [#907808](https://bugs.gentoo.org/907808) dev-libs/libbytesize-2.11 fails to compile with…; [#887161](https://bugs.gentoo.org/887161) dev-libs/libbytesize-2.7 - msgmerge: error while loading shared… | sys-libs/libblockdev (g4linux/desktop) | Fails to build with newer tools: a last-rites mask may follow; keep a fix in forge/portage/patches/ or a replacement in mind. |
| dev-cpp/fast_float | 1 | [#964595](https://bugs.gentoo.org/964595) dev-cpp/fast_float-8.0.2 - [ffmpeg8] QA Notice: Compatibility with… | x11-libs/vte (g4linux/desktop) | No one looks after it in Gentoo: watch it; offer a fix upstream if it bites us. |
| sys-fs/hfsutils | 1 | [#919392](https://bugs.gentoo.org/919392) sys-fs/hfsutils-3.2.6_p15 - tclhfs.c: error: passing argument 2 of… | @system | Fails to build with newer tools: a last-rites mask may follow; keep a fix in forge/portage/patches/ or a replacement in mind. |
| sys-libs/libblockdev | 1 | [#957601](https://bugs.gentoo.org/957601) sys-libs/libblockdev-3.1.1-r1 fails test - ERROR: setUpClass… | sys-fs/udisks (g4linux/desktop) | No one looks after it in Gentoo: watch it; offer a fix upstream if it bites us. |

No maintainer but no open bugs (6): app-dicts/myspell-en, app-eselect/eselect-pinentry, media-libs/alsa-topology-conf, media-libs/alsa-ucm-conf, sys-apps/gptfdisk, x11-apps/luit.

