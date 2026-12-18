#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Does GStreamer turn each kind of video into the right colour? An orange frame (C8 3C 14)
# in each format, converted in the preview: PowerPC code under emulation. Run in the VM.
cd "$(dirname "$0")/../.."
M=~/work/preview/root
sudo tee $M/tmp/gb.sh >/dev/null <<'IN'
near() { local a=$((16#$1)) b=$((16#$2)); [ $((a > b ? a - b : b - a)) -le 8 ]; }
for src in I420 YV12 NV12 Y42B Y444 YUY2 AYUV A420 RGBA BGRA xRGB; do
  line=""
  for to in xRGB BGRx RGBx RGB; do
    gst-launch-1.0 -q videotestsrc num-buffers=1 pattern=solid-color foreground-color=0xffc83c14 ! video/x-raw,format=$src,width=16,height=16,framerate=1/1 ! videoconvert ! video/x-raw,format=$to ! filesink location=/tmp/gb.raw 2>/dev/null
    set -- $(od -An -tx1 -N4 /tmp/gb.raw); rm -f /tmp/gb.raw
    case $to in xRGB) r=$2 g=$3 b=$4;; BGRx) r=$3 g=$2 b=$1;; *) r=$1 g=$2 b=$3;; esac
    near $r c8 && near $g 3c && near $b 14 && line="$line $to:ok" || line="$line $to:WRONG($*)"
  done
  echo "$src ->$line"
done
IN
scripts/preview.sh root "bash /tmp/gb.sh"; sudo rm -f $M/tmp/gb.sh
