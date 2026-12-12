#!/usr/bin/env python3
"""Validate every response the daemon serves against the pinned DMTF schemas.

usage: validate_responses.py --binary BIN --root FIXTURE --config-dir DIR --schemas DIR

Starts the daemon against a fixture tree, crawls from /redfish/v1 following
every @odata.id, and validates each document against the versioned schema
named by its @odata.type, resolving $refs from the local schema bundle only
(no network).  Needs python3-jsonschema >= 4.18 (the "referencing" package).

Exit status 77 (ctest "skipped") when the schemas or jsonschema are missing.
"""

import argparse
import json
import os
import socket
import subprocess
import sys
import time
import urllib.request

SKIP = 77
SCHEMA_URL = "http://redfish.dmtf.org/schemas/v1/"

# Deliberate, documented deviations (docs/platform_support.md, "Redfish
# conformance").  Each entry: (URI, JSON path, schema message).  Anything not
# listed here fails the test.
KNOWN_DEVIATIONS = {
    # ServiceRoot.Links requires "Sessions", but the service implements no
    # SessionService and must not link to endpoints that do not exist.
    ("/redfish/v1", "Links", "'Sessions' is a required property"),
}


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def fetch(base, path):
    with urllib.request.urlopen(base + path, timeout=5) as resp:
        return json.loads(resp.read())


def links(doc):
    """Every @odata.id below the top level of a document."""
    found = []

    def walk(node, top):
        if isinstance(node, dict):
            if not top and isinstance(node.get("@odata.id"), str):
                found.append(node["@odata.id"])
            for value in node.values():
                walk(value, False)
        elif isinstance(node, list):
            for value in node:
                walk(value, False)

    walk(doc, True)
    return found


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("--config-dir", required=True)
    parser.add_argument("--schemas", required=True)
    args = parser.parse_args()

    if not os.path.isdir(args.schemas):
        print(f"schema directory {args.schemas} not found; run tests/schema/fetch_schemas.sh")
        return SKIP
    try:
        import jsonschema
        from referencing import Registry, Resource
        from referencing.jsonschema import DRAFT7
    except ImportError as err:
        print(f"jsonschema/referencing not available ({err}); skipping")
        return SKIP

    def retrieve(uri):
        if not uri.startswith(SCHEMA_URL):
            raise LookupError(f"refusing non-DMTF schema reference {uri}")
        with open(os.path.join(args.schemas, uri[len(SCHEMA_URL):])) as handle:
            return Resource.from_contents(json.load(handle), default_specification=DRAFT7)

    registry = Registry(retrieve=retrieve)

    port = free_port()
    proc = subprocess.Popen([args.binary, "--port", str(port), "--bind", "127.0.0.1", "--root", args.root,
                             "--config-dir", args.config_dir, "--log-level", "warning"])
    base = f"http://127.0.0.1:{port}"
    try:
        for _ in range(100):
            try:
                fetch(base, "/redfish/v1")
                break
            except OSError:
                time.sleep(0.05)
        else:
            print("daemon did not start")
            return 1

        failures = 0
        deviations = 0
        checked = 0
        queue, seen = ["/redfish/v1"], set()
        while queue:
            path = queue.pop(0)
            if path in seen:
                continue
            seen.add(path)
            doc = fetch(base, path)
            queue.extend(links(doc))
            odata_type = doc.get("@odata.type", "")
            # "#Processor.v1_24_0.Processor" -> Processor.v1_24_0.json#/definitions/Processor
            # "#ProcessorCollection.ProcessorCollection" -> ProcessorCollection.json#/definitions/...
            namespace, _, name = odata_type.lstrip("#").rpartition(".")
            schema = {"$ref": f"{SCHEMA_URL}{namespace}.json#/definitions/{name}"}
            validator = jsonschema.Draft7Validator(schema, registry=registry)
            errors = sorted(validator.iter_errors(doc), key=lambda e: list(e.absolute_path))
            checked += 1
            for error in errors:
                where = "/".join(str(p) for p in error.absolute_path) or "(document)"
                if (path, where, error.message) in KNOWN_DEVIATIONS:
                    deviations += 1
                    print(f"  known deviation {path} {where}: {error.message}")
                    continue
                failures += 1
                print(f"  FAIL {path} [{odata_type}] {where}: {error.message[:300]}")
        print(f"{checked} responses validated against DMTF schemas; "
              f"{failures} errors, {deviations} documented deviations")
        return 1 if failures else 0
    finally:
        proc.terminate()
        proc.wait(timeout=5)


if __name__ == "__main__":
    sys.exit(main())
