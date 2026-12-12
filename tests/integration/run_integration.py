#!/usr/bin/env python3
"""HTTP integration tests for the hardware-telemetry daemon.

Uses only the Python standard library so it runs on a stock Raspberry Pi OS.

Two ways to run it:

  # Start a daemon automatically (preferred; used by ctest)
  run_integration.py --binary build/hardware-telemetry --root tests/fixtures/raspberry_pi

  # Test a daemon that is already running (e.g. the systemd service on the Pi)
  run_integration.py --base-url http://localhost:18080

With --root the daemon reads a fixture filesystem, so exact values can be
asserted.  Without it (live hardware) only structural invariants are checked.
"""

import argparse
import urllib.parse
import concurrent.futures
import json
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

FAILURES = []
PASSES = 0


def check(condition, message):
    global PASSES
    if condition:
        PASSES += 1
    else:
        FAILURES.append(message)
        print("  FAIL:", message)


def request(base, path, method="GET", body=None, timeout=5):
    """Return (status, headers, parsed_json_or_None, raw_bytes)."""
    req = urllib.request.Request(base + path, method=method, data=body)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read()
            status, headers = resp.status, dict(resp.headers)
    except urllib.error.HTTPError as err:
        raw = err.read()
        status, headers = err.code, dict(err.headers)
    try:
        parsed = json.loads(raw) if raw else None
    except ValueError:
        parsed = None
    return status, headers, parsed, raw


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def request_no_redirect(base, path):
    opener = urllib.request.build_opener(NoRedirect)
    try:
        with opener.open(base + path, timeout=5) as resp:
            return resp.status, {k.lower(): v for k, v in resp.headers.items()}
    except urllib.error.HTTPError as err:
        return err.code, {k.lower(): v for k, v in err.headers.items()}


# --------------------------------------------------------------------------
# Structural checks that must hold on any hardware (the regression baseline)
# --------------------------------------------------------------------------

def check_resource(base, path, seen):
    """Fetch a resource, check common Redfish invariants, recurse into links."""
    if path in seen:
        return seen[path]
    status, _, doc, raw = request(base, path)
    seen[path] = doc
    check(status == 200, f"GET {path} -> {status}, expected 200")
    check(isinstance(doc, dict), f"GET {path} did not return a JSON object: {raw[:80]!r}")
    if not isinstance(doc, dict):
        return None
    check(doc.get("@odata.id") == path, f"{path}: @odata.id is {doc.get('@odata.id')!r}")
    odata_type = doc.get("@odata.type", "")
    check(odata_type.startswith("#") and "v1_XX" not in odata_type,
          f"{path}: invalid @odata.type {odata_type!r}")
    check(isinstance(doc.get("Name"), str) and doc["Name"],
          f"{path}: Name missing")
    if "Members" in doc:
        members = doc["Members"]
        check(isinstance(members, list), f"{path}: Members is not an array")
        if isinstance(members, list):
            check(doc.get("Members@odata.count") == len(members),
                  f"{path}: Members@odata.count {doc.get('Members@odata.count')} != {len(members)}")
            ids = [m.get("@odata.id") for m in members]
            check(len(ids) == len(set(ids)), f"{path}: duplicate members")
    else:
        check(isinstance(doc.get("Id"), str) and doc["Id"], f"{path}: Id missing")
        # The service root's Id is conventionally "RootService", not "v1".
        check(path.rstrip("/") == "/redfish/v1" or path.rstrip("/").endswith("/" + doc.get("Id", "?")),
              f"{path}: Id {doc.get('Id')!r} does not match URI")
    return doc


def collect_links(doc):
    """All @odata.id references found anywhere below the top level."""
    links = []

    def walk(node, top):
        if isinstance(node, dict):
            for key, value in node.items():
                if key == "@odata.id" and not top and isinstance(value, str):
                    links.append(value)
                else:
                    walk(value, False)
        elif isinstance(node, list):
            for item in node:
                walk(item, False)

    walk(doc, True)
    return links


def crawl(base, start):
    """Follow every link reachable from start; every link must resolve."""
    seen = {}
    queue = [start]
    while queue:
        path = queue.pop()
        if path in seen:
            continue
        doc = check_resource(base, path, seen)
        if isinstance(doc, dict):
            for link in collect_links(doc):
                if link.startswith("/redfish/v1") and link not in seen:
                    queue.append(link)
    return seen


def structural_tests(base, crawl_root):
    print("[structural] crawling from", crawl_root)
    seen = crawl(base, crawl_root)
    for required in ["/redfish/v1/Systems", "/redfish/v1/Systems/1",
                     "/redfish/v1/Systems/1/Processors",
                     "/redfish/v1/Chassis", "/redfish/v1/Chassis/1"]:
        if required not in seen:
            check_resource(base, required, seen)
    procs = seen.get("/redfish/v1/Systems/1/Processors") or {}
    check(len(procs.get("Members", [])) >= 1, "no processors discovered")
    for member in procs.get("Members", []):
        check_resource(base, member["@odata.id"], seen)

    print("[structural] error handling and read-only behaviour")
    status, _, doc, _ = request(base, "/redfish/v1/Systems/1/Processors/does-not-exist")
    check(status == 404, f"unknown processor -> {status}, expected 404")
    check(isinstance(doc, dict) and "error" in doc, "404 response has no error object")
    status, _, _, _ = request(base, "/redfish/v1/Systems/999")
    check(status == 404, f"unknown system -> {status}, expected 404")
    for method in ["POST", "PATCH", "PUT", "DELETE"]:
        status, _, _, _ = request(base, "/redfish/v1/Systems/1", method=method, body=b"{}")
        check(status == 405, f"{method} /redfish/v1/Systems/1 -> {status}, expected 405")
    return seen


