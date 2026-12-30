"""Print exports.tsv from a checkout of the pinned orbdata revision."""

import base64
import hashlib
import json
import re
import sys
from pathlib import Path

from nids import HERE, nid

REVISION = "8ae46faa555b8ed32c384b4e7059694747d5f60d"
ROSTER = "1fa83db57237d9ba13ad1cc8f633e59a44f204590e2591fd5d7972f96e42b09d"
COVERAGE = HERE.parents[2] / "docs/coverage/ps5"


def identifier(name):
    return base64.b64encode(nid(name).to_bytes(8, "big"), altchars=b"+-").decode().rstrip("=")


def fingerprint(ids):
    return hashlib.sha256("".join(key + "\n" for key in sorted(ids)).encode()).hexdigest()


def render(orbdata):
    labels = {identifier(name): name for name in (HERE / "hle_names.txt").read_text().split()}
    labels.update({identifier(name): name for name in (HERE / "gen/agc_names.txt").read_text().split()})
    rows = {}
    for path in sorted(orbdata.glob("measured/ps5/*/core.json")):
        data = json.loads(path.read_text())
        library = data["library"]
        if data["image"]["firmware"] != "13.60" or library != path.parent.name:
            raise ValueError(path)
        names = orbdata / "names/ps5" / f"{library}.yaml"
        local = {}
        if names.is_file():
            for name in re.findall(r'^- function: "(\w+)"$', names.read_text(), re.MULTILINE):
                local[identifier(name)] = name
        for key in data["functions"]:
            label = labels.get(key, local.get(key, f"Unnamed export {key}"))
            rows[f"{library}:{key}"] = (label, library)
    if fingerprint(rows) != ROSTER:
        raise ValueError(f"expected all PS5 function namespaces at orbdata {REVISION}")
    audio = {f"libSceAudioOut:{line.split()[0]}" for line in
             (COVERAGE / "audio.tsv").read_text().splitlines() if line and not line.startswith(("#", "id\t"))}
    if audio != {key for key in rows if key.startswith("libSceAudioOut:")}:
        raise ValueError("legacy audio roster differs")
    print("# title: PlayStation 5 firmware 13.60 function exports by library namespace")
    print(f"# source: https://github.com/orbkit-dev/orbdata/tree/{REVISION} measured/ps5/*/core.json and names/ps5 (Unlicense); relift HLE spellings (MIT)")
    print("# scope: All function NIDs in every measured namespace except libSceAudioOut (audio.tsv). Objects, imports and other firmware versions are not functions in this census. See export-notes.md.")
    print("# evidence: tests")
    print("id\tname\tgroup")
    for key in sorted(rows.keys() - audio):
        print(key, *rows[key], sep="\t")


if __name__ == "__main__":
    render(Path(sys.argv[1]))
