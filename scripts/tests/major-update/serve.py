#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The test mirror for scripts/tests/major-update-e2e.sh: a directory served on 127.0.0.1,
as GitHub's releases are (http.server, with byte ranges, as GitHub has them, so a download
cut short can be taken up), optionally slowly, so a test can cut the network part-way
through a download. Each request is logged (path, range start, bytes sent) to stdout.

  serve.py DIR PORT [BYTES_PER_SECOND]
"""
import functools
import http.server
import os
import re
import sys
import time

directory, port = sys.argv[1], int(sys.argv[2])
rate = int(sys.argv[3]) if len(sys.argv) > 3 else 0


class Handler(http.server.SimpleHTTPRequestHandler):
    def send_body(self, f, start):
        f.seek(start)
        sent = 0
        while True:
            chunk = f.read(16 * 1024)
            if not chunk:
                break
            self.wfile.write(chunk)
            sent += len(chunk)
            if rate:
                time.sleep(len(chunk) / rate)
        print(f"SENT {self.path} {sent} from {start}", flush=True)

    def do_GET(self):
        path = self.translate_path(self.path)
        m = re.match(r"bytes=(\d+)-$", self.headers.get("Range", ""))
        if not os.path.isfile(path):
            return super().do_GET()
        size = os.path.getsize(path)
        start = int(m.group(1)) if m else 0
        if start >= size and m:
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{size}")
            self.end_headers()
            return
        with open(path, "rb") as f:
            self.send_response(206 if m else 200)
            self.send_header("Content-Type", self.guess_type(path))
            self.send_header("Content-Length", str(size - start))
            self.send_header("Accept-Ranges", "bytes")
            if m:
                self.send_header("Content-Range", f"bytes {start}-{size - 1}/{size}")
            self.end_headers()
            try:
                self.send_body(f, start)
            except (BrokenPipeError, ConnectionResetError):
                print(f"CUT {self.path}", flush=True)

    def log_message(self, fmt, *args):
        print("REQ " + (fmt % args), flush=True)


http.server.ThreadingHTTPServer.allow_reuse_address = True
server = http.server.ThreadingHTTPServer(("127.0.0.1", port), functools.partial(Handler, directory=directory))
server.serve_forever()
