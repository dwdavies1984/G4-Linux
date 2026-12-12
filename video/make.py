#!/usr/bin/env python3
"""G4 Linux's introduction video, in the manner of Apple's own from the G4's day:
bold words on white between scenes, screens floating in soft shadow on a light
background, slow eased push-ins, crossfades, the narration (seg1..8.mp3) over all.
Runs in the forge VM (ffmpeg, ImageMagick, the build root's Inter):
    python3 video/make.py  ->  video/g4linux-intro.mp4 (1920x1080)"""
import json, os, subprocess

V = os.path.dirname(os.path.abspath(__file__))
R = os.path.join(V, "..")
S = os.path.join(R, "out", "screens")
WORK = os.path.join(V, "build"); os.makedirs(WORK, exist_ok=True)
W, H, FPS, FADE, GAP, TITLE = 1920, 1080, 30, 0.6, 0.45, 1.6
BIG = 2                                    # pictures are made at 2x and eased down: smooth
FONTS = os.path.expanduser("~/work/buildroot-ppc/usr/share/fonts/inter")
BOLD, MED = os.path.join(FONTS, "Inter-SemiBold.ttf"), os.path.join(FONTS, "Inter-Regular.ttf")

def run(*a):
    subprocess.run(a, check=True)

def dur(f):
    out = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "json", f],
                         capture_output=True, text=True).stdout
    return float(json.loads(out)["format"]["duration"])

# ---- The pictures, as stills at 2x ----
bw, bh = W * BIG, H * BIG
bg = os.path.join(WORK, "bg.png")
run("convert", "-size", f"{bw}x{bh}", "radial-gradient:#ffffff-#e9ebef", bg)

def card(src, name, scale=0.78):
    """A screenshot as a window floating on the background: rounded, softly shadowed."""
    out = os.path.join(WORK, name + ".png")
    w = int(bw * scale)
    # (Shots from the emulator's screen sit in black: trimmed, the window floats on its own.)
    run("convert", src, "-bordercolor", "black", "-border", "1", "-fuzz", "3%", "-trim", "+repage",
        "-resize", f"{w}x{int(bh*0.82)}", "(", "+clone", "-alpha", "extract", "-draw",
        "fill black polygon 0,0 0,28 28,0 fill white circle 28,28 28,0", "(", "+clone", "-flip", ")", "-compose", "Multiply",
        "-composite", "(", "+clone", "-flop", ")", "-compose", "Multiply", "-composite", ")", "-alpha", "off",
        "-compose", "CopyOpacity", "-composite", os.path.join(WORK, "rounded.png"))
    run("convert", os.path.join(WORK, "rounded.png"), "(", "+clone", "-background", "black", "-shadow", "38x34+0+30", ")",
        "+swap", "-background", "none", "-layers", "merge", "+repage", os.path.join(WORK, "shadowed.png"))
    run("convert", bg, os.path.join(WORK, "shadowed.png"), "-gravity", "center", "-geometry", "+0+14", "-composite", out)
    return out

def title(text, name, sub=""):
    """Bold words on white, as Apple's films put them between scenes."""
    out = os.path.join(WORK, name + ".png")
    args = ["convert", "-size", f"{bw}x{bh}", "xc:white", "-gravity", "center", "-font", BOLD, "-fill", "#1d1d1f",
            "-pointsize", "190", "-annotate", "+0-40" if sub else "+0+0", text]
    if sub:
        args += ["-font", MED, "-fill", "#6e6e73", "-pointsize", "84", "-annotate", "+0+150", sub]
    run(*args, out)
    return out

def logo(name, sub=""):
    """The six-colour G4 on white."""
    out = os.path.join(WORK, name + ".png")
    art = os.path.join(R, "branding", "art", "welcome-g4.png")
    run("convert", "-size", f"{bw}x{bh}", "xc:white", "(", art, "-resize", "x760", ")", "-gravity", "center",
        "-geometry", "+0-90" if sub else "+0+0", "-composite", out)
    if sub:
        run("convert", out, "-gravity", "center", "-font", BOLD, "-fill", "#1d1d1f", "-pointsize", "120",
            "-annotate", "+0+430", sub, out)
    return out

