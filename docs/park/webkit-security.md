# WebKitGTK security: the 2.52 line on our own (2026-12-18)

G4 Linux ships WebKitGTK 2.52.6. Upstream removed 32-bit JSValues in August 2026 (29ceb3c03d), so 2.52 is
the last line that runs on a G4, and from here on its security is ours. This is the inventory of every
WebKitGTK/WPE advisory from WSA-2025-0001 to WSA-2026-0007, every WebKit CVE in Apple's notes since Safari
26.6 (the last release before 2.52.6), and the WebKitGTK CVEs Red Hat filed at NVD, each judged against the
code 2.52.6 actually has and the features this build compiles in.

Markers for scripts/security/webkit-watch.py (it reports only what is newer than these, and any CVE id not
in this file):
- webkit-watch: webkitglib/2.52 03b8919f00ffb620ffcd1c2e073610fa2c5d167b
- webkit-watch: webkitglib/2.54 4bd62eaed7ad38e87817e40b582119fabb89827e
- webkit-watch: apple-notes-through 2026-12-14

## Summary

449 CVEs inventoried: 397 from WSA-2025-0001 to WSA-2026-0007, 47 more from Apple's notes (Safari 26.6 to
27.3, iOS/iPadOS/macOS where they differ), 5 WebKitGTK CVEs from Red Hat at NVD.

| | CVEs |
|---|---|
| Fixed in the 2.52.6 release itself (WSA-2025-0001 to WSA-2026-0005) | 139 |
| Bundled third-party code not reachable here: ANGLE 132 (built, WebGL off everywhere), Skia 79 (not built) | 211 |
| Fixed upstream after 2.52.6 in code this build leaves out: JIT 11, WebAssembly 7, Apple platforms 9, WebGPU 3, WebRTC 2, other 5 | 37 |
| **Reach 2.52.6 and fixed by G4 Linux** | **34** |
| ... by 0000 (the webkitglib/2.52 branch to 94b52db2) | 14 |
| ... by 0005-0016 (ported in December, update 2) | 12 |
| ... by 0100-0107 (new, this round) | 8 |
| Reach 2.52.6, not fixed: CVE-2026-64753 (cache partition, a 33-file refactor) | 1 |
| Unknown: the fix is not public yet (Safari 27.3's 14, WSA-2026-0007's 6, WSA-2026-0006's 5, Red Hat's 2) | 27 |

Beyond the CVEs: WebKitGTK cherry-picks Apple's security fixes into webkitglib/2.54 weeks before an advisory
names them, most with only an rdar:// number. Since 2.54.0 (16 Sep) 123 such commits touch code; 39 of them
apply to 2.52 and are now patches 0110-0151 (below); the rest are JIT/WebAssembly/Cocoa/ANGLE-only, already
in 2.52, or queued (see "Queue"). Several of Safari 27.3's 14 unpublished fixes are probably among these.

All 47 new patches (0100-0151) apply in the ebuild's order on a clean 2.52.6 after 0000-0019 and the browser
builder's 0020-0025 (patch-order-check.sh: ALL APPLY). They go into the post-image WebKit build
(net-libs/webkit-gtk-2.52.6-r410, private repo) and need that build and a run on the emulated G4 before they
are committed to forge/portage/patches.

## The risk picture

- **The engine is the weakest point of the system, and is now patched by us alone.** Of the 94 Apple and
  WebKitGTK CVEs fixed upstream after 2.52.6 (not counting bundled ANGLE/Skia), 32 reach this build, 37 don't
  (no JIT, WebAssembly, Skia, WebGPU or WebRTC here) and 25 can't be judged until their fixes are public.
  Each round we have to port the third that reaches us, more of it by hand as 2.54 moves away from 2.52.
