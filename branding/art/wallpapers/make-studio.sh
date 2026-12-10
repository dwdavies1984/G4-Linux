#!/usr/bin/env bash
# Render the PowerBook and processor wallpapers. Runs in the VM (needs g++,
# ImageMagick, Pillow, and the Inter fonts' zip in ~/work/distfiles).
#
#   bin/forge run branding/art/wallpapers/make-studio.sh SCREENSHOT.png [SAMPLES [WIDTH]]
#
# SCREENSHOT is what the PowerBook's screen shows: 1024x768.
set -euo pipefail
shot="$(readlink -f "${1:?a screenshot}")"; samples="${2:-256}"; W="${3:-1024}"; H=$((W * 3 / 4)); only="${4:-}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
work="$HOME/work/studio"; mkdir -p "$work/fonts"; cd "$work"
[ -f fonts/Inter-Regular.ttf ] || for n in Inter-Regular Inter-Medium InterDisplay-Light InterDisplay-Medium InterDisplay-Regular; do
  unzip -jo "$HOME/work/distfiles/Inter-4.1.zip" "extras/ttf/$n.ttf" -d fonts >/dev/null
done
g++ -O3 -march=native -ffast-math -fopenmp -Wall -o studio "$here/studio.cpp"
python3 "$here/studio-art.py" fonts .
convert "$shot" -resize 1024x768! -depth 8 screen.ppm
s() { echo "scale=2; $1 * $W / 1024" | bc; }
words() {  # IN OUT: "PowerBook G4, Powered by AltiVec" above the picture
  convert "$1" -gravity north \
    -font fonts/InterDisplay-Medium.ttf -pointsize "$(s 46)" -kerning "$(s -0.6)" -fill '#f4f5f8' -annotate "+0+$(printf %.0f "$(s 56)")" 'PowerBook G4' \
    -font fonts/InterDisplay-Regular.ttf -pointsize "$(s 21)" -kerning 0 -fill '#aab0bd' -annotate "+0+$(printf %.0f "$(s 116)")" 'Powered by AltiVec' "$2"
}
case "$only" in ''|powerbook)
  ./studio powerbook "$W" "$H" "$samples" screen.ppm keys.ppm label.ppm > powerbook.ppm
  words powerbook.ppm powerbook.png ;;
esac
case "$only" in ''|altivec)
  ./studio altivec "$W" "$H" "$samples" chip.ppm > altivec.ppm
  convert altivec.ppm altivec.png ;;
esac
