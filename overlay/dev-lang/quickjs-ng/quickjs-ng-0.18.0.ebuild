# QuickJS-ng: modern JavaScript (ES2023 and later) in a small engine, with the
# qjs runtime. Node.js has no 32-bit PowerPC port; this runs on the G4.
# Not in Gentoo's tree. Upstream's suite on the emulated G4 (scripts/tests/qjs-be-each.sh):
# 91 of 93 pass; Array.fromAsync leaves objects behind at exit (a debug-build
# assertion; results are right). x86-64 passes all of them.
EAPI=8

inherit cmake

DESCRIPTION="A small, embeddable, modern JavaScript engine and the qjs runtime"
HOMEPAGE="https://quickjs-ng.github.io/quickjs/"
SRC_URI="https://github.com/quickjs-ng/quickjs/archive/refs/tags/v${PV}.tar.gz -> ${P}.tar.gz"
S="${WORKDIR}/quickjs-${PV}"
LICENSE="MIT"
SLOT="0"
KEYWORDS="ppc"
RESTRICT="test"

src_configure() {
	local mycmakeargs=(
		-DQJS_BUILD_EXAMPLES=OFF
		-DQJS_BUILD_WERROR=OFF
		-DQJS_ENABLE_INSTALL=ON
	)
	cmake_src_configure
}
