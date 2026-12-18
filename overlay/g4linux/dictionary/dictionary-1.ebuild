# Dictionary: G4 Linux's dictionary and thesaurus, in the spirit of the Mac's
# (g4-dictionary). Search as you type down a list of words; each entry with its
# pronunciation, its meanings by part of speech with examples, and a thesaurus of
# other words and opposites, every one a link; All, Dictionary or Thesaurus; back and
# forward; the text's size. Look Up (g4-dictionary --look-up): a word chosen in any
# program, its meaning in a small panel by the pointer. And g4-define, a word's meaning
# on the command line, which Search (Command-Space) shows. The words are WordNet's and
# CMU's (g4linux/dictionary-data), read where they lie: nothing loaded, nothing running.
# The words are an App Store add-on, not on the disc: without them Dictionary offers a
# button to their page there.
EAPI=8
inherit toolchain-funcs xdg

DESCRIPTION="Dictionary: G4 Linux's dictionary and thesaurus, with Look Up"
SRC_URI="g4-${P}.tar.gz"
S="${WORKDIR}/dictionary"
LICENSE="GPL-2+"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="fetch mirror"

DEPEND="
	x11-libs/gtk+:3[X]
	dev-libs/glib:2
"
RDEPEND="${DEPEND}
	media-fonts/inter
"
BDEPEND="virtual/pkgconfig"

pkg_nofetch() {
	einfo "${A} is made from the G4 Linux source tree by forge/overlay.sh."
}

src_compile() {
	emake CC="$(tc-getCC)" PKG_CONFIG="$(tc-getPKG_CONFIG)"
}

src_install() {
	emake DESTDIR="${D}" PREFIX=/usr install
}
