# Security

G4 Linux keeps 2003–2005 Macs safe on today's internet: current OpenSSL with
TLS 1.3 and post-quantum key exchange, a firewall from the first boot, and
Software Update, which installs only packages signed with G4 Linux's release
key:

    791F FE9B CB8C 8890 542A A352 8A4F BFA9 62F6 DEBC

The key is in `branding/system/g4linux-release.asc`. Each release's
`SHA256SUMS` is signed with it.

## Reporting a vulnerability

Please report security problems privately, through GitHub's **Report a
vulnerability** button on this repository's Security tab, rather than in a
public issue. Problems in an upstream program (the kernel, OpenSSL, WebKit
and so on) are best reported upstream too; G4 Linux picks up their fixes in
its next release.
