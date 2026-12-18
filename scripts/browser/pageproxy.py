#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""pageproxy: record a web page as the browser loads it, then serve it again offline.

For repeatable browser measurements (scripts/browser/pageload.c): every request the
page makes (scripts, images, fonts, ad and tracker calls, XHR) is saved once, with its
headers, and served from the archive afterwards, so runs compare like with like and
nothing goes to the real sites again.

  pageproxy.py record ARCHIVE [--port N]     forward to the web and save
  pageproxy.py replay ARCHIVE [--port N] [--log FILE]
  pageproxy.py freeze ARCHIVE URL OUTDIR     a flat folder with local paths (file://)

The browser uses it as its HTTP and HTTPS proxy. HTTPS goes through it too: it answers
CONNECT with its own self-signed certificate (made once, next to the archive), so the
browser must ignore certificate errors while it's in use: test profiles only.

Never record CAPTCHA, bot-check or challenge pages: a response that looks like one
stops the recording, the archive is deleted, and the page is left alone.
"""
import hashlib, http.client, http.server, json, os, re, shutil, signal, socket, ssl
import subprocess, sys, threading, time, urllib.parse
from email.utils import formatdate, parsedate_to_datetime

HOP = {"connection", "keep-alive", "proxy-connection", "proxy-authenticate", "proxy-authorization",
       "te", "trailer", "transfer-encoding", "upgrade", "content-length", "alt-svc", "nel",
       "report-to", "strict-transport-security", "expect-ct"}
CHALLENGE = re.compile(rb"challenge-platform|cf[-_]chl|<title>Just a moment|captcha-delivery|"
                       rb"px-captcha|_Incapsula_Resource|cf-browser-verification|ddos-guard|"
                       rb"g-recaptcha\"|hcaptcha\.com/1/api|turnstile/v0|Pardon Our Interruption|"
                       rb"Access Denied</title>|are you a robot|verify you are human", re.I)


def certificate(dirpath):
    crt, key = os.path.join(dirpath, "proxy.crt"), os.path.join(dirpath, "proxy.key")
    if not os.path.exists(crt):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3650",
                        "-subj", "/CN=pageproxy", "-keyout", key, "-out", crt],
                       check=True, capture_output=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(crt, key)
    ctx.set_alpn_protocols(["http/1.1"])
    return ctx


class Archive:
    def __init__(self, path, mode):
        self.path, self.mode = path, mode
        self.lock = threading.Lock()
        os.makedirs(os.path.join(path, "bodies"), exist_ok=True)
        self.index_path = os.path.join(path, "index.json")
        self.entries = json.load(open(self.index_path)) if os.path.exists(self.index_path) else {}
        self.challenge = False

    def save(self, key, status, headers, body):
        digest = hashlib.sha1(body).hexdigest()
        p = os.path.join(self.path, "bodies", digest)
        if not os.path.exists(p):
            with open(p, "wb") as f:
                f.write(body)
        with self.lock:
            self.entries[key] = {"status": status, "headers": headers, "body": digest,
                                 "date": time.time()}

    def flush(self):
        with self.lock:
            tmp = self.index_path + ".part"
            with open(tmp, "w") as f:
                json.dump(self.entries, f, indent=0)
            os.replace(tmp, self.index_path)

    def find(self, method, url):
        e = self.entries.get(method + " " + url)
        if e or method != "GET":
            return e
        # Cache-busters and timestamps change from run to run: the same address without
        # its query, then the same address with the most similar query.
        base = url.split("?")[0]
        best, best_score = None, -1
        for k, v in self.entries.items():
            if k.startswith("GET " + base) and (k == "GET " + base or k[4 + len(base):].startswith("?")):
                score = len(os.path.commonprefix([k[4:], url]))
                if score > best_score:
                    best, best_score = v, score
        return best

    def body(self, e):
        with open(os.path.join(self.path, "bodies", e["body"]), "rb") as f:
            return f.read()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    archive = None
    tls = None
    logf = None
    tunnel = None

    def log_message(self, *a):
        pass

    def do_CONNECT(self):
        host, _, port = self.path.partition(":")
        self.send_response(200, "Connection established")
        self.end_headers()
        self.wfile.flush()
        try:
            conn = self.tls.wrap_socket(self.connection, server_side=True)
        except (ssl.SSLError, OSError):
            self.close_connection = True
            return
        self.connection = conn
        self.rfile = conn.makefile("rb", self.rbufsize)
        self.wfile = conn.makefile("wb", 0)
        self.tunnel = (host, int(port or 443))
        self.close_connection = False

    def url(self):
        if self.tunnel:
            host, port = self.tunnel
            return "https://" + host + ("" if port == 443 else f":{port}") + self.path
        return self.path

    def handle_any(self):
        method, url = self.command, self.url()
        n = int(self.headers.get("Content-Length") or 0)
        data = self.rfile.read(n) if n else None
        if self.headers.get("Upgrade", "").lower() == "websocket":
            return self.reply(404, [], b"", url, "websocket")
        if self.archive.mode == "record":
            return self.record(method, url, data)
        e = self.archive.find(method, url)
        if not e:
            if method == "POST":
                return self.reply(204, [], b"", url, "miss")
            return self.reply(404, [["Content-Type", "text/plain"]], b"not recorded", url, "miss")
        headers = [list(h) for h in e["headers"]]
        # Dates moved to now, so freshness is as it was when recorded.
        shift = time.time() - e.get("date", time.time())
        out = []
        for k, v in headers:
            lk = k.lower()
            if lk == "date":
                v = formatdate(usegmt=True)
            elif lk in ("expires", "last-modified"):
                try:
                    v = formatdate(parsedate_to_datetime(v).timestamp() + shift, usegmt=True)
                except (TypeError, ValueError, OverflowError):
                    pass
            out.append([k, v])
        etag = next((v for k, v in out if k.lower() == "etag"), None)
        if etag and etag in (self.headers.get("If-None-Match") or ""):
            return self.reply(304, [h for h in out if h[0].lower() in ("etag", "cache-control", "expires", "date")],
                              b"", url, "304")
        if self.headers.get("If-Modified-Since") and any(k.lower() == "last-modified" for k, _ in out):
            return self.reply(304, [h for h in out if h[0].lower() in ("cache-control", "expires", "date", "last-modified")],
                              b"", url, "304")
        self.reply(e["status"], out, self.archive.body(e), url, "hit")

    def record(self, method, url, data):
        if self.archive.challenge:
            return self.reply(403, [], b"", url, "stopped")
        u = urllib.parse.urlsplit(url)
        path = (u.path or "/") + ("?" + u.query if u.query else "")
        headers = {k: v for k, v in self.headers.items() if k.lower() not in HOP}
        # gzip, not Brotli: Python can read gzip, to look for challenge pages.
        for k in list(headers):
            if k.lower() == "accept-encoding":
                headers[k] = "gzip, deflate"
        try:
            if u.scheme == "https":
                c = http.client.HTTPSConnection(u.hostname, u.port or 443, timeout=30,
                                                context=ssl.create_default_context())
            else:
                c = http.client.HTTPConnection(u.hostname, u.port or 80, timeout=30)
            c.request(method, path, body=data, headers=headers)
            r = c.getresponse()
            body = r.read()
            status, rh = r.status, [[k, v] for k, v in r.getheaders() if k.lower() not in HOP]
            c.close()
        except Exception as ex:
            return self.reply(502, [], str(ex).encode(), url, "error")
        ctype = next((v for k, v in rh if k.lower() == "content-type"), "")
        if ("html" in ctype or status in (403, 429, 503)) and self.looks_like_challenge(status, body, rh):
            self.archive.challenge = True
            sys.stderr.write(f"pageproxy: {url} looks like a bot check or challenge: stopping\n")
            return self.reply(403, [], b"", url, "challenge")
        self.archive.save(method + " " + url, status, rh, body)
        self.reply(status, rh, body, url, "recorded")

    @staticmethod
    def looks_like_challenge(status, body, headers):
        sample = body[:200000]
        enc = next((v for k, v in headers if k.lower() == "content-encoding"), "")
        if enc:
            import gzip, zlib
            try:
                sample = gzip.decompress(body)[:200000] if "gzip" in enc else zlib.decompress(body)[:200000]
            except Exception:
                try:
                    import brotli  # not always there: then the status alone decides
                    sample = brotli.decompress(body)[:200000]
                except Exception:
                    return status in (403, 429, 503)
        return bool(CHALLENGE.search(sample)) or status == 429

    def reply(self, status, headers, body, url, what):
        try:
            self.send_response(status)
            for k, v in headers:
                self.send_header(k, v)
            if status not in (204, 304):
                self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if status not in (204, 304) and self.command != "HEAD":
                self.wfile.write(body)
            self.wfile.flush()
        except OSError:
            self.close_connection = True
        if self.logf:
            ctype = next((v for k, v in headers if k.lower() == "content-type"), "")
            line = json.dumps({"t": round(time.time(), 3), "m": self.command, "url": url, "status": status,
                               "bytes": len(body), "type": ctype.split(";")[0], "what": what})
            with self.archive.lock:
                self.logf.write(line + "\n")
                self.logf.flush()

    do_GET = do_POST = do_HEAD = do_PUT = do_OPTIONS = do_DELETE = do_PATCH = handle_any


def freeze(archive, url, outdir):
    """One page as a folder: every recorded response under a path named for its address,
    and the page's HTML (and CSS) rewritten to point there. Scripts that build addresses
    at run time still go to the network (or nowhere): good enough for rendering tests."""
    a = Archive(archive, "replay")
    os.makedirs(outdir, exist_ok=True)
    names = {}
    for key, e in a.entries.items():
        method, _, u = key.partition(" ")
        if method != "GET" or e["status"] != 200:
            continue
        p = urllib.parse.urlsplit(u)
        name = hashlib.sha1(u.encode()).hexdigest()[:16]
        ext = os.path.splitext(p.path)[1][:6] or ""
        names[u] = f"r/{p.hostname}/{name}{ext}"
    import gzip, zlib
    for u, rel in names.items():
        e = a.find("GET", u)
        body = a.body(e)
        enc = next((v for k, v in e["headers"] if k.lower() == "content-encoding"), "")
        try:
            if "gzip" in enc:
                body = gzip.decompress(body)
            elif "deflate" in enc:
                body = zlib.decompress(body)
            elif "br" in enc:
                import brotli
                body = brotli.decompress(body)
        except Exception:
            pass
        ctype = next((v for k, v in e["headers"] if k.lower() == "content-type"), "")
        if any(t in ctype for t in ("html", "css", "javascript")):
            text = body.decode("utf-8", "replace")
            up = "" if u == url else "../../"
            here = urllib.parse.urlsplit(u)
            # Longest first, so one address that begins another isn't cut short.
            for other in sorted(names, key=len, reverse=True):
                o = urllib.parse.urlsplit(other)
                local = up + names[other]
                forms = [other, other.replace("&", "&amp;"), "//" + o.netloc + other[len(o.scheme) + 3 + len(o.netloc):]]
                for form in forms:
                    if form in text:
                        text = text.replace(form, local)
                if o.netloc == here.netloc:
                    path = other[len(o.scheme) + 3 + len(o.netloc):]
                    if len(path) > 1:
                        text = re.sub(r"(?<=[\"'(=])" + re.escape(path) + r"(?=[\"')\s>])", local, text)
            body = text.encode()
        path = os.path.join(outdir, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(body)
    if url in names:
        shutil.copy(os.path.join(outdir, names[url]), os.path.join(outdir, "index.html"))
    print(f"froze {len(names)} responses into {outdir}")


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    mode, archive = sys.argv[1], sys.argv[2]
    if mode == "freeze":
        return freeze(archive, sys.argv[3], sys.argv[4])
    port = int(sys.argv[sys.argv.index("--port") + 1]) if "--port" in sys.argv else 8899
    Handler.archive = Archive(archive, mode)
    Handler.tls = certificate(os.path.dirname(os.path.abspath(archive)) or ".")
    if "--log" in sys.argv:
        Handler.logf = open(sys.argv[sys.argv.index("--log") + 1], "a")
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
    srv.daemon_threads = True

    def stop(*_):
        threading.Thread(target=srv.shutdown).start()
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    print(f"pageproxy: {mode} {archive} on 127.0.0.1:{port}", flush=True)
    srv.serve_forever()
    if mode == "record":
        Handler.archive.flush()
        if Handler.archive.challenge:
            shutil.rmtree(archive, ignore_errors=True)
            print("pageproxy: archive deleted (bot check or challenge)", flush=True)
        else:
            print(f"pageproxy: saved {len(Handler.archive.entries)} responses", flush=True)


if __name__ == "__main__":
    main()
