#!/usr/bin/env bash
# Download the pinned DMTF Redfish JSON schemas (DSP8010 2026.2) used by the
# schema tests.  The pin is recorded in config/resources.json.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dest="$here/dsp8010"
commit=4f81814e399213c9055863ddaff42791c6b3706a   # tag 2026.2
if [[ -f "$dest/.commit" && "$(cat "$dest/.commit")" == "$commit" ]]; then
    echo "schemas already present in $dest"; exit 0
fi
rm -rf "$dest" && mkdir -p "$dest"
git -C "$dest" init -q
git -C "$dest" remote add origin https://github.com/DMTF/Redfish-Publications.git
git -C "$dest" sparse-checkout set json-schema
git -C "$dest" fetch -q --depth 1 --filter=blob:none origin "$commit"
git -C "$dest" checkout -q FETCH_HEAD
rm -rf "$dest/.git"
echo "$commit" > "$dest/.commit"
echo "DMTF schemas (2026.2) in $dest/json-schema"