shot = lambda f: os.path.join(S, f)
scenes = [   # per paragraph of the narration: its title, then its pictures
    [title("Remember this?", "t1"), logo("logo1")],
    [title("Meet G4 Linux.", "t2", "A modern OS for the PowerBook G4."), card(shot("powerbook-maclook-icons.png"), "c2a"),
     card(os.path.join(V, "ff.png"), "c2b")],
    [title("It feels like a Mac.", "t3"), card(shot("menus/g4-menu.png"), "c3a"), card(shot("menus/programs.png"), "c3b")],
    [title("One click.", "t4", "The Mac Look."), card(shot("store/featured.png"), "c4")],
    [title("It all just works.", "t5"), card(shot("radio/near-you.png"), "c5a"), card(shot("browser-start.png"), "c5b")],
    [title("Tuned on a real PowerBook.", "t6"), card(shot("art/about.png"), "c6")],
    [title("And it gets better.", "t7"), card(shot("help/live-2-running.png"), "c7a"),
     card(shot("sizes/desktop-1680x1050.png"), "c7b")],
    [title("Free.", "t8"), logo("logo8", "g4linux.com")],
]

# ---- Each still as a clip: an eased push-in, made smooth by working at 2x ----
clips, n = [], 0
for i, pics in enumerate(scenes, 1):
    total = dur(os.path.join(V, f"seg{i}.mp3")) + GAP
    rest = (total - TITLE) / (len(pics) - 1)
    for k, f in enumerate(pics):
        n += 1
        d = (TITLE if k == 0 else rest) + FADE
        frames = int(round(d * FPS))
        push = 0.018 if k == 0 else 0.045
        ease = f"(3*pow(on/{frames},2)-2*pow(on/{frames},3))"
        vf = (f"zoompan=z='1+{push}*{ease}':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d={frames}:s={W}x{H}:fps={FPS}")
        out = os.path.join(WORK, f"clip{n:02d}.mp4")
        run("ffmpeg", "-y", "-v", "error", "-i", f, "-vf", vf, "-frames:v", str(frames), "-pix_fmt", "yuv420p",
            "-c:v", "libx264", "-preset", "medium", "-crf", "16", out)
        clips.append((out, d))

# ---- Crossfaded into one ----
inputs, filt, last, offset = [], [], "0:v", 0.0
for c, _ in clips:
    inputs += ["-i", c]
for k in range(1, len(clips)):
    offset += clips[k - 1][1] - FADE
    filt.append(f"[{last}][{k}:v]xfade=transition=fade:duration={FADE}:offset={offset:.3f}[v{k}]")
    last = f"v{k}"
video = os.path.join(WORK, "video.mp4")
run("ffmpeg", "-y", "-v", "error", *inputs, "-filter_complex", ";".join(filt), "-map", f"[{last}]",
    "-c:v", "libx264", "-preset", "slow", "-crf", "18", "-pix_fmt", "yuv420p", video)

# ---- The narration, each paragraph with a breath after it ----
gap = os.path.join(WORK, "gap.wav")
run("ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", "anullsrc=r=44100:cl=mono", "-t", str(GAP), gap)
lst = os.path.join(WORK, "audio.txt")
with open(lst, "w") as f:
    for i in range(1, len(scenes) + 1):
        wav = os.path.join(WORK, f"seg{i}.wav")
        run("ffmpeg", "-y", "-v", "error", "-i", os.path.join(V, f"seg{i}.mp3"), "-ar", "44100", "-ac", "1", wav)
        f.write(f"file '{wav}'\nfile '{gap}'\n")
audio = os.path.join(WORK, "narration.wav")
run("ffmpeg", "-y", "-v", "error", "-f", "concat", "-safe", "0", "-i", lst, audio)
music = os.path.join(V, "music.mp3")
final = os.path.join(V, "g4linux-intro.mp4")
if os.path.exists(music):       # a bed under the voice, if there is one
    run("ffmpeg", "-y", "-v", "error", "-i", video, "-i", audio, "-i", music, "-filter_complex",
        f"[2:a]volume=0.17,afade=t=out:st={dur(video)-4:.1f}:d=4,apad[m];[1:a]apad[v];[v][m]amix=inputs=2:duration=longest:normalize=0[a]",
        "-map", "0:v", "-map", "[a]", "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-t", f"{dur(video):.3f}",
        "-movflags", "+faststart", final)
else:
    run("ffmpeg", "-y", "-v", "error", "-i", video, "-i", audio, "-map", "0:v", "-map", "1:a", "-c:v", "copy",
        "-c:a", "aac", "-b:a", "192k", "-af", "apad", "-shortest", "-movflags", "+faststart", final)
print(final, f"{dur(final):.1f} s")
