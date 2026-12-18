# SPDX-License-Identifier: GPL-2.0-or-later
"""Shared by browser-checks.py and browser-drive.py: the web server their pages come from,
and G4 Linux's browser, started and watched through browser-lib.sh."""
import base64, gzip, hashlib, json, pathlib, shutil, struct, subprocess, tempfile, threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

TREE = pathlib.Path(__file__).resolve().parents[2]
PREVIEW = pathlib.Path.home() / "work/preview/root"
PORT = 8099
SITE = f"http://127.0.0.1:{PORT}/"
www = pathlib.Path(tempfile.mkdtemp())
reports = []            # what the pages have told the server, in order


class Handler(SimpleHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    extensions_map = {**SimpleHTTPRequestHandler.extensions_map, ".js": "text/javascript",
                      ".webp": "image/webp", ".avif": "image/avif", ".ttf": "font/ttf"}

    def __init__(self, *args):
        super().__init__(*args, directory=str(www))

    def log_message(self, *args):
        pass

    def answer(self, body, kind="text/plain; charset=utf-8", status=200, headers=()):
        body = body.encode() if isinstance(body, str) else body
        self.send_response(status)
        for name, value in [("Content-Type", kind), ("Content-Length", str(len(body))), *headers]:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/ws":
            return self.websocket()
        if path == "/redirect":
            return self.answer("", status=302, headers=[("Location", "/hello.txt")])
        if path == "/hello.txt":
            return self.answer("Kia ora")
        if path == "/gzip":
            return self.answer(gzip.compress(b"Kia ora, zipped"), headers=[("Content-Encoding", "gzip")])
        if path == "/cookie":
            return self.answer(self.headers.get("Cookie", ""), headers=[("Set-Cookie", "served=yes; Path=/")])
        if path == "/download.bin":
            return self.answer(bytes(16384), "application/octet-stream", headers=[("Content-Disposition", 'attachment; filename="g4-download-test.bin"')])
        if path == "/events":
            return self.answer("data: one\n\n", "text/event-stream")
        super().do_GET()

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if self.path == "/report":
            reports.append(json.loads(body))
            return self.answer("ok")
        self.answer(body, self.headers.get("Content-Type", "text/plain"))

    def websocket(self):
        """Echo short messages until the browser closes."""
        key = self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", base64.b64encode(hashlib.sha1(key.encode()).digest()).decode())
        self.end_headers()
        self.close_connection = True
        while len(head := self.rfile.read(2)) == 2:
            size = head[1] & 127
            if size == 126:
                size = struct.unpack(">H", self.rfile.read(2))[0]
            mask = self.rfile.read(4)
            data = bytes(c ^ mask[i % 4] for i, c in enumerate(self.rfile.read(size)))
            self.wfile.write(bytes([head[0], len(data)]) + data)
            if head[0] & 15 == 8:
                return


def browser(command):
    return subprocess.run(["bash", "-c", ". scripts/tests/browser-lib.sh; " + command], cwd=TREE,
                          capture_output=True, text=True).stdout.strip()


def serve():
    """Lay out the pages and their samples, and start answering."""
    for page in (TREE / "scripts/tests/browser").iterdir():
        shutil.copy(page, www)
    for name, options in {"png": [], "jpg": ["-quality", "95"], "gif": [], "bmp": [], "ico": [], "webp": ["-quality", "95"],
                          "lossless.webp": ["-define", "webp:lossless=true"], "avif": ["-quality", "90"]}.items():
        subprocess.run(["convert", "-size", "40x40", "xc:rgb(200,60,20)", *options, str(www / f"solid.{name}")], stderr=subprocess.DEVNULL)
    (www / "solid.svg").write_text('<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="rgb(200,60,20)"/></svg>')
    shutil.copy(TREE / "branding/sounds/welcome.wav", www / "sample.wav")
    font = next((PREVIEW / "usr/share/fonts/dejavu").glob("DejaVuSerif.ttf"), None)
    if font:
        shutil.copy(font, www / "font.ttf")
    kept = TREE / "out/test-samples"        # two seconds of orange, and a tone (made once)
    kept.mkdir(parents=True, exist_ok=True)
    for name, how in {"sample.mp4": "-c:v libx264 -pix_fmt yuv420p -c:a aac -movflags +faststart", "sample.webm": "-c:v libvpx-vp9 -c:a libopus",
                      "sample.mp3": "-vn", "sample.ogg": "-vn -c:a libvorbis"}.items():
        if not (kept / name).exists():
            subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "color=c=0xC83C14:s=160x90:r=10:d=2",
                            "-f", "lavfi", "-i", "sine=d=2", *how.split(), str(kept / name)])
        if (kept / name).exists():
            shutil.copy(kept / name, www)
    threading.Thread(target=ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever, daemon=True).start()


def tidy():
    browser("stop_browser")
    shutil.rmtree(www, ignore_errors=True)
