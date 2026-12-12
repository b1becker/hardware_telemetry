#!/usr/bin/env python3
"""Check config/resources.json and config/telemetry.json against the pinned
DMTF Redfish JSON schemas.

For every resource type: the advertised schema version file must exist.
For every telemetry property: the dotted path must exist in that schema
version, the declared type must match, "nullable" must agree with the schema,
and every enum value we may emit must be allowed by the schema.

Usage: check_registry.py <config dir> <json-schema dir>
Exit status 77 (ctest "skipped") when the schema directory is missing.
"""

import json
import os
import re
import sys

SKIP = 77


class Schemas:
    def __init__(self, directory):
        self.dir = directory
        self.cache = {}

    def load(self, name):
        if name not in self.cache:
            with open(os.path.join(self.dir, name)) as handle:
                self.cache[name] = json.load(handle)
        return self.cache[name]

    def exists(self, name):
        return os.path.exists(os.path.join(self.dir, name))

    def latest(self, base):
        pattern = re.compile(rf"^{re.escape(base)}\.v(\d+)_(\d+)_(\d+)\.json$")
        found = [(tuple(map(int, m.groups())), f) for f in os.listdir(self.dir) if (m := pattern.match(f))]
        return max(found)[1] if found else None

    def resolve(self, ref, current):
        url, _, fragment = ref.partition("#")
        name = os.path.basename(url) if url else current
        node = self.load(name)
        for part in [p for p in fragment.split("/") if p]:
            if part not in node and name.count(".") == 1:
                # Unversioned file whose definition lives in versioned files.
                latest = self.latest(name[:-5])
                if latest:
                    return self.resolve(f"{latest}#{fragment}", latest)
            node = node[part]
        return node, name

    def deref(self, node, current):
        for _ in range(20):
            if isinstance(node, dict) and "$ref" in node:
                node, current = self.resolve(node["$ref"], current)
            elif isinstance(node, dict) and "anyOf" in node and all("$ref" in x for x in node["anyOf"]):
                # Unversioned definition: anyOf every version -> use the latest.
                node, current = self.resolve(node["anyOf"][-1]["$ref"], current)
            else:
                break
        return node, current

    def property(self, schema_file, type_name, dotted):
        """Return (schema node, nullable) for a dotted path, or raise KeyError."""
        node, current = self.load(schema_file)["definitions"][type_name], schema_file
        nullable = False
        for part in dotted.split("."):
            node, current = self.deref(node, current)
            props = node.get("properties", {})
            if part not in props:
                raise KeyError(f"{part} not in {current}")
            node = props[part]
            nullable = False
            if "anyOf" in node:
                nullable = any(x.get("type") == "null" for x in node["anyOf"])
                non_null = [x for x in node["anyOf"] if x.get("type") != "null"]
                node = non_null[0] if len(non_null) == 1 else node
            if isinstance(node.get("type"), list):
                nullable = "null" in node["type"]
        target, current = self.deref(node, current)
        return target, nullable, node


def json_type(node):
    t = node.get("type")
    if isinstance(t, list):
        t = [x for x in t if x != "null"]
        t = t[0] if len(t) == 1 else t
    if t is None and "enum" in node:
        t = "string"
    return t


COMPATIBLE = {
    "string": {"string"}, "date-time": {"string"}, "duration": {"string"}, "enum": {"string"},
    "integer": {"integer"}, "number": {"number", "integer"}, "boolean": {"boolean"},
    "string_array": {"array"}, "object": {"object"},
}


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    config_dir, schema_dir = sys.argv[1], sys.argv[2]
    if not os.path.isdir(schema_dir):
        print(f"schema directory {schema_dir} not found; run tests/schema/fetch_schemas.sh")
        return SKIP
    schemas = Schemas(schema_dir)
    with open(os.path.join(config_dir, "resources.json")) as handle:
        resources = json.load(handle)["resources"]
    with open(os.path.join(config_dir, "telemetry.json")) as handle:
        telemetry = json.load(handle)["resources"]

    errors, checked = [], 0
    for type_name, spec in resources.items():
        schema_file = spec["schema"] + ".json"
        if not schemas.exists(schema_file):
            errors.append(f"{type_name}: schema file {schema_file} is not in the pinned bundle")
        latest = schemas.latest(type_name)
        if latest and latest != schema_file:
            print(f"note: {type_name} pins {schema_file}; bundle's latest is {latest}")
        collection = spec.get("collection")
        if collection and not schemas.exists(collection["schema"] + ".json"):
            errors.append(f"{type_name}: collection schema {collection['schema']} not in bundle")

    for type_name, properties in telemetry.items():
        schema_file = resources[type_name]["schema"] + ".json"
        for path, spec in properties.items():
            where = f"{type_name}.{path}"
            try:
                target, nullable, _ = schemas.property(schema_file, type_name, path)
            except KeyError as missing:
                errors.append(f"{where}: not defined in {schema_file} ({missing})")
                continue
            checked += 1
            expected = json_type(target)
            if spec["type"] == "string_array":
                item, _ = schemas.deref(target.get("items", {}), schema_file)
                if "anyOf" in item:
                    item = [x for x in item["anyOf"] if x.get("type") != "null"][0]
                    item, _ = schemas.deref(item, schema_file)
                if json_type(item) != "string":
                    errors.append(f"{where}: array items are {json_type(item)}, not strings")
            if expected not in COMPATIBLE[spec["type"]]:
                errors.append(f"{where}: registry type {spec['type']} but schema type {expected}")
            if spec["nullable"] != nullable:
                errors.append(f"{where}: registry nullable={spec['nullable']} but schema nullable={nullable}")
            allowed = target.get("enum")
            for value in spec.get("enum", []):
                if allowed is None or value not in allowed:
                    errors.append(f"{where}: enum value {value!r} not allowed by schema")
            if allowed and spec["type"] not in ("enum", "string_array"):
                errors.append(f"{where}: schema property is an enum; declare type \"enum\" with values")

    for error in errors:
        print("ERROR:", error)
    print(f"{checked} telemetry properties checked against {schema_dir}; {len(errors)} errors")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
