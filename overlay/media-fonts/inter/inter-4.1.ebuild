# Inter: the desktop's typeface. Only the weights G4 Linux uses.
EAPI=8
inherit font

DESCRIPTION="A clear typeface for screens, used throughout G4 Linux's desktop"
HOMEPAGE="https://rsms.me/inter/"
SRC_URI="https://github.com/rsms/inter/releases/download/v${PV}/Inter-${PV}.zip"
S="${WORKDIR}"
LICENSE="OFL-1.1"
SLOT="0"
KEYWORDS="ppc"
BDEPEND="app-arch/unzip"

FONT_S="${WORKDIR}/extras/ttf"
FONT_SUFFIX="ttf"
DOCS=( LICENSE.txt )

src_unpack() {
	default
	cd "${FONT_S}" || die
	find . -name '*.ttf' ! -name Inter-Regular.ttf ! -name Inter-Italic.ttf \
		! -name Inter-Medium.ttf ! -name Inter-SemiBold.ttf ! -name Inter-Bold.ttf -delete || die
}
