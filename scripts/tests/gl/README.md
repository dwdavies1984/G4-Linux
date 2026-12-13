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
- `fillbench`: what one full-screen pass costs, by source (plain fill, an uploaded
  texture, an FBO's texture, a window pixmap through texture-from-pixmap). On the
  12-inch at Apple's 100 MHz core: fill 4.1 ms, textured ~9 ms a 1024x768 pass.
- `uploadtest [ROWS]`: a texture uploaded in chunks from one reused buffer, as the
  compositor reads the wallpaper; any row that lands holding another's is reported.
  (This caught Mesa staging memory being reused before the GPU had copied it.)
- `evicttest [K]`: a texture pushed out of VRAM by K others and drawn again, row by row.
- `gpuclk.py` (root, read-only): the NV34's core and memory PLLs and the VRAM tile regions.
