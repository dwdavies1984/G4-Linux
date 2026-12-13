# Graphics tests for the G4's GPUs

Run on the Mac itself (they need X and the GPU). Build in the forge's build root:
`gcc -O2 -o g4gltest g4gltest.c -lGL -lX11 -lm` (and likewise for the others).

- `g4gltest DIR`: fixed scenes (lit display-list gears, VBOs, interleaved and indexed
  draws, byte colours, blended textures) written as PPMs. Record a reference with one
  Mesa, run another, then `ppmdiff.py REF DIR`: per-scene share of differing pixels.
- `g4bench`: triangles (immediate, arrays, VBO), fill and texture upload, with CPU use.
- `fbotest`: framebuffer objects keep their contents, and drawing into them works.
- `tfpwin`: texture-from-pixmap of a window X drew on the GPU, read back.
- `dri3test`: does X export pixmaps over DRI3.
