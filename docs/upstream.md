# Fixes to send upstream

G4 Linux carries these fixes as Portage patches. Each one is a bug in the upstream
project on any big-endian machine (32- or 64-bit PowerPC, s390x and others), and
each is small. They are written up here so they can be sent to the projects; they
have not been sent yet.

Gentoo masked WebKitGTK's dependants on big-endian on 2026-12-03
(`profiles/features/big-endian/package.use.mask`, "net-libs/webkit-gtk
casualties"), so these may help well beyond G4 Linux.

## WebKit (bugs.webkit.org, component WebCore or JavaScriptCore)

All four are in `forge/portage/patches/net-libs/webkit-gtk/`, against WebKitGTK 2.52.6.
`scripts/tests/browser/checks.js` and `scripts/tests/webkit-be.html` show each one, and
show it fixed, on PowerPC (run in the preview: PowerPC code under emulation).

1. **CompactVariant puts its alternatives in the bytes that hold its tag.**
   `0002-compactvariant-big-endian.patch`, `Source/WTF/wtf/CompactVariantOperations.h`.
   `encodedPayload()` builds an alternative of up to four bytes with placement new at
   the start of a `uint64_t`, and keeps the index in bits 48 to 55 and asserts the top
   byte is clear. On a big-endian machine the start of the word is its top bytes, so
   any non-zero value fails the `RELEASE_ASSERT`, and a release build aborts without a
   word (`CRASH()` is `std::abort()`). Every `Style::LengthPercentage`, which means any
   rounded corner or positioned gradient stop, crashes the web process: Google, and
   most of the web. The fix builds and reads the alternative in the word's low-order
   bytes on big-endian machines. A test program built with WebKit's own flags aborts
   on "14px" before the fix and passes after it.

2. **The SIMD scanners read 16-bit characters' bytes the wrong way round.**
   `0001-simd-big-endian.patch`. `SIMD::findInterleaved` (SIMDHelpers.h) and
   `Uint8Array.fromHex`'s 16-bit path load characters with `vld2q_u8` and treat
   `val[0]` as the low bytes, which is true only on little-endian machines. The HTML
   fragment parser's fast path then never finds a `<` in a string holding any
   character beyond Latin-1: `innerHTML` with a curly apostrophe, an emoji or Cyrillic
   shows its tags as text. Also in that patch: `fromHex`'s 8-bit decoder and `toHex`
   read 16-bit lanes as byte pairs, so "41" decoded as 0x14 and each byte's digits
   came out swapped. Fixed with a swap of `val[0]` and `val[1]`, and `vrev16q_u8`, on
   big-endian machines only.

3. **Canvas pixels and software filters use the wrong byte order with Cairo.**
   `0003-cairo-pixels-big-endian.patch`, `Source/WebCore/platform/graphics/PixelBufferConversion.cpp`.
   The Cairo backend calls its surfaces `PixelFormat::BGRA8`, but they are
   native-endian ARGB words: on big-endian machines their bytes are A, R, G, B.
   `getImageData` returned orange (200, 60, 20) as (253, 246, 179, 20), and CSS
   filters drawn in software were wrong too. The fix reverses each pixel's bytes in
   the unaccelerated conversion when a side is Cairo's.

4. **The AVIF decoder writes BGRA into ARGB words.**
   `0004-avif-big-endian.patch`, `Source/WebCore/platform/image-decoders/avif/AVIFImageReader.cpp`.
   Same cause as 3: on big-endian machines it asks libavif for `AVIF_RGB_FORMAT_ARGB`.

## GStreamer (gitlab.freedesktop.org/gstreamer/gstreamer, gst-plugins-base)

`forge/portage/patches/media-libs/gst-plugins-base/0001-no-orc-pixel-order-big-endian.patch`,
`gst-libs/gst/video/video-converter.c`, against 1.26.11.

On big-endian machines the converter swaps its I420 and A420 to ARGB and BGRA functions
(`#if G_BYTE_ORDER == G_LITTLE_ENDIAN`, five places), for the byte order ORC's generated
code writes. Built without ORC (`-Dorc=disabled`, or where ORC has no code generator),
the functions are the C versions in `video-orc-dist.c`, which write the same byte order
on every machine, so the swap reverses every pixel: I420 to xRGB gives `15 39 c6 ff` for
orange instead of `ff c6 39 15`. Every H.264 or VP9 video in WebKitGTK was invisible.
The fix makes the swap only when ORC is in use (`|| defined (DISABLE_ORC)`).
`scripts/tests/gst-colours.sh` converts an orange frame from each format and checks it.