- **Open now:** 27 CVEs whose fixes are not public. 14 are Safari 27.3's (14 Dec), and WebKitGTK 2.54.5 came out
  the same day without an advisory yet: WSA-2026-0008 will name their commits. Two matter most:
  CVE-2026-113897 (a web-content sandbox escape, in 2.54.3) and CVE-2026-146739 (drag-and-drop of javascript:
  URLs runs script in the target page's origin; drag support is built). The watcher flags both sources.
- **The sandbox helps.** g4-browser runs pages in bubblewrap with seccomp, so a web-process bug still needs
  a second bug (UI process, kernel, X11) to escape. 0107 (DMA-BUF plane vectors) and 0138/0146 (navigation
  IPC checks) close three such second steps. X11 itself is not isolated: any web-process escape reaches the
  whole session.
- **No JIT is a real advantage:** 11 of this round's CVEs and many of 2.54's unattributed fixes are in the
  DFG/FTL/YarrJIT, which C_LOOP builds don't contain. JavaScriptCore's runtime and the LLInt still take fixes
  (0100, 0113, 0125, 0151).
- **ANGLE is dead weight.** It is compiled in only because the ebuild sets ENABLE_WEBGL=ON; WebGL is turned
  off in every WebKit view on the disc (g4-browser, Mail), so its 132 CVEs don't reach pages. Building with
  -DENABLE_WEBGL=OFF (the ebuild already does it for x86 without SSE) would remove that code from the library
  and with it a whole class of future CVEs. Recommended for the next WebKit build that isn't a hotfix.
- **Big-endian makes us the only tester.** No one else runs this code big-endian; a backport that is right on
  x86 can still misbehave here (the CompactVariant crash fixed by 0002 was such a bug). Each security build
  should load the upstream tests that came with the patches (under LayoutTests/ and JSTests/ in them) in the
  emulated G4.

## What this build has (the filter used below)

C_LOOP JavaScriptCore: no JIT, DFG, FTL, B3, Yarr JIT or WebAssembly (IPInt/BBQ/OMG). Cairo, not Skia
(big-endian). ANGLE compiled, WebGL off at run time. Not built: WebRTC/libwebrtc, WebGPU, WebXR, EME, Web
Authentication, speech synthesis and recognition, PDF.js, Gamepad. Built: video, MSE, MediaStream
(getUserMedia, no WebRTC), Web Audio, WebCodecs (all through GStreamer), XSLT (system libxslt), MathML,
notifications, OffscreenCanvas (also in workers), service and shared workers, IndexedDB, drag and drop,
geolocation (GeoClue), remote inspector, the GPU process (compiled in), DMA-BUF/GBM, the
bubblewrap sandbox. "Apple platforms" below means Cocoa-only code (AVFoundation, CoreGraphics, Lockdown Mode,
Private Relay, webarchive quarantine, pointer authentication) or the Safari application.

## Patches 0100-0151 (security backports)

Numbers 0100-0199 are reserved for security backports (0020-0024 speed, 0030+ JIT are other builders').
0100-0107 fix named CVEs; 0110-0151 ("wk254") are fixes from Apple's Safari branches that WebKitGTK took into
webkitglib/2.54 without a CVE yet. Each file's header names its CVE (or rdar), the upstream commit on
webkitglib/2.54 and its origin, how it was ported, and the upstream test, which is included in the patch
where upstream has one. Ports marked "as published" applied to 2.52 with fuzz at most 1, or with more fuzz
and every hunk's placement checked against upstream by hand (fuzz had put hunks of 0117, 0124 and 0147 in the wrong
place, caught by verify.py or by eye and redone by hand; two others with the same problem were dropped).

| Patch | What | Upstream | Port |
|---|---|---|---|
| 0100 | CVE-2026-145407: reject bytecode streams too large for BytecodeIndex | fa8479017254 | as published |
| 0101 | CVE-2026-132509: SMIL retargeting re-entered from a load event reads past a HashMap | b3896b9c11b7 | as published |
| 0102 | CVE-2026-145416: keep inherited sandbox flags when an iframe's sandbox attribute changes | ee8cdc5207ca | as published |
| 0103 | CVE-2026-145410: no script while keyframes are interpolated (commitStyles use-after-free) | 9e56611abb96 | hand port |
| 0104 | CVE-2026-145424: every dynamic import() is a CORS request (no cookies cross-origin) | 04164704850c | as published |
| 0105 | CVE-2026-112702: ReadableStream.tee() and TransformStream read builtin results by index | 5e69be765aed | hand port |
| 0106 | CVE-2026-132520: IndexedDB object store identifiers start above those already on disk | 3596e9af92ba | adapted (IPC field) |
| 0107 | CVE-2026-135055: UI process checks DMA-BUF plane vectors from the web process | 7f5f4ad7fe55 | hand port |
| 0110 | Crash in IdTargetObserver::~IdTargetObserver() when a <link rel=expect> outlives its shadow root | c2bb30910768 | as published |
| 0111 | Use-after-free of WorkerOrWorkletThread during worker thread startup | 0cd41270aecb | as published |
| 0112 | use-after-free in Document::invalidateNodeListAndCollectionCaches: ~CachedLiveNodeList gates dereg | e8ed8f15d4f9 | as published |
| 0113 | [JSC] FinalizationRegistry keeps a dangling unregister-token key after the token is collected | 3b3e559a802c | as published |
| 0114 | GC does not keep shadow host alive when only a node in its shadow tree is referenced by JS | d0866cbd589a | as published |
| 0115 | Cross-thread use-after-free of AudioWorkletMessagingProxy in AudioWorkletGlobalScope::registerProc | beae4c2426f2 | as published |
| 0116 | EventListenerMap tears down its entries without the lock that GC threads read them under | d2749712ffaa | as published |
| 0117 | GC-thread use-after-free in root(CSSRule*): the parent-pointer walk races rule teardown | 6018820559f8 | hand port |
| 0118 | Prevent reentrant script during CSSFontFace client notification | 155bd63044dc | as published |
| 0119 | FilterImage::copyPixelBuffer leaves its destination uninitialized when the copy fails | d0bd9d768d3e | as published |
| 0120 | AbortSignal wrapper owner must not clear m_sourceSignals on GC marker threads | 7f4db1177091 | as published |
| 0121 | Trusted Types enforcement for event handler attributes can be disabled process-wide from a worker | a83fd6328ae0 | as published |
| 0122 | RenderLayer::updateTransformFromStyle should not try to compute box size when renderer is detached | 6b6c25f2bf0b | as published |
| 0123 | [MSE] Track change callbacks on VideoTrackPrivate/AudioTrackPrivate can be destroyed while they ar | 2a45ea59e241 | as published |
| 0124 | Fix FontMetrics reference UAF | 8bc332a65b79 | hand port |
| 0125 | [JSC] getInternalProperties() can dereference a freed FinalizationRegistry unregister token | f0601d046bb4 | as published |
| 0126 | JavaScript `import ... with { type: "json" }` can inadvertently load the JSON as JavaScript | 9715f4680a3e | as published |
| 0127 | Integer division by zero in InlineContent::boxesForRect() when all line boxes have zero height | 11a30115acdb | as published |
| 0128 | SameSizeAsInlineItem::type bitfield width is out of sync with InlineItem::m_type | 6374ac8dbb03 | as published |
| 0129 | DOM API allows a document fragment to be inserted into its own descendent | faa37864349f | as published |
| 0130 | BaseAudioContext::removeAutomaticPullNode() can leave a dangling AudioNode pointer in m_renderingA | bb4ad22e54cf | as published |
| 0131 | IDBCursor::continuePrimaryKey() uses cursor state validated before key conversion runs script | 1cdaf1427d3e | as published |
| 0132 | TextEvent::m_inputType is uninitialized in the default constructor | 38579d5ab8bf | as published |
| 0133 | Disallow script during Style::Builder property application | 324247303420 | as published |
| 0134 | AX: Use-after-free in AccessibilityNodeObject::computeCellSlots iterating a live accessibility chi | 9268cdfd0fc8 | as published |
| 0135 | [WebKit Networking] Unescaped RegistrableDomain concatenation into SQL in | 3b6419e9575a | as published |
| 0136 | ContentRuleList not consulted for 103 Early Hints rel=preconnect in EarlyHintsResourceLoader::star | e10b1d3ce437 | as published |
| 0138 | [WebKit Process Model] decidePolicyForNavigationAction does not consumeIfNotVerifiablyFromUIProces | 06b03df0062b | as published |
| 0139 | Require a path-separator boundary when matching granted file:// paths | 66d7cd3a55a0 | as published |
| 0140 | WebContent process crashes with an invalid WebProcess_CreateWebPage message when a client passes a | 263fe1656d6b | as published |
| 0143 | Use-after-free in SQLiteIDBBackingStore::unregisterCursor in the Networking process | e49a96543072 | as published |
| 0144 | [macOS] UAF: Locker in ThreadedScrollingTreeScrollingNodeDelegate::createTimer binds to freed Scro | 84328fd5476c | as published |
| 0145 | Use-after-free in CSSSegmentedFontFace::fontRanges | 19da74508b22 | as published |
| 0146 | (processForNavigationInternal trusts unvalidated NavigationActionData.requester for same-site deci | ea9e6d53a53d | as published |
| 0147 | Use-after-free in Node::shadowIncludingRoot due to ShadowRoot::m_shadowIncludingRoot | d4579e7e0c5f | hand port |
| 0148 | Use after free of DocumentFragment through m_shadowIncludingRoot | d7454256e870 | hand port |
| 0149 | heap-use-after-free in Style::commitRelations via MatchResultCache | cf4f6035526e | hand port |
| 0150 | [WebCore] Out-of-bounds write in CSSStyleSheet::insertRule — replaceSync fast path mutates shared  | 113c7e1739c5 | hand port |
| 0151 | [JSC] Check for exception after calling JSString::view | 5c748f5b8357 | partial (C_LOOP half) |

Dropped from the round: 169e6e30662d (transcodeChosenFiles is PLATFORM(MAC) only), e64a4f86c077
(CVE-2026-112666: 2.52 has no customizable-select ::checkmark), 20b4e50ef04a (superseded upstream by the change
in 0148), c622873bef10 (CVE-2026-112653: DFG-only barrier elision).

## Queue: applicable, not yet ported

Fixes on webkitglib/2.54 that reach 2.52 but need more than a mechanical port. In rough order of value:

| Upstream | What | Why not yet |
|---|---|---|
| 71730beeaf06 | CVE-2026-64753: cache partition can disagree with firstPartyForCookies (cross-site disclosure) | 33-file refactor of ResourceRequest |
| d48098f7a553 | [JSC] Better enforce Parser arena rules (parser memory safety, reaches C_LOOP) | 87 hunks, 1 rejects |
| 7e5e5b46f262 | Stale reference sibling from Node::before()/after() reaches insertBeforeCommon() | 1 of 3 hunks rejects (after 0129) |
| 0292d76bb46f | Use-after-free of Node: referencingNodeCount out of sync | 1 of 9 rejects |
| 4deea5cef5cd | Use-after-free in CSSFontSelector::opportunisticallyStartFontDataURLLoading | 1 of 3 rejects |
| cfaff08c9259 | IntersectionObserver GC-thread data race, use-after-free | 9 of 14 reject |
| 6ff30b70a9c4 | ResizeObserver GC-thread data race, use-after-free | 1 of 2 rejects |
| 7dbbd70b1e43 | GC-thread double free: JSCSSRuleListOwner creates CSSOM wrappers off the main thread | 1 of 13 rejects |
| e0a11da92d3a | Use-after-free of TrackOpaqueRoot (GC helper thread vs setTrackList) | 1 of 4 rejects |
| b1ad86f614ab | MediaPlayer::attemptSniffAndReload() frees the engine outside the audio lock | 1 of 7 rejects |
| b6cf002f2628 | JSDOMMapLike.cpp is missing exception checks | 1 of 5 rejects |
| b964cbe9527f | Cross-site leak via CSP blockedURI for object/embed redirects | 2 of 3 reject |
| 7944a527d02d | Missing same-site check on targetBackForwardItemIdentifier (process model IPC) | both hunks reject |
| 17a44f5ccdc9 | ProvisionalPageProxy forwards unallowlisted sync messages (IPC) | rejects |
| 6c3da5f4d3d1 | Shared resource cache compares process identities wrongly (IPC) | rejects |
| a9029296c826, 379428c13728 | Cached same-origin redirects revalidated against the wrong URL (cross-origin header merge) | rejects |
| dcf9ff965126 | Network process should validate download IDs from the web process | 6 of 29 reject |
| 947a9f4e967b, e9f28cd6b422 | Drag-and-drop IPC: PropagateDragAndDrop target frame, startDrag message checks | rejects / missing file |
| 91086f81084b | Validate WebPageProxyIdentifier from the web process against a per-process allow-list | large, files missing |
| f954aa1d1392 | SharedWorker process placement spoofing | 15 of 39 reject |
| a32be22e3e35 | Dedicated workers ignore their owner's cross-origin isolation | needs a new file |
| b55ad92ef638 | UAF from mutating m_inDocumentShadowRoots while iterating | file layout differs |
| c379afe13dd0, 2d2041cf284f | Network-process service-worker crashes (null m_loader; SWServer re-entry) | crash fixes; one hunk needs hand placement |

## Process (each release, and whenever the watcher says so)

1. `python3 scripts/security/webkit-watch.py` (stdlib only; plain GETs of webkitgtk.org, support.apple.com,
   NVD and the GitHub API with a generic User-Agent). Exit 0 nothing new, 1 something new, 2 a source failed.
   It lists new advisories, Apple notes and NVD entries whose CVEs are not in this file, and new commits on
   webkitglib/2.52 and /2.54 after the markers above ("SECURITY?" marks Apple picks and rdar:// fixes).
2. For each new item, find the fix: the commit on webkitglib/2.54 whose message (not just the cherry-pick
   header: Igalia batches unrelated picks under one tracking bug) names the bug, else main. Judge it by the
   files it touches against "What this build has": JIT (dfg/ftl/b3/jit/yarr JIT), wasm, Cocoa/.mm, WebGPU,
   libwebrtc, ANGLE/Skia are out; everything else is checked against the 2.52 code.
3. Port into the private tree (overlay/.shchk/wksec: setup-tree.sh, series, rebuild.sh, try.sh with fuzz 1,
   verify.py, export.sh), number it 01NN, and check order with the browser builder's patch-order-check.sh.
   Never fuzz past 1 without checking each hunk's place; never test with exploit code, only upstream tests.
4. Add the CVE to the tables here, move the markers, and hand the patches over for the next WebKit build.

## Other exposed libraries (part 4)

The browser hands untrusted input to these. All come from Gentoo and get its security updates as long as
their ppc keywords hold, except where G4 Linux patches or pins them: there we are on our own too.

| Library (version on the disc) | Reached by | Gentoo keyword | G4 Linux changes | Who keeps it safe |
|---|---|---|---|---|
| media-video/ffmpeg 8.1.3 | web video and audio (gst-libav: H.264, AAC, MP3), Videos | ppc | **55 AltiVec patches** (VP9, H.264, HEVC, AAC/SBR, Opus, resampling, swscale) | Gentoo for upstream fixes; **us** for our own SIMD code, which sits in the decoder hot path and must be re-checked (checkasm) on every bump |
| media-libs/dav1d 1.5.4 | AV1 video, and **AVIF images on any page** (libavif uses dav1d) | ppc | 6 AltiVec patches (from PowerPC Ports) | Gentoo + **us** for the AltiVec kernels (g4-browser ranks dav1d's GStreamer decoder down, but AVIF still decodes through it) |
| media-libs/gst-plugins-base 1.26.11 (+ good/bad/ugly, gst-libav) | media pipeline, demuxers | ppc | 1 patch (big-endian pixel order) | Gentoo; our patch must follow bumps |
| net-libs/libsoup 3.6.6, net-libs/glib-networking 2.80.1 | all HTTP(S), cookies, HTTP/2 | ppc | none | Gentoo |
| net-libs/gnutls 3.8.13 (glib-networking's TLS), dev-libs/openssl 4.1.1 | TLS | gnutls ppc; openssl **~ppc** (accepted testing) | none | Gentoo; openssl follows ~ppc |
| dev-libs/libxml2 2.15.4, dev-libs/libxslt 1.1.45 | XML documents, XSLT, SVG | ppc | none | Gentoo; Apple fixed a libxslt double free in Safari 27.3 (CVE-2026-125350, fix not public): watch libxslt |
| media-libs/libjpeg-turbo 3.1.4.1, libpng 1.6.59, libwebp 1.6.0, libavif 1.4.2, giflib 6.1.3 | images on every page | ppc (libavif **~ppc**) | none (WebKit's own decoders carry 0021/0022) | Gentoo |
| media-libs/harfbuzz 12.3.2, freetype 2.15.0, fontconfig 2.18.4, woff2 1.0.2 | web fonts | ppc | none | Gentoo |
| dev-libs/icu 78.3, dev-db/sqlite 3.53.4, dev-libs/libgcrypt 1.12.4, dev-libs/expat 2.11.0, media-libs/lcms 2.19.1 | text, storage, crypto, colour | ppc | none | Gentoo |
| media-libs/mesa 26.2.7 | X clients, the compositor; WebGL is off | ppc | **overlay copy + 4 nv30 patches** | **us** (the overlay pins it) |
| media-video/vlc 3.0.24, net-libs/librist 0.2.11 | Videos/VLC: local files and streams the user opens | **amd64 only, pinned** (=3.0.24) | pinned | **us**: VLC gets no update until the pin moves |
| media-libs/libheif 1.23.7, libde265 1.1.3 | HEIF/HEVC images (gdk-pixbuf, ImageMagick) | `**` (any keyword) | none | Gentoo, untested on ppc |
| sys-apps/bubblewrap 0.13.0, sys-libs/libseccomp 2.6.1 | the browser sandbox | ppc | none | Gentoo |
| sys-kernel/g4linux-kernel 7.3.8 | everything after an escape | own package | own config + patches | **us** (our own build of Linux 7.3.y) |

## Seen and not ours

CVEs the watcher's sources name that are not in WebKit or not on the disc: CVE-2026-115683,
CVE-2026-118598 and CVE-2026-77682 (Epiphany, the GNOME browser; G4 Linux ships g4-browser), CVE-2026-136628
(Wails' WebKitGTK message handler), and WordPress plugins and Loofah (HTML sanitisers) that mention WebKit.

## Inventory

Columns: the CVE; where it was listed (the WebKitGTK advisory, else the Apple note, else NVD); the component
Apple names; whether it reaches G4 Linux's 2.52.6; why; what we did. "Fixed" means fixed by a G4 Linux patch
(0000 = the webkitglib/2.52 branch commits in 0000-webkitglib-2.52-branch-to-94b52db2.patch).

### A. Reach this build (fixed, open, or fix not yet public)

| CVE | Source | Component | Affected? | Why | Action |
|---|---|---|---|---|---|
| CVE-2026-64753 | WSA-2026-0006 | WebKit | Yes | cache partition could disagree with firstPartyForCookies (71730beeaf06, 33 files); code is in 2.52 | deferred: large refactor, see Open items |
| CVE-2026-64778 | WSA-2026-0006 | WebKit History | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (WebKit History); WSA says fixed in 2.54.0 | watch |
| CVE-2026-64779 | WSA-2026-0006 | WebKit Storage | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (WebKit Storage); WSA says fixed in 2.54.0 | watch |
| CVE-2026-64781 | WSA-2026-0006 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.0 | watch |
| CVE-2026-64782 | WSA-2026-0006 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.0 | watch |
| CVE-2026-65351 | WSA-2026-0006 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.0 | watch |
| CVE-2026-112599 | WSA-2026-0007 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.0 | watch |
| CVE-2026-112626 | WSA-2026-0007 | WebKit JavaScript Bindings | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (JavaScript bindings); WSA says fixed in 2.54.3 | watch |
| CVE-2026-112684 | WSA-2026-0007 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.3 | watch |
| CVE-2026-112693 | WSA-2026-0007 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.3 | watch |
| CVE-2026-113897 | WSA-2026-0007 | WebKit Process Model | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (web-content sandbox escape, process model); WSA says fixed in 2.54.3 | watch: high priority |
| CVE-2026-113904 | WSA-2026-0007 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches); WSA says fixed in 2.54.3 | watch |
| CVE-2026-125350 | Safari 27.3 | libxslt | Unknown | libxslt double free, WebKit bug 330608: Apple ships its own libxslt; G4 Linux uses Gentoo's dev-libs/libxslt. Fix not public | watch libxslt upstream and Gentoo |
| CVE-2026-132408 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-132415 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-132452 | Safari 27.3 | WebKit Process Model | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (process model) | watch |
| CVE-2026-132512 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (2.54 tracking bug 326635 carries an unrelated Cocoa change, 880989397584) | watch |
| CVE-2026-132514 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-132515 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-132517 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-132521 | Safari 27.3 | WebKit Storage | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) (WebKit Storage) | watch |
| CVE-2026-145377 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-145397 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-145405 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-145406 | Safari 27.3 | WebKit | Unknown | "An app may be able to read sensitive location information" (bug 329816): fix not public; GTK has Geolocation through GeoClue | watch |
| CVE-2026-145409 | Safari 27.3 | WebKit | Unknown | fix not public yet (no commit names the bug on main, webkitglib/2.54 or Safari branches) | watch |
| CVE-2026-146739 | NVD (Red Hat) | WebKitGTK | Unknown | drag-and-drop of javascript: URIs runs script in the target origin (bug 332955); fix not public. Drag and drop is built (ENABLE_DRAG_SUPPORT) | watch: high priority |
| CVE-2026-154236 | NVD (Red Hat) | WebKitGTK | Unknown | file:/blob: popups send SameSite/__Host- cookies cross-site (bug 323163); fix not public | watch |
| CVE-2026-64715 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 808c74036a12 | 0000 |
| CVE-2026-64784 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 1551df23181f | 0000 |
| CVE-2026-65331 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 2518b601960e,5a72712dbe0e | 0000 |
| CVE-2026-65332 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit ab5dbb2f7265 | 0000 |
| CVE-2026-65333 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit df44255ce578 | 0000 |
| CVE-2026-65334 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit aef56769428e | 0000 |
| CVE-2026-65335 | Safari 26.6.1 | WebKit | Fixed | webkitglib/2.52 branch commit 2091c251b2ea | 0000 |
| CVE-2026-65336 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 4185bc0d49f8 | 0000 |
| CVE-2026-65337 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit a9bfb79a0956,e66f7ba8818f | 0000 |
| CVE-2026-65338 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 5fea7e741ef8,610b4f250cc1 | 0000 |
| CVE-2026-65340 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 27bad3866d55 | 0000 |
| CVE-2026-65341 | WSA-2026-0006 | WebKit | Fixed | webkitglib/2.52 branch commit 1a02b444ed81,5d2821444c02,a8ae94eba311,c17624be2818 | 0000 |
| CVE-2026-78376 | NVD (Red Hat) | WebKitGTK | Fixed | jsObjectCall (PR 72142 = 9fa946d9a72f); in the webkitglib/2.52 branch as e471f9743fad | 0000 |
| CVE-2026-83596 | NVD (Red Hat) | WebKitGTK | Fixed | OpenType vertical data FeatureList (322969, f095a382daee); in the 2.52 branch as 9ee9108866ce | 0000 |
| CVE-2026-84635 | WSA-2026-0006 | WebKit | Fixed | ported from 9654ed7d9e3d | 0014 |
| CVE-2026-112615 | WSA-2026-0007 | WebKit | Fixed | ported from 2b614de1a947 | 0010 |
| CVE-2026-112637 | WSA-2026-0007 | WebKit Canvas | Fixed | ported from 3a00795fa43b | 0008 |
| CVE-2026-112639 | WSA-2026-0007 | WebKit Process Model | Fixed | ported from 576317120ce7 | 0007 |
| CVE-2026-112640 | WSA-2026-0007 | WebKit | Fixed | ported from b7b1b483d440 | 0009 |
| CVE-2026-112651 | WSA-2026-0007 | WebKit | Fixed | ported from 0312a0be776c | 0005 |
| CVE-2026-112654 | WSA-2026-0007 | WebKit | Fixed | ported from da99b928f55c | 0011 |
| CVE-2026-112655 | WSA-2026-0007 | WebKit | Fixed | ported from 0cc50d71c7fb | 0006 |
| CVE-2026-112686 | WSA-2026-0007 | WebKit | Fixed | ported from 2c215c8d26a2 | 0013 |
| CVE-2026-112695 | WSA-2026-0007 | WebKit | Fixed | ported from a48b6ee02fe4 | 0012 |
| CVE-2026-112697 | Safari 27.2 | WebKit | Fixed | ported from b90ce659d393 | 0015 |
| CVE-2026-112702 | Safari 27.2 | WebKit | Fixed | ReadableStream.tee()/TransformStream type confusion (5e69be765aed); code is in 2.52 | patch 0105 (hand-ported) |
| CVE-2026-113949 | Safari 27.2 | WebKit | Fixed | ported from 2000c8086dc7 | 0016 |
| CVE-2026-132509 | Safari 27.3 | WebKit | Fixed | SMIL retargeting heap over-read (b3896b9c11b7); code is in 2.52 | patch 0101 |
| CVE-2026-132520 | Safari 27.3 | WebKit Storage | Fixed | IndexedDB object store identifier reuse, use-after-free (3596e9af92ba); code is in 2.52 | patch 0106 (IPC part adapted) |
| CVE-2026-135055 | NVD (Red Hat) | WebKitGTK | Fixed | UI process trusted DMA-BUF plane vectors from the web process (7f5f4ad7fe55); same code in 2.52 | patch 0107 (hand-ported) |
| CVE-2026-145407 | Safari 27.3 | WebKit | Fixed | bytecode streams past 2^30 alias BytecodeIndex values (fa8479017254); the LLInt uses them too | patch 0100 |
| CVE-2026-145410 | Safari 27.3 | WebKit | Fixed | Web Animations commitStyles()/setKeyframes() use-after-free (9e56611abb96); code is in 2.52 | patch 0103 (hand-ported) |
| CVE-2026-145416 | Safari 27.3 | WebKit | Fixed | nested iframe could drop inherited sandbox flags (ee8cdc5207ca); code is in 2.52 | patch 0102 |
| CVE-2026-145424 | Safari 27.3 | WebKit | Fixed | dynamic import() sent credentials cross-origin (04164704850c); code is in 2.52 | patch 0104 |

### B. Fixed after 2.52.6 upstream, but not in this build

| CVE | Source | Component | Affected? | Why | Action |
|---|---|---|---|---|---|
| CVE-2026-43670 | WSA-2026-0006 | WebKit | No | already in 2.52: worklets inherit the document's CSP (933debd495d6's code is present) | none |
| CVE-2026-43792 | Safari 26.6 | Safari | No | Safari application (not WebKit) | none |
| CVE-2026-43794 | Safari 26.6.1 | WebKit | No | WebGPU-only (d4a150e51b11); WebGPU is not built | none |
| CVE-2026-43795 | Safari 26.6.1 | WebKit | No | WebAuthn CBOR parsing (79d7541f8363/7fdaeaab71b9); Web Authentication is not built for GTK | none |
| CVE-2026-43821 | Safari 26.6 | WebKit | No | iOS-only: network process temp-directory exemption (74d0c628ff2d) | none |
| CVE-2026-64718 | Safari 26.6 | WebKit Canvas | No | Cocoa-only: PathCG (95f9f59bb141); G4 Linux draws with Cairo | none |
| CVE-2026-64780 | WSA-2026-0006 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (OMG SIMD, 07b292e71f8a) | none |
| CVE-2026-65352 | iOS 26.6.1 | WebKit | No | Cocoa-only: iCloud Private Relay for WebTransport | none |
| CVE-2026-84518 | Safari 27 | Safari | No | Safari application (not WebKit) | none |
| CVE-2026-86872 | Safari 27 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (block types, 44781232833d) | none |
| CVE-2026-86898 | WSA-2026-0006 | WebKit | No | Cocoa-only: .webarchive quarantine (ecb5a7bf7500) | none |
| CVE-2026-86922 | WSA-2026-0007 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (OMG ref type checks, af957bf20474) | none |
| CVE-2026-86973 | WSA-2026-0007 | WebRTC | No | WebRTC-only: libwebrtc AV1 packetizer (dadbbab1ad34); WebRTC is not built | none |
| CVE-2026-86974 | WSA-2026-0007 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (JSToWasm IC, 4661a257a07b) | none |
| CVE-2026-86985 | WSA-2026-0007 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (IPInt br_table, cdd3e12f5d56) | none |
| CVE-2026-86986 | WSA-2026-0007 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (DFG/FTL direct tail call, fa413d32df0d) | none |
| CVE-2026-112623 | WSA-2026-0007 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (BBQ callee reuse in OSR) | none |
| CVE-2026-112653 | WSA-2026-0007 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT): DFG store-barrier elision around operationNewArrayBuffer (c622873bef10); the LLInt always runs its barriers | none |
| CVE-2026-112659 | Safari 27.2 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (DFG tuple slots, 0c8f568602e3) | none |
| CVE-2026-112666 | WSA-2026-0007 | WebKit | No | code absent: 2.52 has no ::checkmark for customizable <select> (fix e64a4f86c077) | none |
| CVE-2026-112669 | Safari 27.2 | WebKit | No | Cocoa-only: RemoteImageDecoderAVF (5ec5cc91d50a) | none |
| CVE-2026-112673 | WSA-2026-0007 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT): GetByStatus/PutByStatus folding is DFG-only in C_LOOP builds (16e8a3ccae08) | none |
| CVE-2026-112680 | Safari 27.2 | WebKit | No | WebGPU-only (cb21dfb8fe90); WebGPU is not built | none |
| CVE-2026-112699 | Safari 27.2 | WebKit | No | WebGPU-only (411a4c9160c6); WebGPU is not built | none |
| CVE-2026-113901 | WSA-2026-0007 | WebRTC | No | Cocoa-only: AudioSampleDataSource (cd2d1307681e); speech recognition is not built | none |
| CVE-2026-113903 | WSA-2026-0007 | WebKit | No | WebRTC/Wasm-only (1986e1c1eeb6 libwebrtc VP8, 91d585fe42bf Wasm tail calls); neither is built | none |
| CVE-2026-113952 | Safari 27.2 | WebKit | No | Cocoa-only: Lockdown Mode WebM player (62196da57183) | none |
| CVE-2026-113955 | iOS 26.7.2 | WebKit | No | Cocoa-only: MediaPlayerPrivateWebM CORS (81d69724b4b6); GTK plays WebM through GStreamer | none |
| CVE-2026-132361 | Safari 27.3 | WebKit | No | Pointer Authentication bypass: arm64e-only hardening | none |
| CVE-2026-132406 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (YarrJIT, 51431775f708) | none |
| CVE-2026-132411 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (DFG Array#sort pivot, 4e509132a854) | none |
| CVE-2026-132518 | Safari 27.3 | WebKit | No | WebAssembly-only: WebAssembly is off in this build (wasm stack-overflow checks, d58828788190) | none |
| CVE-2026-132519 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (FTL for-in, e018f67a7d8c) | none |
| CVE-2026-132522 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (YarrJIT, 4f4a90f87541) | none |
| CVE-2026-132525 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (DFG strength reduction, 555786fe4057) | none |
| CVE-2026-132528 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT): race between Structure::pin() and a concurrent compiler thread (8e8d0f676d94); C_LOOP has no compiler threads | none |
| CVE-2026-145404 | Safari 27.3 | WebKit | No | JIT-only: G4 Linux builds JavaScriptCore with C_LOOP (no JIT, DFG, FTL, B3, Yarr JIT) (DFG constant folding of Object.keys, 93753f6fd78a) | none |

### C. Fixed in the 2.52.6 release itself (WSA-2025-0001 to WSA-2026-0005)

| CVE | Source | Component | Affected? | Why | Action |
|---|---|---|---|---|---|
| CVE-2024-27856 | WSA-2025-0001 | WebKit | No | fixed in 2.46.0, so in the 2.52.6 release | none |
| CVE-2024-54543 | WSA-2025-0001 | WebKit | No | fixed in 2.46.5, so in the 2.52.6 release | none |
| CVE-2024-54658 | WSA-2025-0001 | WebKit | No | fixed in 2.44.0, so in the 2.52.6 release | none |
| CVE-2025-24143 | WSA-2025-0001 | WebKit | No | fixed in 2.46.6, so in the 2.52.6 release | none |
| CVE-2025-24150 | WSA-2025-0001 | WebKit | No | fixed in 2.46.6, so in the 2.52.6 release | none |
| CVE-2025-24158 | WSA-2025-0001 | WebKit | No | fixed in 2.46.6, so in the 2.52.6 release | none |
| CVE-2025-24162 | WSA-2025-0001 | WebKit | No | fixed in 2.46.6, so in the 2.52.6 release | none |
| CVE-2024-44192 | WSA-2025-0002 | WebKit | No | fixed in 2.48.0, so in the 2.52.6 release | none |
| CVE-2024-54467 | WSA-2025-0002 | WebKit | No | fixed in 2.48.0, so in the 2.52.6 release | none |
| CVE-2025-24201 | WSA-2025-0002 | WebKit | No | fixed in 2.48.0, so in the 2.52.6 release | none |
| CVE-2024-54551 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2025-24208 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2025-24209 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2025-24213 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2025-24216 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2025-24264 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2025-30427 | WSA-2025-0003 | WebKit | No | fixed in 2.48.1, so in the 2.52.6 release | none |
| CVE-2023-42875 | WSA-2025-0004 | WebKit | No | fixed in 2.42.0, so in the 2.52.6 release | none |
| CVE-2023-42970 | WSA-2025-0004 | WebKit | No | fixed in 2.42.0, so in the 2.52.6 release | none |
| CVE-2025-24223 | WSA-2025-0004 | WebKit | No | fixed in 2.48.2, so in the 2.52.6 release | none |
| CVE-2025-31204 | WSA-2025-0004 | WebKit | No | fixed in 2.48.2, so in the 2.52.6 release | none |
| CVE-2025-31205 | WSA-2025-0004 | WebKit | No | fixed in 2.48.2, so in the 2.52.6 release | none |
| CVE-2025-31206 | WSA-2025-0004 | WebKit | No | fixed in 2.48.2, so in the 2.52.6 release | none |
| CVE-2025-31215 | WSA-2025-0004 | WebKit | No | fixed in 2.48.2, so in the 2.52.6 release | none |
| CVE-2025-31257 | WSA-2025-0004 | WebKit | No | fixed in 2.48.2, so in the 2.52.6 release | none |
| CVE-2025-6558 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-24189 | WSA-2025-0005 | WebKit | No | fixed in 2.48.0, so in the 2.52.6 release | none |
| CVE-2025-31273 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-31278 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43211 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43212 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43216 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43227 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43228 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43240 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43265 | WSA-2025-0005 | WebKit | No | fixed in 2.48.5, so in the 2.52.6 release | none |
| CVE-2025-43272 | WSA-2025-0006 | WebKit | No | fixed in 2.48.7, so in the 2.52.6 release | none |
| CVE-2025-43342 | WSA-2025-0006 | WebKit | No | fixed in 2.48.7, so in the 2.52.6 release | none |
| CVE-2025-43356 | WSA-2025-0006 | WebKit | No | fixed in 2.48.7, so in the 2.52.6 release | none |
| CVE-2025-43368 | WSA-2025-0006 | WebKit | No | fixed in 2.48.7, so in the 2.52.6 release | none |
| CVE-2025-43343 | WSA-2025-0007 | WebKit | No | fixed in 2.50.1, so in the 2.52.6 release | none |
| CVE-2023-43000 | WSA-2025-0008 | WebKit | No | fixed in 2.42.0, so in the 2.52.6 release | none |
| CVE-2025-43392 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43419 | WSA-2025-0008 | WebKit | No | fixed in 2.50.0, so in the 2.52.6 release | none |
| CVE-2025-43425 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43427 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43429 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43430 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43431 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43432 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43434 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43440 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43443 | WSA-2025-0008 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43480 | WSA-2025-0008 | WebKit | No | fixed in 2.46.0, so in the 2.52.6 release | none |
| CVE-2025-13502 | WSA-2025-0009 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-13947 | WSA-2025-0009 | WebKit | No | fixed in 2.50.3, so in the 2.52.6 release | none |
| CVE-2025-43421 | WSA-2025-0009 | WebKit | No | fixed in 2.50.3, so in the 2.52.6 release | none |
| CVE-2025-43458 | WSA-2025-0009 | WebKit | No | fixed in 2.50.3, so in the 2.52.6 release | none |
| CVE-2025-66287 | WSA-2025-0009 | WebKit | No | fixed in 2.50.3, so in the 2.52.6 release | none |
| CVE-2025-14174 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2025-43501 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2025-43529 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2025-43531 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2025-43535 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2025-43536 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2025-43541 | WSA-2025-0010 | WebKit | No | fixed in 2.50.4, so in the 2.52.6 release | none |
| CVE-2023-43010 | WSA-2026-0001 | WebKit | No | fixed in 2.44.0, so in the 2.52.6 release | none |
| CVE-2025-31223 | WSA-2026-0001 | WebKit | No | fixed in 2.50.0, so in the 2.52.6 release | none |
| CVE-2025-31277 | WSA-2026-0001 | WebKit | No | fixed in 2.50.0, so in the 2.52.6 release | none |
| CVE-2025-43213 | WSA-2026-0001 | WebKit | No | fixed in 2.50.5, so in the 2.52.6 release | none |
| CVE-2025-43214 | WSA-2026-0001 | WebKit | No | fixed in 2.50.5, so in the 2.52.6 release | none |
| CVE-2025-43433 | WSA-2026-0001 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43438 | WSA-2026-0001 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43441 | WSA-2026-0001 | WebKit | No | fixed in 2.50.2, so in the 2.52.6 release | none |
| CVE-2025-43457 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2025-43511 | WSA-2026-0001 | WebKit | No | fixed in 2.50.5, so in the 2.52.6 release | none |
| CVE-2025-46299 | WSA-2026-0001 | WebKit | No | fixed in 2.52.0, so in the 2.52.6 release | none |
| CVE-2026-20608 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2026-20635 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2026-20636 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2026-20644 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2026-20652 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2026-20676 | WSA-2026-0001 | WebKit | No | fixed in 2.50.6, so in the 2.52.6 release | none |
| CVE-2026-20643 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-20664 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-20665 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-20691 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-28857 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-28859 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-28861 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-28871 | WSA-2026-0002 | WebKit | No | fixed in 2.52.1, so in the 2.52.6 release | none |
| CVE-2026-28847 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28883 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28901 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28902 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28903 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28904 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28905 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28907 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28942 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28946 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28947 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28953 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28955 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-28958 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-43658 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-43660 | WSA-2026-0003 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2024-4367 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-39872 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43663 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43676 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43699 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43701 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43705 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43707 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43712 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43713 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43715 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43716 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43720 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43721 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43725 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43726 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43727 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43731 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43732 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43734 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43740 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43742 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-43745 | WSA-2026-0004 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |
| CVE-2026-28984 | WSA-2026-0005 | WebKit | No | fixed in 2.52.4, so in the 2.52.6 release | none |
| CVE-2026-43804 | WSA-2026-0005 | WebKit | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64713 | WSA-2026-0005 | WebKit | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64719 | WSA-2026-0005 | WebRTC | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64728 | WSA-2026-0005 | WebKit | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64730 | WSA-2026-0005 | WebKit | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64757 | WSA-2026-0005 | WebKit | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64783 | WSA-2026-0005 | WebKit | No | fixed in 2.52.6, so in the 2.52.6 release | none |
| CVE-2026-64787 | WSA-2026-0005 | WebKit | No | fixed in 2.52.5, so in the 2.52.6 release | none |

### D. Bundled third-party code (Chromium CVEs listed in WSA-2026-0006)

| CVE | Source | Component | Affected? | Why | Action |
|---|---|---|---|---|---|
| CVE-2025-8901 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2025-9478 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2025-10502 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-0908 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-3536 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-4448 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-4464 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-5283 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-6296 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-7354 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-7359 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-7900 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-7942 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-7943 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9877 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9878 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9879 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9882 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9899 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9900 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9901 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9904 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9908 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9910 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9911 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9913 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9914 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9915 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9916 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9925 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9926 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9927 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9935 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9940 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9941 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9942 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9944 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9946 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9953 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9965 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9969 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9975 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-9982 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10018 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10019 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10881 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10883 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10889 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10907 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10919 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10974 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10979 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-10994 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11004 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11040 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11051 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11061 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11065 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11066 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11087 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11088 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11090 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11104 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11109 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11110 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11111 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11113 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11123 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11137 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11138 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-11191 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-13780 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-13834 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-13859 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-13877 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-13883 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14044 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14125 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14152 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14382 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14386 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14388 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14390 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14396 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14398 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14400 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14411 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14412 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14413 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14418 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-14425 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-15109 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-16413 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17655 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17667 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17668 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17671 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17675 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17678 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17682 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17683 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17687 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17689 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17697 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17704 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17714 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17717 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17718 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17721 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17740 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17750 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17785 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17801 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17832 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-17847 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-78904 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-78905 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-78906 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-78965 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79043 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79118 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79120 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79127 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79130 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79131 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79149 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79188 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79189 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79229 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79269 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79270 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2026-79275 | WSA-2026-0006 | ANGLE | No | ANGLE is compiled in for WebGL, but WebGL is off in every WebKit view on the disc (g4-browser, Mail); not reachable from pages | none; drop ANGLE with ENABLE_WEBGL=OFF (Open items) |
| CVE-2024-1283 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-7966 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-8193 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-8198 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-8636 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-9123 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-43091 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-43097 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-43767 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2024-43768 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2025-0436 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2025-0444 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2025-26416 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2025-32318 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2025-54627 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-3538 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-3909 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-3931 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-4460 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-5870 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-6298 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-6364 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-7353 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-7920 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-7923 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-7949 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-8579 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-9893 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-9909 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-9923 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-9981 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-9983 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-9998 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10009 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10011 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10012 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10941 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10977 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10985 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-10993 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11024 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11039 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11057 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11121 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11124 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11159 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11663 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-11675 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-13781 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-13841 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-13971 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14387 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14389 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14410 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14414 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14419 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14427 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-14429 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-15766 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-15774 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-16417 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-17653 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-17702 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-17745 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-17757 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-17771 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-17914 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-19160 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-19161 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-19173 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-19176 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-76041 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-78914 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-78958 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-79020 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-79112 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-79144 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2026-79147 | WSA-2026-0006 | Skia | No | Skia is not built: big-endian builds draw with Cairo | none |
| CVE-2025-48622 | WSA-2026-0006 | Skia (DNG SDK) | No | Skia is not built: big-endian builds draw with Cairo | none |
