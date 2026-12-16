"""Write manifest.json and SHA256SUMS for one component release.

A manifest lists every asset of the release with its size and sha256, the
RL_ABI_VERSION the component was built for, and the ABI range it requires of
its counterpart (a CLI needs a runtime in range, a runtime needs a CLI in
range). The launcher reads the manifest, verifies each download against it and
refuses a pair whose ABIs do not meet.
"""
import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

SEMVER = (r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"
          r"(?:-[0-9A-Za-z][0-9A-Za-z.-]*)?")
CLI_TAG = re.compile(rf"^cli-v({SEMVER})$")
RUNTIME_TAG = re.compile(rf"^runtime-([a-z0-9]+)-v({SEMVER})$")
TOOLCHAIN_TAG = re.compile(r"^toolchain-llvm-wasm-((?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)-r[1-9][0-9]*)$")
CLI_HOSTS = ("linux-x64", "linux-arm64", "windows-x64", "windows-arm64",
             "macos-x64", "macos-arm64")
RUNTIME_TARGETS = CLI_HOSTS + ("android-arm64", "android-x64", "ios-arm64", "ios-sim-arm64")
SKIP = ("manifest.json", "SHA256SUMS")


def parse_tag(tag):
    m = CLI_TAG.match(tag)
    if m:
        return "cli", None, m.group(1)
    m = RUNTIME_TAG.match(tag)
    if m:
        return "runtime", m.group(1), m.group(2)
    m = TOOLCHAIN_TAG.match(tag)
    if m:
        return "toolchain", None, m.group(1)
    raise ValueError(f"not a cli, runtime or toolchain release tag: {tag!r}")


def abi_version(header):
    found = re.findall(r"^#define\s+RL_ABI_VERSION\s+([0-9]+)u?\b", header, re.M)
    if len(found) != 1:
        raise ValueError("RL_ABI_VERSION must be defined exactly once")
    return int(found[0])


def cli_host(name):
    host = name.removeprefix("relift-").removesuffix(".exe")
    if not name.startswith("relift-") or host not in CLI_HOSTS:
        raise ValueError(f"not a CLI asset name: {name}")
    if host.startswith("windows-") != name.endswith(".exe"):
        raise ValueError(f"wrong extension for {name}")
    return host


def files(directory):
    return sorted(p for p in Path(directory).iterdir() if p.is_file() and p.name not in SKIP)


def entry(path):
    data = path.read_bytes()
    if not data:
        raise ValueError(f"{path.name} is empty")
    return {"name": path.name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def build(tag, directory, abi, targets=(), require_all=False, github_base=None, mirror_base=None):
    component, guest, version = parse_tag(tag)
    manifest = {"schema": 1, "component": component, "tag": tag, "version": version}
    if component != "toolchain":
        manifest["abi"] = abi
        manifest["requires"] = {"abi": {"min": abi, "max": abi}}
    paths = files(directory)
    if component == "toolchain":
        want = f"relift-llvm-wasm-{version}.tar.zst"
        if [p.name for p in paths] != [want]:
            raise ValueError(f"a toolchain release carries exactly {want}")
        assets = [entry(p) for p in paths]
    elif component == "cli":
        assets = []
        for p in paths:
            e = entry(p)
            e["host"] = cli_host(p.name)
            assets.append(e)
        if require_all and {a["host"] for a in assets} != set(CLI_HOSTS):
            raise ValueError("a CLI release needs all six hosts")
    else:
        manifest["guest"] = guest
        want = f"runtime-{guest}.tar.zst"
        wasm = f"runtime-{guest}-wasm32.tar.zst"
        if [p.name for p in paths if p.name != wasm] != [want]:
            raise ValueError(f"a runtime release carries {want} and optionally {wasm}")
        unknown = sorted(set(targets) - set(RUNTIME_TARGETS))
        if not targets or unknown:
            raise ValueError(f"runtime targets missing or unknown: {unknown or 'none given'}")
        manifest["targets"] = sorted(set(targets))
        assets = []
        for p in sorted(paths, key=lambda p: (p.name != wasm, p.name)):
            e = entry(p)
            if p.name == wasm:
                e["target"] = "wasm32-wasip1"
            assets.append(e)
    if mirror_base is not None and not github_base:
        raise ValueError("a mirror needs the GitHub base too")
    if mirror_base is not None and (not re.fullmatch(r"https://[^\s/]+(/[^\s]*)?", mirror_base)):
        raise ValueError(f"the mirror must be an https address: {mirror_base!r}")
    if github_base:
        for a in assets:
            urls = [f"{github_base.rstrip('/')}/{tag}/{a['name']}"]
            if mirror_base:
                urls.append(f"{mirror_base.rstrip('/')}/{tag}/{a['name']}")
            a["urls"] = urls
    manifest["assets"] = assets
    return manifest


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", required=True)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--abi-header")
    ap.add_argument("--target", action="append", default=[])
    ap.add_argument("--require-all-hosts", action="store_true")
    ap.add_argument("--github-base")
    ap.add_argument("--mirror-base")
    a = ap.parse_args(argv)
    if a.abi_header is None and not a.tag.startswith("toolchain-"):
        ap.error("--abi-header is required for a cli or runtime release")
    abi = abi_version(Path(a.abi_header).read_text()) if a.abi_header else None
    m = build(a.tag, a.dir, abi, a.target, a.require_all_hosts, a.github_base, a.mirror_base)
    out = Path(a.dir)
    (out / "manifest.json").write_text(json.dumps(m, indent=2) + "\n")
    (out / "SHA256SUMS").write_text("".join(f"{e['sha256']}  {e['name']}\n" for e in m["assets"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
