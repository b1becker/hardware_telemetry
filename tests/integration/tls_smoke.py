#!/usr/bin/env python3
"""HTTPS smoke test: serve with a throw-away self-signed certificate.

usage: tls_smoke.py --binary BIN --root FIXTURE --config-dir DIR

Checks that the daemon serves the service root over TLS with the given
certificate, and that plain HTTP on the same port is not served.
Exit status 77 (ctest "skipped") when the build has no TLS support or the
openssl command-line tool is missing.
"""

import argparse
import json
import os
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.request

SKIP = 77


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("--config-dir", required=True)
    args = parser.parse_args()

    if not shutil.which("openssl"):
        print("openssl CLI not found; skipping")
        return SKIP
    with tempfile.TemporaryDirectory() as tmp:
        cert, key = os.path.join(tmp, "cert.pem"), os.path.join(tmp, "key.pem")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                        "-keyout", key, "-out", cert], check=True, capture_output=True)
        port = free_port()
        proc = subprocess.Popen([args.binary, "--port", str(port), "--bind", "127.0.0.1", "--root", args.root,
                                 "--config-dir", args.config_dir, "--log-level", "warning",
                                 "--tls-cert", cert, "--tls-key", key],
                                stderr=subprocess.PIPE, text=True)
        try:
            context = ssl.create_default_context(cafile=cert)  # verifies chain and host name
            url = f"https://127.0.0.1:{port}/redfish/v1"
            doc = None
            for _ in range(100):
                if proc.poll() is not None:
                    err = proc.stderr.read()
                    if "no TLS support" in err:
                        print("daemon built without TLS support; skipping")
                        return SKIP
                    print(f"daemon exited: {err}")
                    return 1
                try:
                    with urllib.request.urlopen(url, context=context, timeout=5) as resp:
                        doc = json.loads(resp.read())
                        version = resp.headers.get("OData-Version")
                    break
                except (OSError, ssl.SSLError):
                    time.sleep(0.05)
            if doc is None:
                print("HTTPS service root not reachable")
                return 1
            failures = 0
            if doc.get("@odata.id") != "/redfish/v1" or version != "4.0":
                print(f"FAIL: unexpected service root over HTTPS: {doc}")
                failures += 1
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{port}/redfish/v1", timeout=3).read()
                print("FAIL: plain HTTP was served on the TLS port")
                failures += 1
            except Exception:
                pass
            print("HTTPS service root OK; plain HTTP refused" if not failures else f"{failures} failures")
            return 1 if failures else 0
        finally:
            proc.terminate()
            proc.wait(timeout=5)


if __name__ == "__main__":
    sys.exit(main())
