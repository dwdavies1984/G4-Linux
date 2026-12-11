#!/usr/bin/env python3
"""Check what G4 Linux's browser can do: opens scripts/tests/browser/checks.html in it, in the
preview (PowerPC code under emulation), and prints what the checks reported. One that crashes
the page is recorded, and the page reopened to carry on after it.
Run in the VM, from the source tree, with the preview mounted. Exit 0 when nothing is wrong."""
import base64, gzip, hashlib, json, pathlib, shutil, struct, subprocess, sys, tempfile, threading, time
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import quote

TREE = pathlib.Path(__file__).resolve().parents[2]
PORT = 8099
www = pathlib.Path(tempfile.mkdtemp())
reports = []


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


def samples():
    for page in (TREE / "scripts/tests/browser").iterdir():
        shutil.copy(page, www)
    for name, options in {"png": [], "jpg": ["-quality", "95"], "gif": [], "bmp": [], "ico": [], "webp": ["-quality", "95"],
                          "lossless.webp": ["-define", "webp:lossless=true"], "avif": ["-quality", "90"]}.items():
        subprocess.run(["convert", "-size", "40x40", "xc:rgb(200,60,20)", *options, str(www / f"solid.{name}")], stderr=subprocess.DEVNULL)
    (www / "solid.svg").write_text('<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="rgb(200,60,20)"/></svg>')
    shutil.copy(TREE / "branding/sounds/welcome.wav", www / "sample.wav")
    font = next((pathlib.Path.home() / "work/preview/root/usr/share/fonts/dejavu").glob("DejaVuSerif.ttf"), None)
    if font:
        shutil.copy(font, www / "font.ttf")


samples()
threading.Thread(target=ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever, daemon=True).start()
done, false_starts = {}, 0
try:
    while True:
        reports.clear()
        browser(f"start_browser 'http://127.0.0.1:{PORT}/checks.html?skip={quote('|'.join(done), safe='')}'")
        seen, changed, ending = 0, time.time(), ""
        while not ending:
            time.sleep(3)
            if len(reports) != seen:
                seen, changed = len(reports), time.time()
            if any(r["state"] == "finished" for r in reports):
                ending = "finished"
            elif int(browser("crashes") or 0):
                ending = "CRASHED"
            elif time.time() - changed > 180:
                ending = "STUCK"
        running = None
        for r in reports:
            if r["state"] == "start":
                running = r["name"]
            elif r["state"] != "finished":
                done[r["name"]], running = r, None
        if ending == "finished":
            break
        if running:
            done[running] = {"name": running, "state": ending, "detail": ""}
            print(f"{ending}: {running}", flush=True)
        else:
            false_starts += 1
            print(f"{ending} between checks", flush=True)
            if false_starts == 3:
                break
    browser("shot tests/browser-checks")
finally:
    browser("stop_browser")
    shutil.rmtree(www, ignore_errors=True)

states = [r["state"] for r in done.values()]
print("\n== result")
for r in done.values():
    if r["state"] != "right" or r.get("detail"):
        print(f'{r["state"]:8} {r["name"]}{": " + r["detail"] if r.get("detail") else ""}')
print(f'{len(done)} checks: {states.count("right")} right, {states.count("wrong")} wrong, {states.count("CRASHED")} crashed, {states.count("STUCK")} stuck, {states.count("skipped")} skipped')
sys.exit(any(s in ("wrong", "CRASHED", "STUCK") for s in states) or false_starts == 3)
