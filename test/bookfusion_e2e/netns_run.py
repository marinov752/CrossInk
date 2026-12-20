#!/usr/bin/env python3
"""Runs one simulator scenario in an isolated network namespace.

  unshare -rmn python3 netns_run.py --routes R.json --log REQ.jsonl --certdir DIR [--timeout S] -- PROGRAM [ARGS]

Inside the new user+mount+network namespace (no route to the internet):
  1. /etc/hosts is bind-mounted with www.bookfusion.com and bookfusion.com -> 127.0.0.1;
  2. loopback is brought up and mock_bookfusion.py serves HTTPS on 127.0.0.1:443;
  3. isolation is checked (BookFusion resolves to 127.0.0.1, a public address is unreachable);
  4. PROGRAM runs (environment inherited) with a timeout; the mock is stopped afterwards.
Exit status: PROGRAM's, 124 on timeout, 90-93 on a set-up failure.
"""
import argparse
import os
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--routes", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--certdir", required=True)
    ap.add_argument("--timeout", type=float, default=120)
    ap.add_argument("cmd", nargs=argparse.REMAINDER)
    args = ap.parse_args()
    cmd = args.cmd[1:] if args.cmd and args.cmd[0] == "--" else args.cmd
    if not cmd:
        print("netns_run: no program", file=sys.stderr)
        return 2
    if os.geteuid() != 0:
        print("netns_run: run me under `unshare -rmn`", file=sys.stderr)
        return 90

    hosts = tempfile.NamedTemporaryFile("w", delete=False, prefix="bf-hosts-")
    hosts.write("127.0.0.1 localhost\n::1 localhost\n127.0.0.1 www.bookfusion.com bookfusion.com\n")
    hosts.close()
    subprocess.run(["mount", "--bind", hosts.name, "/etc/hosts"], check=True)
    subprocess.run(["ip", "link", "set", "lo", "up"], check=True)

    if socket.gethostbyname("www.bookfusion.com") != "127.0.0.1":
        print("netns_run: www.bookfusion.com does not resolve to 127.0.0.1", file=sys.stderr)
        return 91
    try:
        socket.create_connection(("1.1.1.1", 443), timeout=1).close()
        print("netns_run: the namespace still reaches the internet", file=sys.stderr)
        return 92
    except OSError:
        pass

    cert = os.path.join(args.certdir, "cert.pem")
    key = os.path.join(args.certdir, "key.pem")
    mock = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "mock_bookfusion.py"), "--routes", args.routes, "--log", args.log,
         "--cert", cert, "--key", key],
        stdout=subprocess.DEVNULL, stderr=open(args.log + ".stderr", "w"))
    deadline = time.time() + 10
    while True:
        try:
            socket.create_connection(("127.0.0.1", 443), timeout=0.5).close()
            break
        except OSError:
            if time.time() > deadline or mock.poll() is not None:
                print("netns_run: mock server did not start", file=sys.stderr)
                mock.kill()
                return 93
            time.sleep(0.1)

    print("netns_run: isolated; mock BookFusion on 127.0.0.1:443", flush=True)
    try:
        code = subprocess.run(cmd, timeout=args.timeout).returncode
    except subprocess.TimeoutExpired:
        code = 124
    finally:
        mock.terminate()
        try:
            mock.wait(5)
        except subprocess.TimeoutExpired:
            mock.kill()
        os.unlink(hosts.name)
    return code


if __name__ == "__main__":
    sys.exit(main())
