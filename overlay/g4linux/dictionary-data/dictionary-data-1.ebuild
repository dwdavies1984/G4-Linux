# The words for Dictionary (g4linux/dictionary): Princeton's WordNet 3.1 (meanings,
# examples, synonyms, opposites; its own database files, which Dictionary searches in
# place) and the CMU Pronouncing Dictionary (sorted, for the pronunciations). Only the
# files Dictionary reads: not WordNet's programs (which want Tcl/Tk, as Gentoo's
# app-dicts/wordnet does), its sense index or its lexicographer's files. A package of
# their own, so an update to Dictionary doesn't bring the 31 MB of words again.
EAPI=8

CMU_COMMIT=74790861f652b15e4ac49015a90074ad62a27690
DESCRIPTION="English words for Dictionary: WordNet 3.1 and the CMU Pronouncing Dictionary"
HOMEPAGE="https://wordnet.princeton.edu/ https://github.com/cmusphinx/cmudict"
SRC_URI="
	https://wordnetcode.princeton.edu/wn3.1.dict.tar.gz
	https://raw.githubusercontent.com/cmusphinx/cmudict/${CMU_COMMIT}/cmudict.dict -> cmudict-${CMU_COMMIT:0:8}.dict
"
S="${WORKDIR}/dict"
LICENSE="Princeton BSD-2"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="mirror"

src_unpack() {
	unpack wn3.1.dict.tar.gz
}

src_install() {
	insinto /usr/share/g4linux/dictionary
	local p
	for p in noun verb adj adv; do
		doins index.${p} data.${p} ${p}.exc
	done
	# One line a word, comments off, in byte order: Dictionary finds a word by halving.
	sed -e 's/ *#.*//' "${DISTDIR}/cmudict-${CMU_COMMIT:0:8}.dict" | LC_ALL=C sort > "${T}/pronounce" || die
	doins "${T}/pronounce"
}
