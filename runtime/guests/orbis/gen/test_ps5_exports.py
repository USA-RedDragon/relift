import unittest

from ps5_exports import COVERAGE, HERE, ROSTER, fingerprint, identifier


def rows(path):
    records = (line.split("\t") for line in path.read_text().splitlines() if line and not line.startswith("#"))
    next(records)
    return records


class Exports(unittest.TestCase):
    def test_all_firmware_nids_including_unnamed(self):
        keys = []
        for key, label, library in rows(COVERAGE / "exports.tsv"):
            self.assertEqual(library, key.split(":")[0])
            if not label.startswith("Unnamed export "):
                self.assertEqual(key, f"{library}:{identifier(label)}")
            keys.append(key)
        keys.extend(f"{library}:{key}" for key, _, library in rows(COVERAGE / "audio.tsv"))
        self.assertEqual(fingerprint(keys), ROSTER)

    def test_public_agc_spellings(self):
        labels = {key: label for key, label, _ in rows(COVERAGE / "exports.tsv")}
        names = (HERE / "gen/agc_names.txt").read_text().split()
        self.assertEqual(len(set(names)), 180)
        for name in names:
            library = "libSceAgcDriver" if name.startswith("sceAgcDriver") else "libSceAgc"
            self.assertEqual(labels[f"{library}:{identifier(name)}"], name)

    def test_ps5_bindings_match_marks_except_named_stops(self):
        policies = {}
        for line in (HERE / "hle_libraries.tsv").read_text().splitlines():
            if line:
                name, library, profile = line.split("\t")
                policies[name] = (library, profile)
        names = {identifier(name): name for name in (HERE / "hle_names.txt").read_text().split()}
        bindings = set()
        for key, _, library in rows(COVERAGE / "exports.tsv"):
            name = names.get(key.split(":")[1])
            if not name or name in {"sceNetRecv", "sceNetSend", "sceRtcGetCurrentTick", "__stack_chk_fail"}:
                continue
            source, profile = policies.get(name, ("*", "both"))
            if source in ("*", library) and profile in ("ps5", "both"):
                bindings.add(key)
        marked = set()
        for _, kind, table, ids in rows(COVERAGE.parent / "marks.tsv"):
            if table == "ps5/exports" and kind == "coverage":
                marked.update(ids.split())
        self.assertEqual(bindings, marked)


if __name__ == "__main__":
    unittest.main()
