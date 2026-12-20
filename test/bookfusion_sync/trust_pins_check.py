#!/usr/bin/env python3
"""Guard: the certificate authorities pinned for www.bookfusion.com are the reviewed ones.

Reads the PEM blocks out of lib/BookFusionSync/BookFusionTrust.cpp and checks, with the openssl
command line tool, that they are exactly the roots listed below (by SHA-256 fingerprint), that each is
a self-signed CA certificate, and that none expires within a year. No network.

To change the pins (BookFusion moved to another authority): look at the chain the server sends
(`openssl s_client -connect www.bookfusion.com:443 -showcerts`, no credentials), take the root (and
the root that cross-signs it, when the authority documents one) from a trusted store, replace the PEM
blocks in BookFusionTrust.cpp, and update EXPECTED here and the comment in BookFusionTrust.h.

Usage: trust_pins_check.py <repo root>
"""
import datetime
import os
import re
import subprocess
import sys
import tempfile

EXPECTED = {
    "7B:B6:47:A6:2A:EE:AC:88:BF:25:7A:A5:22:D0:1F:FE:A3:95:E0:AB:45:C7:3F:93:F6:56:54:EC:38:F2:5A:06":
        "Sectigo Public Server Authentication Root R46",
    "E7:93:C9:B0:2F:D8:AA:13:E2:1C:31:22:8A:CC:B0:81:19:64:3B:74:9C:89:89:64:B1:74:6D:46:C3:D4:CB:D2":
        "USERTrust RSA Certification Authority",
}
MIN_DAYS_LEFT = 365


def openssl(args, pem):
    with tempfile.NamedTemporaryFile("w", suffix=".pem") as f:
        f.write(pem)
        f.flush()
        return subprocess.run(["openssl"] + [a.replace("{}", f.name) for a in args], capture_output=True, text=True)


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    source = open(os.path.join(root, "lib", "BookFusionSync", "BookFusionTrust.cpp"), encoding="utf-8").read()
    # The PEM text is a run of C string literals, one line each: "....\n"
    lines = re.findall(r'^\s*"([^"]*)\\n";?$', source, flags=re.MULTILINE)
    pem_text = "\n".join(lines) + "\n"
    blocks = re.findall(r"-----BEGIN CERTIFICATE-----\n.*?-----END CERTIFICATE-----\n", pem_text, flags=re.S)
    problems = []
    if len(blocks) != len(EXPECTED):
        problems.append("%d PEM blocks, expected %d" % (len(blocks), len(EXPECTED)))
    seen = set()
    for block in blocks:
        out = openssl(["x509", "-in", "{}", "-noout", "-fingerprint", "-sha256", "-subject", "-issuer", "-enddate",
                       "-ext", "basicConstraints"], block)
        if out.returncode != 0:
            problems.append("a pinned block is not a certificate: " + out.stderr.strip()[:200])
            continue
        info = out.stdout
        fingerprint = re.search(r"Fingerprint=([0-9A-F:]+)", info).group(1)
        name = EXPECTED.get(fingerprint)
        if name is None:
            problems.append("unexpected pinned certificate %s" % fingerprint)
            continue
        seen.add(fingerprint)
        subject = re.search(r"^subject=(.*)$", info, flags=re.M).group(1).strip()
        issuer = re.search(r"^issuer=(.*)$", info, flags=re.M).group(1).strip()
        if name not in subject:
            problems.append("%s: subject is %r" % (name, subject))
        if subject != issuer:
            problems.append("%s: not self-signed (a root is pinned, not an intermediate)" % name)
        if "CA:TRUE" not in info:
            problems.append("%s: not a CA certificate" % name)
        if openssl(["verify", "-no-CApath", "-CAfile", "{}", "{}"], block).returncode != 0:
            problems.append("%s: its own signature does not verify" % name)
        end = re.search(r"notAfter=(.*)$", info, flags=re.M).group(1).strip()
        expires = datetime.datetime.strptime(end, "%b %d %H:%M:%S %Y %Z").replace(tzinfo=datetime.timezone.utc)
        left = (expires - datetime.datetime.now(datetime.timezone.utc)).days
        if left < MIN_DAYS_LEFT:
            problems.append("%s expires in %d days (%s): update the pins" % (name, left, end))
    for fingerprint, name in EXPECTED.items():
        if fingerprint not in seen:
            problems.append("missing pinned root: %s" % name)
    if "PRIVATE KEY" in source:
        problems.append("a private key in BookFusionTrust.cpp")
    for problem in problems:
        print("FAIL " + problem)
    if not problems:
        print("ok: %d pinned roots (%s)" % (len(blocks), "; ".join(EXPECTED.values())))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
