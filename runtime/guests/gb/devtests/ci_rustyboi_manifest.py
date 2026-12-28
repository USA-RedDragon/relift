import hashlib
import re
import urllib.request


REV = "0eea93c951a99f5f10663d461745636d929ad4a9"
SUITES = {
    "mooneye": ("mooneye-test-suite", "4e4afcc24c512e87f7e690f25a45e06bc02cfbb4caeea44e714bf14c56a7a013"),
    "mooneye_wilbertpol": ("mooneye-test-suite-wilbertpol", "047f7d60b3a51c73c1607455ce38da44eacf4dacd5b03661f55b563aef20f4b4"),
}
MODELS = {"dmg": {"dmg0", "dmg", "mgb", "sgb", "sgb2"}, "cgb": {"cgb", "cgb0", "cgbe", "agb"}}
MARKERS = {"mooneye": 0x40, "mooneye_ed": 0xED}


def fetch_manifest(suite):
    _, digest = SUITES[suite]
    url = (f"https://raw.githubusercontent.com/USA-RedDragon/rustyboi/{REV}"
           f"/rustyboi-test-runner/suites/{suite}.manifest")
    with urllib.request.urlopen(url, timeout=30) as response:
        data = response.read()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"{suite}: unexpected manifest digest at {REV}")
    return data.decode("utf-8")


def selected_cases(selectors, read=fetch_manifest):
    if not selectors:
        raise ValueError("empty Rustyboi selection")
    manifests = {}
    cases = {}
    for selector in selectors:
        suite, name, expect = (selector[k] for k in ("suite", "name", "expect"))
        if set(selector) - {"suite", "name", "expect", "hardware"} or type(expect) is not int or expect < 1:
            raise ValueError(f"invalid selector: {selector}")
        if suite not in SUITES:
            raise ValueError(f"unsupported Rustyboi suite: {suite}")
        prefix, _ = SUITES[suite]
        if suite not in manifests:
            manifests[suite] = [line.split("|") for line in read(suite).splitlines()
                                if line.strip() and not line.lstrip().startswith("#")]
        hardware = selector.get("hardware")
        count = 0
        for row in manifests[suite]:
            if not re.fullmatch(name, row[0]):
                continue
            test, mode, protocol, rom, *fields = row
            if any(not field.startswith("rev=") for field in fields) or len(fields) > 1:
                raise ValueError(f"{suite}:{test}: unsupported options: {fields}")
            model = fields[0].removeprefix("rev=") if fields else mode
            if hardware is not None and model not in hardware:
                continue
            if protocol not in MARKERS or model not in MODELS.get(mode, ()):
                raise ValueError(f"{suite}:{test}: unsupported oracle or hardware: {protocol}/{mode}/{model}")
            path = re.escape(prefix) + r"/(?:acceptance|misc|emulator-only)/(?:[\w-]+/)*[\w-]+\.gbc?"
            if rom != f"gb-test-roms/{test}" or not re.fullmatch(path, test):
                raise ValueError(f"{suite}:{test}: not a permitted ROM: {rom}")
            cid = f"{suite}:{test}:{mode}:{model}"
            if cid in cases:
                raise ValueError(f"duplicate case: {cid}")
            cases[cid] = dict(id=cid, rom=test, mode=mode, hardware=model, protocol=protocol,
                              marker=MARKERS[protocol], timeout_frames=3560, timeout_cycles=249997440)
            count += 1
        if count != expect:
            raise ValueError(f"{suite}:{name}: expected {expect} cases, selected {count}")
    return list(cases.values())
