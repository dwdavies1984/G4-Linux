#!/usr/bin/env python3
"""G4 Linux's introduction video: the narration (seg1..8.mp3) over the pictures,
each picture timed to its paragraph, slowly zooming, crossfading. Runs in the forge
VM (ffmpeg): python3 out/video/make.py -> out/video/g4linux-intro.mp4"""
import json, os, subprocess

V = os.path.dirname(os.path.abspath(__file__))
S = os.path.join(V, "..", "out", "screens")
W, H, FPS, FADE, GAP = 1280, 720, 30, 0.7, 0.5
BG = "0x111318"
FONT = next((f for f in ("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                         "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf") if os.path.exists(f)), None)

def dur(f):
    out = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "json", f],
                         capture_output=True, text=True).stdout
    return float(json.loads(out)["format"]["duration"])

# The pictures for each paragraph: (file, crop "w:h:x:y" or None).
logo = os.path.join(S, "splash-test.png")
scenes = [
    [(logo, "464:300:0:0"), (logo, "464:300:0:300"), (logo, "464:300:0:600")],
    [(os.path.join(S, "powerbook-maclook-icons.png"), None), (os.path.join(V, "ff.png"), None)],
    [(os.path.join(S, "menus/g4-menu.png"), None), (os.path.join(S, "menus/programs.png"), None)],
    [(os.path.join(S, "store/featured.png"), None)],
    [(os.path.join(S, "radio/near-you.png"), None), (os.path.join(S, "browser-start.png"), None)],
    [(os.path.join(S, "art/about.png"), None)],
    [(os.path.join(S, "help/live-2-running.png"), None), (os.path.join(S, "sizes/desktop-1680x1050.png"), None)],
    [(os.path.join(S, "menus/help-menu.png"), None), (logo, "464:300:0:600:end")],
]

clips, n = [], 0
for i, pics in enumerate(scenes, 1):
    total = dur(os.path.join(V, f"seg{i}.mp3")) + GAP
    each = total / len(pics)
    for f, crop in pics:
        n += 1
        d = each + FADE                       # each clip overlaps the next by FADE
        end = bool(crop and crop.endswith(":end"))
        vf = []
        if crop:
            vf.append("crop=" + ":".join(crop.split(":")[:4]))
        if end:      # the closing card: a smaller logo, with the address under it
            vf.append(f"scale=-2:430,pad={W}:{H}:(ow-iw)/2:70:color={BG}")
        else:
            vf.append(f"scale={W}:{H}:force_original_aspect_ratio=decrease,pad={W}:{H}:(ow-iw)/2:(oh-ih)/2:color={BG}")
        # A slow zoom (Ken Burns), on a larger canvas so it stays smooth.
        frames = int(d * FPS)
        vf.append(f"scale={W*2}:{H*2},zoompan=z='1+0.06*on/{frames}':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d={frames}:s={W}x{H}:fps={FPS}")
        if end and FONT:
            vf.append(f"drawtext=fontfile={FONT}:text='g4linux.com':fontcolor=white:fontsize=54:x=(w-tw)/2:y=h-150")
        out = os.path.join(V, f"clip{n:02d}.mp4")
        subprocess.run(["ffmpeg", "-y", "-v", "error", "-loop", "1", "-i", f, "-vf", ",".join(vf),
                        "-t", f"{d:.3f}", "-r", str(FPS), "-pix_fmt", "yuv420p", "-c:v", "libx264", "-preset", "medium",
                        "-crf", "18", out], check=True)
        clips.append((out, d))

# Crossfade the clips into one.
inputs, filt, last, offset = [], [], "0:v", 0.0
for k, (c, d) in enumerate(clips):
    inputs += ["-i", c]
for k in range(1, len(clips)):
    offset += clips[k - 1][1] - FADE
    label = f"v{k}"
    filt.append(f"[{last}][{k}:v]xfade=transition=fade:duration={FADE}:offset={offset:.3f}[{label}]")
    last = label
video = os.path.join(V, "video.mp4")
subprocess.run(["ffmpeg", "-y", "-v", "error", *inputs, "-filter_complex", ";".join(filt), "-map", f"[{last}]",
                "-c:v", "libx264", "-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p", video], check=True)

# The narration, each paragraph followed by a short pause, after a moment's silence for the logo.
lst = os.path.join(V, "audio.txt")
subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", f"anullsrc=r=44100:cl=mono", "-t", str(GAP),
                os.path.join(V, "gap.wav")], check=True)
with open(lst, "w") as f:
    for i in range(1, len(scenes) + 1):
        subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", os.path.join(V, f"seg{i}.mp3"), "-ar", "44100", "-ac", "1",
                        os.path.join(V, f"seg{i}.wav")], check=True)
        f.write(f"file 'seg{i}.wav'\nfile 'gap.wav'\n")
audio = os.path.join(V, "narration.wav")
subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "concat", "-safe", "0", "-i", lst, audio], check=True)

final = os.path.join(V, "g4linux-intro.mp4")
subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", video, "-i", audio, "-map", "0:v", "-map", "1:a",
                "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-af", "apad", "-shortest", "-movflags", "+faststart", final],
               check=True)
for c, _ in clips:
    os.remove(c)
print(final, f"{dur(final):.1f} s")
