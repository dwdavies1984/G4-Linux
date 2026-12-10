# The G4 Linux website

The homepage at **https://g4-linux.vercel.app** (Vercel project `g4-linux`).
One static page made from data: plain HTML and CSS, one small script for the
screenshot gallery, no external fonts, trackers or analytics.

## Updating it

```sh
site/update.sh
```

That one command reads every package version from the build root (through the
forge VM, so `bin/forge up` first), checks GitHub for a release, rebuilds
`site/public` and deploys it to Vercel's production URL. Run it whenever
packages have been built or added. Options:

| Option | Does |
| --- | --- |
| `--no-deploy` | everything but the deploy; look at it with `python3 -m http.server -d site/public 8000` |
| `--no-scan` | leave the VM alone and keep `data/packages.json` as it is |
| `--images` | remake the screenshots from `out/screens/` (the list is `data/gallery.json`) |
| `--render` | re-render the PowerBook in the hero with the current `out/screens/art/desktop.png` (a few minutes of the VM, niced) |

Deploying needs the Vercel CLI logged in (`vercel login`), or `VERCEL_TOKEN`
in the environment. The first deploy on a machine creates the project if need
be and links this folder to it in `site/.vercel/` (kept out of git).

## What comes from where

| File | What | Edited by |
| --- | --- | --- |
| `data/site.json` | the words: headings, the dream, roadmap, community, download, footer, links | hand |
| `data/tech.json` | the big version figures, security details, the G4 tuning notes, "Under the hood" | hand |
| `data/catalog.json` | the key packages shown, in groups | hand |
| `data/gallery.json` | the screenshots and their captions | hand |
| `data/machines.json` | the supported Macs (as in the top-level README) | hand |
| `data/packages.json` | every version, and whether it is built yet | `tools/scan.py` (in the VM) |
| `data/release.json` | the latest GitHub release, if any | `tools/release.py` (needs `gh`) |
| `assets/` | `style.css`, `site.js`, icons, and `img/` (made by `tools/images.py`) | hand / tool |
| `build.py` | turns all of that into `public/` (generated, not in git) | |

Versions are never typed into the text. Text in the data files can say
`{v:dev-libs/openssl}` (4.1.1), `{mm:dev-libs/openssl}` (4.1),
`{maj:sys-devel/gcc}` (16), `{kernel}`, `{kernel_mm}`, `{kernel_compiler}`,
`{cflags}`, `{g4_tuned}` (packages built with the G4 flags) and `{updated}`;
`build.py` fills them in and stops if a package has no version.

### When packages are added

- A package added to a set (`overlay/velocity/{system,desktop,apps,media,web}`,
  highest-numbered ebuild) shows up by itself in "Every package in G4 Linux's
  sets" after the next `site/update.sh`.
- To feature it in "Key packages", add one line to a group in
  `data/catalog.json`: `{"name": "…", "atom": "category/package", "text": "…"}`.
- Packages not built yet are marked "Coming in the first release", with the
  version Portage would pick (the highest one our profile's keywords accept,
  including pins in `package.accept_keywords`). The mark goes away once the
  build root has them.

### Screenshots

The pictures come from `out/screens/` (not in git), so the web versions
(WebP at 1024 and 640 wide, and a JPEG for older browsers) are kept in
`assets/img/`. To change the gallery, edit `data/gallery.json` and run
`site/update.sh --images`. The pictures show the look with Apple's wallpapers,
icons and San Francisco (a personal build); the page says so, and that the CD
ships G4 Linux's own artwork. Keep the note under the gallery true if the
pictures change, especially what in them is a sample value under emulation.

### The first release

The download buttons always point to
`https://github.com/dwdavies1984/G4-Linux/releases/latest`. With no release yet
the page says the first release is on its way; once there is one,
`site/update.sh` records its name, date and ISO size and the page shows them.

## A custom domain

Add the domain to the `g4-linux` project (Vercel dashboard, Domains, or
`vercel domains add example.org g4-linux` from `site/`), set the DNS records
Vercel shows, then put the new address in `"url"` in `data/site.json` (it is
used for the canonical link, the sitemap and the social-media card) and run
`site/update.sh`.

## Deploying from GitHub instead (optional)

`site/update.sh` uploads only the finished `public/` (see `.vercelignore`).
To have Vercel build on every push instead, connect the repository to the
project with Root Directory `site`, Build Command `python3 build.py` and Output
Directory `public`. The package versions then come from the committed
`data/packages.json`, so keep running the scan before committing.

## Checking facts

Everything on the page should stay true of the current build. A few things
were checked against it and are worth re-checking when they change:

- curl: Gentoo masks HTTP/3 and QUIC on 32-bit PowerPC, and `ech` is not
  enabled, so the page does not claim HTTP/3 or Encrypted Client Hello. If the
  profile unmasks them and curl is rebuilt with them, add them to the curl
  lines in `data/tech.json` and `data/catalog.json`.
- Post-quantum key exchange is claimed for OpenSSL and OpenSSH, which offer it
  by default. GnuTLS (used by the browser through glib-networking) has ML-KEM
  built in but does not offer it by default.
- "Built for the G4": `{g4_tuned}` counts the packages in the build root built
  with `-mcpu=7450`; the rest still come from Gentoo's stage3.
- Window Maker's Genie effect is described as coming next until it is in
  `forge/portage/patches/x11-wm/windowmaker/0001-mac-style.patch`.
