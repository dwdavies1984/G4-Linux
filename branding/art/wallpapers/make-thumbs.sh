#!/usr/bin/env bash
# The little pictures the wallpaper chooser shows, in DIR/thumbs. Runs in the VM.
#   bin/forge run branding/art/wallpapers/make-thumbs.sh [DIR]   (default: g4)
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
cd "${1:-g4}"
mkdir -p thumbs
for f in *.jpg; do
  [ -f "thumbs/$f" ] && [ "thumbs/$f" -nt "$f" ] && continue
  convert "$f" -filter Lanczos -resize 148x111! -unsharp 0x0.6+0.5 -quality 90 -strip "thumbs/$f"
done
echo "$(ls thumbs | wc -l) thumbnails in $(pwd)/thumbs"