def concurrency_tests(base, paths, rounds=20, workers=8):
    print(f"[reliability] {rounds * len(paths)} requests across {workers} threads")
    jobs = [p for _ in range(rounds) for p in paths]
    ok = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        for status, _, doc, _ in pool.map(lambda p: request(base, p), jobs):
            if status == 200 and isinstance(doc, dict):
                ok += 1
    check(ok == len(jobs), f"only {ok}/{len(jobs)} concurrent requests succeeded")


# --------------------------------------------------------------------------
# Exact-value checks against fixture filesystems
# --------------------------------------------------------------------------

def load_expectations(root):
    path = os.path.join(root, "expected.json")
    if not os.path.exists(path):
        return None
    with open(path) as handle:
        return json.load(handle)


def fixture_tests(base, expectations):
    """expected.json maps URI -> {"present": {...}, "absent": [...], "null": [...]}.

    Property names may be dotted paths into nested objects.
    """
    print("[fixture] checking exact values from expected.json")

    def lookup(doc, dotted):
        node = doc
        for part in dotted.split("."):
            if not isinstance(node, dict) or part not in node:
                return KeyError
            node = node[part]
        return node

    for uri, spec in expectations.get("resources", {}).items():
        status, _, doc, _ = request(base, uri)
        expected_status = spec.get("status", 200)
        check(status == expected_status, f"GET {uri} -> {status}, expected {expected_status}")
        if status != 200 or not isinstance(doc, dict):
            continue
        for prop, value in spec.get("present", {}).items():
            actual = lookup(doc, prop)
            if isinstance(value, float) and isinstance(actual, (int, float)):
                check(abs(actual - value) < 1e-6, f"{uri} {prop}: {actual!r} != {value!r}")
            else:
                check(actual == value, f"{uri} {prop}: {actual!r} != {value!r}")
                if isinstance(value, bool) or actual is KeyError:
                    continue
                check(type(actual) is type(value),
                      f"{uri} {prop}: JSON type {type(actual).__name__} != {type(value).__name__}")
        for prop in spec.get("absent", []):
            check(lookup(doc, prop) is KeyError, f"{uri} {prop} should be omitted")
        for prop in spec.get("null", []):
            check(lookup(doc, prop) is None, f"{uri} {prop} should be null")
        if "members" in spec:
            ids = [m["@odata.id"] for m in doc.get("Members", [])]
            check(sorted(ids) == sorted(spec["members"]),
                  f"{uri} members {ids} != {spec['members']}")
    for uri, location in expectations.get("redirects", {}).items():
        status, headers = request_no_redirect(base, uri)
        check(status == 301, f"GET {uri} -> {status}, expected 301")
        # Crow makes a relative Location absolute (http[s]://<Host>/...).
        actual = urllib.parse.urlsplit(headers.get("location") or "").path
        check(actual == location,
              f"{uri} redirects to {headers.get('location')!r}, expected {location!r}")


# --------------------------------------------------------------------------

def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def start_daemon(binary, root, config_dir, extra):
    port = free_port()
    cmd = [binary, "--port", str(port), "--bind", "127.0.0.1"]
    if root:
        cmd += ["--root", root]
    if config_dir:
        cmd += ["--config-dir", config_dir]
    cmd += extra
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    base = f"http://127.0.0.1:{port}"
    started = time.monotonic()
    while time.monotonic() - started < 10:
        if proc.poll() is not None:
            print(proc.stdout.read().decode(errors="replace"))
            raise SystemExit(f"daemon exited early with {proc.returncode}")
        try:
            request(base, "/redfish/v1", timeout=0.5)
            print(f"daemon ready on port {port} after {time.monotonic() - started:.2f}s")
            return proc, base
        except (urllib.error.URLError, ConnectionError, socket.timeout):
            time.sleep(0.05)
    proc.kill()
    raise SystemExit("daemon did not become ready within 10 s")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", help="daemon executable to start")
    parser.add_argument("--root", help="fixture filesystem root passed to the daemon")
    parser.add_argument("--config-dir", help="config directory passed to the daemon")
    parser.add_argument("--base-url", help="test an already running daemon instead")
    parser.add_argument("--crawl-root", default="/redfish/v1",
                        help="where the link crawl starts (default /redfish/v1)")
    args, extra = parser.parse_known_args()

    proc = None
    if args.base_url:
        base = args.base_url.rstrip("/")
    elif args.binary:
        proc, base = start_daemon(args.binary, args.root, args.config_dir, extra)
    else:
        parser.error("give --binary or --base-url")

    try:
        seen = structural_tests(base, args.crawl_root)
        concurrency_tests(base, sorted(p for p in seen if seen[p] is not None)[:12])
        if args.root:
            expectations = load_expectations(args.root)
            if expectations:
                fixture_tests(base, expectations)
    finally:
        if proc:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
            check(proc.returncode in (0, -15), f"daemon exit code {proc.returncode}")

    print(f"\n{PASSES} checks passed, {len(FAILURES)} failed")
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
