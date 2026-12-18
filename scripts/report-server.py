#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Receive G4 Linux reports from Macs on this network (g4-report --send).

    python3 scripts/report-server.py [PORT]      (default 8099)

GET  /g4-report          the collector script, to run on the G4:
                         curl -s http://THIS-IMAC:8099/g4-report | sudo bash -s -- --send http://THIS-IMAC:8099
PUT  /upload/NAME        a report, saved in out/reports/

Only machines on a private network (192.168.x.x, 10.x.x.x, 172.16-31.x.x) are answered.
"""
import http.server, ipaddress, os, pathlib, re, sys, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
REPORTS = ROOT / "out" / "reports"
SCRIPT = ROOT / "installer" / "g4-report"
LIMIT = 50 * 1024 * 1024
# Testing on a real G4 from this iMac: the key Claude logs in with, and the script
# that lets it in (run on the G4 with sudo; for testing only, on a disk to be wiped).
KEY = pathlib.Path.home() / ".ssh" / "g4_powerbook.pub"
ACCESS = r"""#!/bin/bash
# Let Claude, on the iMac at @IMAC@, log in to this Mac over SSH to test G4 Linux:
# its key, admin commands without a password, and SSH open to that iMac only.
# For testing. To undo: sudo rm /etc/sudoers.d/90-claude-testing, and remove the
# "claude@imac-for-g4-testing" line from ~/.ssh/authorized_keys.
set -eu
IMAC=@IMAC@
u="${SUDO_USER:-}"
[ -n "$u" ] && [ "$u" != root ] || { echo "Run it with sudo, from your own account." >&2; exit 1; }
g=$(id -gn "$u"); h=$(getent passwd "$u" | cut -d: -f6)
install -d -m 700 -o "$u" -g "$g" "$h/.ssh"
key=$(curl -fsS "http://$IMAC:8099/claude-key.pub")
touch "$h/.ssh/authorized_keys"
grep -qxF "$key" "$h/.ssh/authorized_keys" || echo "$key" >> "$h/.ssh/authorized_keys"
chown "$u:$g" "$h/.ssh/authorized_keys"; chmod 600 "$h/.ssh/authorized_keys"
printf '%s ALL=(ALL:ALL) NOPASSWD: ALL\n' "$u" > /etc/sudoers.d/90-claude-testing
chmod 440 /etc/sudoers.d/90-claude-testing
nft add rule inet filter input ip saddr "$IMAC" tcp dport 22 accept 2>/dev/null || true
# ...and at every start after (the rules the firewall loads; Software Update's settings
# put them back as G4 Linux has them).
f=/var/lib/nftables/rules-save
[ -f "$f" ] && ! grep -q "tcp dport 22" "$f" && sed -i "/iif \"lo\" accept/a\\		ip saddr $IMAC tcp dport 22 accept" "$f"
[ -e /etc/ssh/ssh_host_ed25519_key ] || ssh-keygen -A
rc-update add sshd default >/dev/null 2>&1 || true
rc-service sshd restart >/dev/null 2>&1 || rc-service sshd start
echo "Done: Claude can log in from the iMac as $u ($(hostname -I 2>/dev/null || ip -4 -br addr | awk '{print $3}'))."
"""


class Handler(http.server.BaseHTTPRequestHandler):
    def private(self):
        try:
            return ipaddress.ip_address(self.client_address[0]).is_private
        except ValueError:
            return False

    def do_GET(self):
        if not self.private():
            return self.send_error(404)
        if self.path == "/g4-report":
            body = SCRIPT.read_bytes()
        elif self.path == "/claude-key.pub" and KEY.exists():
            body = KEY.read_bytes()
        elif self.path == "/g4-here":
            # The test Mac checking in at boot: its address is what's logged.
            body = b"ok\n"
        elif self.path == "/g4-access" and KEY.exists():
            here = (self.headers.get("Host") or "").split(":")[0]
            body = ACCESS.replace("@IMAC@", here).encode()
        else:
            return self.send_error(404)
        print(f"{time.strftime('%H:%M:%S')} {self.path} fetched by {self.client_address[0]}", flush=True)
        self.send_response(200)
        self.send_header("Content-Type", "text/x-shellscript")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_PUT(self):
        m = re.fullmatch(r"/upload/([A-Za-z0-9._-]{1,80})", self.path)
        if not self.private() or not m:
            return self.send_error(404)
        size = int(self.headers.get("Content-Length") or 0)
        if size <= 0 or size > LIMIT:
            return self.send_error(413)
        REPORTS.mkdir(parents=True, exist_ok=True)
        dest = REPORTS / f"{time.strftime('%Y%m%d-%H%M%S')}-{m.group(1)}"
        remaining, chunks = size, []
        while remaining:
            chunk = self.rfile.read(min(remaining, 1 << 16))
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        dest.write_bytes(b"".join(chunks))
        os.chmod(dest, 0o644)
        self.send_response(201)
        self.end_headers()
        self.wfile.write(f"saved as {dest.name}\n".encode())
        print(f"{time.strftime('%H:%M:%S')} report from {self.client_address[0]}: {dest.name} ({size} bytes)", flush=True)

    do_POST = do_PUT

    def log_message(self, fmt, *args):
        pass


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8099
    print(f"Receiving G4 Linux reports on port {port}, into {REPORTS}", flush=True)
    http.server.ThreadingHTTPServer(("0.0.0.0", port), Handler).serve_forever()
