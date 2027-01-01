"""Write manifest.json and SHA256SUMS for one component release.

A manifest lists every asset of the release with its size and sha256, the
RL_ABI_VERSION the component was built for, and the ABI range it requires of
its counterpart (a CLI needs a runtime in range, a runtime needs a CLI in
range). The launcher reads the manifest, verifies each download against it and
refuses a pair whose ABIs do not meet.
"""
import argparse
import gzip
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path
from urllib.parse import urlsplit

SEMVER = (r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"
          r"(?:-[0-9A-Za-z][0-9A-Za-z.-]*)?")
CLI_TAG = re.compile(rf"^cli-v({SEMVER})$")
CLI_WASI_TAG = re.compile(rf"^cli-wasi-v({SEMVER})$")
RUNTIME_TAG = re.compile(rf"^runtime-([a-z0-9]+)-v({SEMVER})$")
TOOLCHAIN_TAG = re.compile(rf"^toolchain-llvm-wasm-v({SEMVER})$")
NATIVE_TAG = re.compile(rf"^toolchain-(nasm|zig|ninja|appimagetool|profdata)-v({SEMVER})$")
NATIVE_LIMITS = {"nasm": 64, "zig": 256, "ninja": 8, "appimagetool": 64, "profdata": 64}
PROFDATA_PAIR = ("llvm-profdata", "libclang_rt.profile.a")
RUSTLIB_TAG = re.compile(rf"^toolchain-rustlib-(xlate|flipper|rtcode-arm64|rtcode-x86|screenfx)-v({SEMVER})$")
RUSTLIBS = {
    "xlate": ("librelift_gpu_xlate.a", []),
    "flipper": ("librelift_gpu_flipperc.a", ["std"]),
    "rtcode-arm64": ("librelift_rtcode_ffi.a", ["arm64"]),
    "rtcode-x86": ("librelift_rtcode_ffi.a", ["x86"]),
    "screenfx": ("librelift_screenfx.a", []),
}
RUSTLIB_LIMIT = 128 * 1024 * 1024
SCREENFX_TARGETS = {
    "linux-x64": "x86_64-unknown-linux-gnu",
    "linux-arm64": "aarch64-unknown-linux-gnu",
    "windows-x64": "x86_64-pc-windows-gnullvm",
    "windows-arm64": "aarch64-pc-windows-gnullvm",
    "macos-x64": "x86_64-apple-darwin",
    "macos-arm64": "aarch64-apple-darwin",
    "android-arm64": "aarch64-linux-android",
    "ios-arm64": "aarch64-apple-ios",
}
NASM_HOSTS = {"linux-x64", "macos-x64", "windows-x64"}
APPIMAGE_TAG = re.compile(rf"^toolchain-appimage-runtime-v({SEMVER})$")
APPIMAGE_REVISION = re.compile(r"toolchain-appimage-runtime-([0-9]{8})-r[1-9][0-9]*")
LLVM_VERSION = re.compile(r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)")
CLI_HOSTS = ("linux-x64", "linux-arm64", "windows-x64", "windows-arm64",
             "macos-x64", "macos-arm64")
RUNTIME_TARGETS = CLI_HOSTS + ("android-arm64", "android-x64", "ios-arm64", "ios-sim-arm64")
# Release guest -> inner browser pack guest. Linux libraries use the same source-kit release.
WASM_PACK_GUESTS = {"gb": "gb", "gba": "gba", "n64": "n64", "nds": "nds", "sms": "sms",
                    "supervision": "supervision", "linux": "library"}
SKIP = ("manifest.json", "SHA256SUMS")
CLI_NOTICE = "relift-cli-LICENSE.txt"
CLI_WASI = "relift-wasm32-wasip1.wasm"


def parse_tag(tag):
    m = CLI_TAG.fullmatch(tag)
    if m:
        return "cli", None, m.group(1)
    m = CLI_WASI_TAG.fullmatch(tag)
    if m:
        return "cli-wasi", None, m.group(1)
    m = RUNTIME_TAG.match(tag)
    if m:
        return "runtime", m.group(1), m.group(2)
    m = NATIVE_TAG.fullmatch(tag) or TOOLCHAIN_TAG.fullmatch(tag) or RUSTLIB_TAG.fullmatch(tag)
    if m:
        return "toolchain", None, m.groups()[-1]
    m = APPIMAGE_TAG.fullmatch(tag)
    if m:
        return "appimage-runtime", None, m.group(1)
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
    with path.open("rb") as asset:
        digest = hashlib.file_digest(asset, "sha256").hexdigest()
        size = asset.tell()
    if not size:
        raise ValueError(f"{path.name} is empty")
    return {"name": path.name, "size": size, "sha256": digest}


def native_pins(tool):
    pins = json.loads(Path(__file__).with_name("native-tool-pins.json").read_text())
    row = pins.get(tool)
    if row is None or not row["hosts"]:
        raise ValueError(f"No upstream pins for {tool}")
    if not re.fullmatch(SEMVER, row["version"]):
        raise ValueError(f"Invalid upstream version for {tool}")
    for host, pin in row["hosts"].items():
        platform, _, arch = host.partition("-")
        if host not in CLI_HOSTS or not re.fullmatch(r"[0-9a-f]{64}", pin["sha256"]):
            raise ValueError(f"Invalid upstream pin for {tool} on {host}")
        cpu = {"x64": "x86_64", "arm64": "aarch64"}[arch]
        version = row["version"]
        if tool == "zig":
            ext = "zip" if platform == "windows" else "tar.xz"
            origin = f"https://ziglang.org/download/{version}/zig-{cpu}-{platform}-{version}.{ext}"
        elif tool == "appimagetool" and platform == "linux":
            origin = f"https://github.com/AppImage/appimagetool/releases/download/{version}/appimagetool-{cpu}.AppImage"
        elif tool == "ninja":
            name = {"linux-x64": "linux", "linux-arm64": "linux-aarch64", "macos-x64": "mac",
                    "macos-arm64": "mac", "windows-x64": "win", "windows-arm64": "winarm64"}[host]
            origin = f"https://github.com/ninja-build/ninja/releases/download/v{version}/ninja-{name}.zip"
        elif tool == "profdata" and host != "macos-x64":
            name = {
                "linux-x64": f"LLVM-{version}-Linux-X64",
                "linux-arm64": f"LLVM-{version}-Linux-ARM64",
                "macos-arm64": f"LLVM-{version}-macOS-ARM64",
                "windows-x64": f"clang%2Bllvm-{version}-x86_64-pc-windows-msvc",
                "windows-arm64": f"clang%2Bllvm-{version}-aarch64-pc-windows-msvc",
            }[host]
            origin = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{version}/{name}.tar.xz"
            if type(pin.get("size")) is not int or not 0 < pin["size"] <= 3 * 1024**3:
                raise ValueError(f"Invalid upstream size for {tool} on {host}")
        else:
            raise ValueError(f"Invalid upstream pin for {tool} on {host}")
        if pin["url"] != origin:
            raise ValueError(f"Invalid upstream URL for {tool} on {host}")
    return row["hosts"]


def native_asset(tool, host):
    if (tool, host) == ("profdata", "linux-x64"):
        return "profdata-linux-x64.tar.gz"
    suffix = {"zig": ".tar.zst", "appimagetool": ".AppImage"}.get(tool)
    if suffix is None:
        suffix = ".exe" if host.startswith("windows-") else ""
    return f"{tool}-{host}{suffix}"


def validate_profdata_pair(path):
    seen = set()
    try:
        with tarfile.open(path, "r|gz") as archive:
            for member in archive:
                if (member.name not in PROFDATA_PAIR or member.name in seen
                        or member.type != tarfile.REGTYPE or member.linkname
                        or not 0 < member.size <= 32 * 1024**2):
                    raise ValueError("Invalid profdata archive member")
                seen.add(member.name)
    except (OSError, tarfile.TarError) as error:
        raise ValueError("Invalid profdata archive") from error
    if seen != set(PROFDATA_PAIR):
        raise ValueError("Incomplete profdata archive")


def pack_profdata(source, directory):
    pin = native_pins("profdata")["linux-x64"]
    root = pin["url"].rsplit("/", 1)[1].removesuffix(".tar.xz")
    paths = dict(zip((f"{root}/bin/llvm-profdata",
                      f"{root}/lib/clang/21/lib/x86_64-unknown-linux-gnu/libclang_rt.profile.a"),
                     PROFDATA_PAIR))
    selected = {}
    with source.open("rb") as data:
        if os.fstat(data.fileno()).st_size != pin["size"]:
            raise ValueError("Wrong upstream profdata archive size")
        if hashlib.file_digest(data, "sha256").hexdigest() != pin["sha256"]:
            raise ValueError("Wrong upstream profdata archive digest")
        data.seek(0)
        with tarfile.open(fileobj=data, mode="r|xz") as archive:
            for member in archive:
                name = paths.get(member.name)
                if name is None:
                    continue
                if (name in selected or member.type != tarfile.REGTYPE or member.linkname
                        or not 0 < member.size <= 32 * 1024**2):
                    raise ValueError(f"Invalid upstream profdata member: {member.name}")
                with archive.extractfile(member) as stream:
                    selected[name] = stream.read()
    if selected.keys() != set(PROFDATA_PAIR):
        raise ValueError("Incomplete upstream profdata archive")
    with tempfile.TemporaryDirectory(dir=directory) as stage:
        dest = directory / native_asset("profdata", "linux-x64")
        packed = Path(stage) / dest.name
        with packed.open("wb") as raw:
            with gzip.GzipFile(filename="", fileobj=raw, mode="wb", mtime=0) as compressed:
                with tarfile.open(fileobj=compressed, mode="w", format=tarfile.USTAR_FORMAT) as out:
                    for name in PROFDATA_PAIR:
                        member = tarfile.TarInfo(name)
                        member.size = len(selected[name])
                        member.mode = 0o755 if name == "llvm-profdata" else 0o644
                        out.addfile(member, io.BytesIO(selected[name]))
        packed.replace(dest)


def build(tag, directory, abi, targets=(), require_all=False, github_base=None, mirror_base=None,
          *, upstream=None, signed=False):
    component, guest, version = parse_tag(tag)
    manifest = {"schema": 1, "component": component, "tag": tag, "version": version}
    if component in ("cli", "cli-wasi", "runtime"):
        manifest["abi"] = abi
        manifest["requires"] = {"abi": {"min": abi, "max": abi}}
    paths = files(directory)
    if signed:
        paths = [p for p in paths if p.name != "manifest.json.sig"]
    if rustlib := RUSTLIB_TAG.fullmatch(tag):
        variant = rustlib.group(1)
        name, features = RUSTLIBS[variant]
        multi = variant == "screenfx" and version != "0.1.0"
        supported = SCREENFX_TARGETS if multi else {"linux-x64": "x86_64-unknown-linux-gnu"}
        hosts = {f"toolchain-rustlib-{variant}-{host}.tar.zst": host for host in supported}
        notice_name = f"rustlib-{variant}-LICENSE.txt"
        if not github_base or not mirror_base:
            raise ValueError("a Rust library release needs GitHub and a mirror")
        names = {p.name for p in paths}
        packages = names - {notice_name}
        if (notice_name not in names or not packages or not packages <= hosts.keys()
                or (require_all and packages != hosts.keys()) or any(p.is_symlink() for p in paths)):
            raise ValueError("a Rust library release needs its host archives and license")
        assets = []
        rustlibs = {}
        for asset in paths:
            if asset.name == notice_name:
                continue
            host = hosts[asset.name]
            if asset.stat().st_size > RUSTLIB_LIMIT:
                raise ValueError("oversized Rust library package")
            assets.append(dict(entry(asset), host=host))
            if multi:
                assets[-1]["target"] = supported[host]
            rustlibs[host] = {"relift_tag": tag if variant == "screenfx" else f"cli-v{version}",
                              "target": supported[host], "features": features, "archive": name,
                              "sha256": rustlib_digest(asset, name)}
        notice_path = Path(directory) / notice_name
        notice = entry(notice_path)
        if not 0 < notice["size"] <= 2 * 1024 * 1024:
            raise ValueError("invalid Rust library notice size")
        if variant == "screenfx" and not signed and notice_path.read_bytes() != (Path(__file__).resolve().parents[2] / "gpus/screenfx/NOTICE").read_bytes():
            raise ValueError("ScreenFX notice does not match the source notice")
        manifest["sidecars"] = [notice]
        if multi:
            manifest["rustlibs"] = rustlibs
            manifest["targets"] = sorted(supported[host] for host in rustlibs)
        else:
            manifest["rustlib"] = rustlibs["linux-x64"]
    elif native := NATIVE_TAG.fullmatch(tag):
        tool = native.group(1)
        limit = NATIVE_LIMITS[tool]
        pins = {} if tool == "nasm" else native_pins(tool)
        supported = NASM_HOSTS if tool == "nasm" else pins.keys()
        if tool in {"appimagetool", "profdata"}:
            versions = json.loads(Path(__file__).with_name("native-tool-pins.json").read_text())
            if version != versions[tool]["version"]:
                raise ValueError(f"No upstream pin for {tool} version {version}")
        hosts = {native_asset(tool, host): host for host in supported}
        license_name = f"{tool}-LICENSE.txt"
        names = {p.name for p in paths}
        for host in RUNTIME_TARGETS:
            if host not in supported and native_asset(tool, host) in names:
                raise ValueError(f"No upstream pin for {tool} on {host}")
        if not github_base or not mirror_base:
            raise ValueError(f"{tool} requires GitHub and a mirror")
        if names != hosts.keys() | {license_name} or any(p.is_symlink() for p in paths):
            raise ValueError(f"a {tool} release needs its host artifacts and license")
        assets = [dict(entry(p), host=hosts[p.name]) for p in paths if p.name in hosts]
        if any(asset["size"] > limit * 1024 * 1024 for asset in assets):
            raise ValueError(f"{tool} exceeds its {limit} MiB download limit")
        if tool == "appimagetool":
            for asset in assets:
                if asset["sha256"] != pins[asset["host"]]["sha256"]:
                    raise ValueError(f"{asset['name']} does not match the pinned SHA-256")
        if tool == "profdata":
            validate_profdata_pair(Path(directory) / native_asset(tool, "linux-x64"))
        notice = entry(Path(directory) / license_name)
        if notice["size"] > 2 * 1024 * 1024:
            raise ValueError(f"the {tool} license exceeds its 2 MiB reader limit")
        manifest["sidecars"] = [notice]
    elif component == "toolchain":
        if upstream is None or not LLVM_VERSION.fullmatch(upstream[0]) or upstream[1] < 1:
            raise ValueError("the LLVM version must be major.minor.patch and its revision positive")
        manifest["upstream"] = {"llvm": upstream[0], "revision": upstream[1]}
        want = f"relift-llvm-wasm-{version}.tar.zst"
        if [p.name for p in paths] != [want]:
            raise ValueError(f"a toolchain release carries exactly {want}")
        assets = [entry(p) for p in paths]
    elif component == "appimage-runtime":
        revision = APPIMAGE_REVISION.fullmatch(upstream or "")
        if not revision:
            raise ValueError("an AppImage release requires the upstream runtime revision")
        date = revision[1]
        want = {"runtime-x86_64", "runtime-aarch64", f"type2-runtime-{date}.tar.gz",
                f"appimage-runtime-{date}-relink.tar.gz", "appimage-runtime-NOTICES.txt"}
        if {p.name for p in paths} != want:
            raise ValueError("the AppImage release requires both stubs, the upstream archive, relink kit and notice")
        manifest["upstream"] = {"revision": upstream}
        assets = [entry(p) for p in paths]
    elif component == "cli-wasi":
        if {p.name for p in paths} != {CLI_WASI, CLI_NOTICE}:
            raise ValueError("a WASI CLI release requires its Wasm binary and license notice")
        with (Path(directory) / CLI_WASI).open("rb") as stream:
            if stream.read(8) != b"\0asm\x01\0\0\0":
                raise ValueError("the WASI CLI is not a Wasm v1 binary")
        assets = [dict(entry(Path(directory) / CLI_WASI), target="wasm32-wasip1")]
        manifest["sidecars"] = [entry(Path(directory) / CLI_NOTICE)]
    elif component == "cli":
        assets = []
        for p in paths:
            e = entry(p)
            if p.name == CLI_NOTICE:
                if e["size"] > 2 * 1024 * 1024:
                    raise ValueError("CLI notice exceeds its 2 MiB reader limit")
                manifest["sidecars"] = [e]
                continue
            e["host"] = cli_host(p.name)
            assets.append(e)
        if require_all and {a["host"] for a in assets} != set(CLI_HOSTS):
            raise ValueError("a CLI release needs all six hosts")
    else:
        manifest["guest"] = guest
        want = f"runtime-{guest}.tar.zst"
        wasm = f"runtime-{guest}-wasm32.tar.zst"
        native = {p.name for p in paths if p.name != wasm}
        targeted = {f"runtime-{guest}-{target}.tar.zst": target for target in targets}
        if native != {want} and native != set(targeted):
            raise ValueError(f"expected {want} or exactly one native archive per target")
        unknown = sorted(set(targets) - set(RUNTIME_TARGETS))
        if not targets or unknown:
            raise ValueError(f"runtime targets missing or unknown: {unknown or 'none given'}")
        manifest["targets"] = sorted(set(targets))
        assets = []
        for p in sorted(paths, key=lambda p: (p.name != wasm, p.name)):
            e = entry(p)
            if p.name == wasm:
                e["target"] = "wasm32-wasip1"
            elif p.name in targeted:
                e["target"] = targeted[p.name]
            assets.append(e)
    if mirror_base is not None and not github_base:
        raise ValueError("a mirror needs the GitHub base too")
    if mirror_base is not None and (not re.fullmatch(r"https://[^\s/]+(/[^\s]*)?", mirror_base)):
        raise ValueError(f"the mirror must be an https address: {mirror_base!r}")
    if github_base:
        for a in assets + manifest.get("sidecars", []):
            urls = [f"{github_base.rstrip('/')}/{tag}/{a['name']}"]
            if mirror_base:
                urls.append(f"{mirror_base.rstrip('/')}/{tag}/{a['name']}")
            a["urls"] = urls
    manifest["assets"] = assets
    return manifest


def metadata(manifest):
    assets = manifest["assets"] + manifest.get("sidecars", [])
    return {
        "manifest.json": (json.dumps(manifest, indent=2) + "\n").encode(),
        "SHA256SUMS": "".join(f"{e['sha256']}  {e['name']}\n" for e in assets).encode(),
    }


def unique_fields(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate key {key} in inner manifest.json")
        result[key] = value
    return result


def read_wasm_pack(archive, stream, guest):
    root = f"relift-runtime-{guest}-wasm32"
    manifest = None
    files = {}
    seen = set()
    with tarfile.open(fileobj=stream, mode="r|") as pack:
        for member in pack:
            name = member.name
            parts = name.split("/")
            if (name in seen or parts[0] != root
                    or any(part in ("", ".", "..") for part in parts)):
                raise ValueError(f"{archive.name}: invalid or duplicate member {name}")
            seen.add(name)
            if member.isdir():
                continue
            if not member.isfile() or name == root:
                raise ValueError(f"{archive.name}: not a regular file: {name}")
            path = name.removeprefix(root + "/")
            with pack.extractfile(member) as data:
                if path == "manifest.json":
                    if member.size > 4 * 1024 * 1024:
                        raise ValueError(f"{archive.name}: oversized manifest.json")
                    manifest = json.load(data, object_pairs_hook=unique_fields)
                else:
                    files[path] = (member.size, hashlib.file_digest(data, "sha256").hexdigest())
    return manifest, files


def rustlib_digest(archive, name):
    with subprocess.Popen(["zstd", "-dc", "--", archive], stdout=subprocess.PIPE) as decoder:
        with tarfile.open(fileobj=decoder.stdout, mode="r|") as pack:
            member = pack.next()
            if (not member or member.name != name or not member.isfile() or member.linkname
                    or not 8 <= member.size <= RUSTLIB_LIMIT):
                raise ValueError(f"{archive.name}: invalid Rust library member")
            with pack.extractfile(member) as data:
                magic = data.read(8)
                if magic != b"!<arch>\n":
                    raise ValueError(f"{archive.name}: not a static library")
                digest = hashlib.sha256(magic)
                for chunk in iter(lambda: data.read(65536), b""):
                    digest.update(chunk)
            if pack.next() is not None:
                raise ValueError(f"{archive.name}: unexpected archive member")
        padding = decoder.stdout.read(65537)
        if len(padding) > 65536 or any(padding) or decoder.wait():
            raise ValueError(f"{archive.name}: invalid compressed tar stream")
    return digest.hexdigest()


def verify_wasm_pack(archive, guest, version):
    # The outer digest authenticates the tarball, not the consistency of its
    # embedded manifest. Stream the files without unpacking paths onto disk.
    notice = "licenses/runtime-NOTICES"
    try:
        with subprocess.Popen(["zstd", "-dc", "--", archive], stdout=subprocess.PIPE) as decoder:
            manifest, files = read_wasm_pack(archive, decoder.stdout, guest)
            # tar stops at the end marker; let zstd finish checking its frame.
            while decoder.stdout.read(65536):
                pass
            if decoder.wait():
                raise ValueError(f"{archive.name}: zstd decompression failed")
    except tarfile.TarError as error:
        raise ValueError(f"{archive.name}: invalid tar archive") from error
    if (not isinstance(manifest, dict) or manifest.get("guest") != guest
            or manifest.get("version") != version or manifest.get("target") != "wasm32-wasip1"
            or not isinstance(manifest.get("files"), list)):
        raise ValueError(f"{archive.name}: invalid inner manifest.json")
    if notice not in files or not files[notice][0]:
        raise ValueError(f"{archive.name}: missing or empty {notice}")
    for row in manifest["files"]:
        if not isinstance(row, dict) or not isinstance(row.get("path"), str):
            raise ValueError(f"{archive.name}: invalid inner file entry")
        path = row["path"]
        if type(row.get("size")) is not int or files.pop(path, None) != (row["size"], row.get("sha256")):
            raise ValueError(f"{archive.name}: duplicate or mismatched inner file {path}")
    if files:
        raise ValueError(f"{archive.name}: unlisted inner file {next(iter(files))}")


def verify_runtime(tag, out, abi, github_base, mirror_base, public_key_hex=None):
    # Rebuild from the tag and actual archives, never from the supplied file list.
    component, guest, version = parse_tag(tag)
    if component != "runtime":
        raise ValueError("expected a runtime tag")
    targets = RUNTIME_TARGETS if guest in ("gb", "gba", "nds", "n64", "sms", "supervision", "switch") else CLI_HOSTS
    expected = {"manifest.json", "SHA256SUMS"}
    shared = f"runtime-{guest}.tar.zst"
    if (out / shared).exists():
        expected.add(shared)
    else:
        expected.update(f"runtime-{guest}-{target}.tar.zst" for target in targets)
    pack_guest = WASM_PACK_GUESTS.get(guest)
    if pack_guest:
        expected.add(f"runtime-{guest}-wasm32.tar.zst")
    signed = public_key_hex is not None
    if signed:
        expected.add("manifest.json.sig")
    paths = list(out.iterdir())
    if (out.is_symlink() or {p.name for p in paths} != expected
            or any(p.is_symlink() or not p.is_file() for p in paths)):
        raise ValueError(f"{tag}: wrong runtime file set; expected {sorted(expected)}")
    manifest = build(tag, out, abi, targets, github_base=github_base, mirror_base=mirror_base,
                     signed=signed)
    for name, data in metadata(manifest).items():
        if (out / name).read_bytes() != data:
            raise ValueError(f"{tag}: {name} does not match the runtime archives and tag")
    if signed:
        verify_signature(out / "manifest.json", out / "manifest.json.sig", public_key_hex)
    if pack_guest:
        verify_wasm_pack(out / f"runtime-{guest}-wasm32.tar.zst", pack_guest, version)


def verify_signature(manifest, signature, public_key_hex):
    if not re.fullmatch(r"[0-9a-fA-F]{64}", public_key_hex):
        raise ValueError("expected a pinned Ed25519 public key")
    key = bytes.fromhex("302a300506032b6570032100" + public_key_hex)
    if signature.stat().st_size != 64 or subprocess.run(
        ["openssl", "pkeyutl", "-verify", "-pubin", "-keyform", "DER", "-inkey", "/dev/stdin",
         "-rawin", "-in", manifest, "-sigfile", signature], input=key, capture_output=True
    ).returncode:
        raise ValueError(f"{manifest}: invalid manifest signature")


def verify_runtime_command(argv):
    parser = argparse.ArgumentParser(prog="release_manifest.py verify-runtime")
    parser.add_argument("tag")
    parser.add_argument("directory", type=Path)
    parser.add_argument("--signed", action="store_true")
    args = parser.parse_args(argv)
    header = Path(__file__).resolve().parents[2] / "runtime/core/include/relift/abi_core.h"
    server = os.environ.get("GITHUB_SERVER_URL", "https://github.com")
    try:
        base = f"{server}/{os.environ['GITHUB_REPOSITORY']}/releases/download"
        verify_runtime(args.tag, args.directory, abi_version(header.read_text()), base,
                       os.environ.get("MIRROR_BASE") or None,
                       os.environ["MANIFEST_PUBLIC_KEY_HEX"] if args.signed else None)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"verify-runtime: {error}\n")
    return 0


def mirror_release(root, tag, public_key, mirror):
    component, guest, version = parse_tag(tag)
    directory = root / tag
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError(f"{tag}: missing local release directory")

    def file(name):
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", name):
            raise ValueError(f"{tag}: invalid asset name")
        path = directory / name
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"{tag}: missing regular file {name}")
        return path

    manifest_file = file("manifest.json")
    signature = file("manifest.json.sig")
    if signature.stat().st_size != 64 or subprocess.run(
        ["openssl", "pkeyutl", "-verify", "-pubin", "-inkey", public_key,
         "-rawin", "-in", manifest_file, "-sigfile", signature], capture_output=True
    ).returncode:
        raise ValueError(f"{tag}: invalid manifest signature")
    manifest = json.loads(manifest_file.read_bytes())
    if (manifest.get("schema"), manifest.get("component"), manifest.get("tag"),
        manifest.get("guest"), manifest.get("version")) != (1, component, tag, guest, version):
        raise ValueError(f"{tag}: mismatched manifest identity")
    base = "https://github.com/USA-RedDragon/relift/releases/download"
    assets = []
    expected_sums = []
    names = {"manifest.json", "manifest.json.sig", "SHA256SUMS"}
    for listed in manifest["assets"] + manifest.get("sidecars", []):
        name = listed["name"]
        if name in names:
            raise ValueError(f"{tag}: duplicate asset {name}")
        names.add(name)
        actual = entry(file(name))
        if actual["sha256"] != listed["sha256"] or actual["size"] != listed["size"]:
            raise ValueError(f"{tag}/{name}: size or SHA-256 does not match signed manifest")
        if component == "runtime" and name == f"runtime-{guest}-wasm32.tar.zst":
            verify_wasm_pack(directory / name, WASM_PACK_GUESTS.get(guest, guest), version)
        primary = f"{base}/{tag}/{name}"
        fallback = f"{mirror}/{tag}/{name}"
        if listed.get("urls", [])[:2] != [primary, fallback]:
            raise ValueError(f"{tag}/{name}: wrong GitHub or mirror address in signed manifest")
        expected_sums.append(f"{actual['sha256']}  {name}\n")
        assets.append({"name": name, "size": actual["size"], "browser_download_url": primary})
    if not assets:
        raise ValueError(f"{tag}: no signed assets")
    if file("SHA256SUMS").read_bytes() != "".join(expected_sums).encode("ascii"):
        raise ValueError(f"{tag}: SHA256SUMS does not match signed manifest")
    if NATIVE_TAG.fullmatch(tag) or RUSTLIB_TAG.fullmatch(tag):
        expected = build(tag, directory, None, require_all=tag.startswith("toolchain-rustlib-screenfx-v"),
                         github_base=base, mirror_base=mirror, signed=True)
        if expected != manifest:
            raise ValueError(f"{tag}: signed manifest does not match its host artifacts or notice")
    for name in ("manifest.json", "manifest.json.sig", "SHA256SUMS"):
        assets.append({"name": name, "size": file(name).stat().st_size,
                       "browser_download_url": f"{mirror}/{tag}/{name}"})
    return {"tag_name": tag, "draft": False, "prerelease": "-" in version,
            "assets": assets}


def mirror_index(argv):
    parser = argparse.ArgumentParser(prog="release_manifest.py mirror-index")
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--public-key", required=True, type=Path)
    parser.add_argument("--mirror-base", required=True)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("tags", nargs="+")
    args = parser.parse_args(argv)
    try:
        mirror = args.mirror_base.rstrip("/")
        url = urlsplit(mirror)
        if (url.scheme != "https" or not url.hostname or url.username is not None
            or url.query or url.fragment or any(c.isspace() or ord(c) < 32 for c in mirror)):
            raise ValueError("the mirror must be an HTTPS base URL without credentials, query or fragment")
        key = subprocess.run(["openssl", "pkey", "-pubin", "-in", args.public_key, "-outform", "DER"],
                             capture_output=True, check=True).stdout
        if len(key) != 44 or not key.startswith(bytes.fromhex("302a300506032b6570032100")):
            raise ValueError("the mirror public key must be Ed25519")
        if len(set(args.tags)) != len(args.tags):
            raise ValueError("duplicate release tag")
        releases = [mirror_release(args.root, tag, args.public_key, mirror) for tag in sorted(args.tags)]
        with args.output.open("x", encoding="utf-8") as output:
            output.write(json.dumps(releases, indent=2) + "\n")
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"mirror-index: {error}\n")
    return 0


def verify_wasi_command(argv):
    parser = argparse.ArgumentParser(prog="release_manifest.py verify-wasi")
    parser.add_argument("tag")
    parser.add_argument("directory", type=Path)
    args = parser.parse_args(argv)
    out = args.directory
    try:
        if parse_tag(args.tag)[0] != "cli-wasi":
            raise ValueError("expected a WASI CLI release tag")
        names = {CLI_WASI, CLI_NOTICE, "manifest.json", "manifest.json.sig", "SHA256SUMS"}
        paths = list(out.iterdir())
        if (out.is_symlink() or {p.name for p in paths} != names
                or any(p.is_symlink() or not p.is_file() for p in paths)):
            raise ValueError("wrong WASI CLI release file set")
        abi = abi_version((Path(__file__).resolve().parents[2] / "runtime/core/include/relift/abi_core.h").read_text())
        base = f"https://github.com/{os.environ['GITHUB_REPOSITORY']}/releases/download"
        manifest = build(args.tag, out, abi, github_base=base, mirror_base=os.environ["MIRROR_BASE"], signed=True)
        for name, data in metadata(manifest).items():
            if (out / name).read_bytes() != data:
                raise ValueError(f"{name} does not match the WASI CLI release")
        verify_signature(out / "manifest.json", out / "manifest.json.sig", os.environ["MANIFEST_PUBLIC_KEY_HEX"])
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"verify-wasi: {error}\n")
    return 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv and argv[0] == "pack-profdata":
        parser = argparse.ArgumentParser(prog="release_manifest.py pack-profdata")
        parser.add_argument("archive", type=Path)
        parser.add_argument("directory", type=Path)
        args = parser.parse_args(argv[1:])
        try:
            pack_profdata(args.archive, args.directory)
        except (OSError, ValueError, tarfile.TarError) as error:
            parser.exit(1, f"pack-profdata: {error}\n")
        return 0
    if argv and argv[0] == "verify-wasi":
        return verify_wasi_command(argv[1:])
    if argv and argv[0] == "verify-runtime":
        return verify_runtime_command(argv[1:])
    if argv and argv[0] == "mirror-index":
        return mirror_index(argv[1:])
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", required=True)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--abi-header")
    ap.add_argument("--target", action="append", default=[])
    ap.add_argument("--require-all-hosts", action="store_true")
    ap.add_argument("--github-base")
    ap.add_argument("--mirror-base")
    ap.add_argument("--llvm-version")
    ap.add_argument("--llvm-revision", type=int)
    ap.add_argument("--appimage-upstream")
    a = ap.parse_args(argv)
    component = parse_tag(a.tag)[0]
    toolchain = TOOLCHAIN_TAG.fullmatch(a.tag) is not None
    if component in ("cli", "cli-wasi", "runtime") and a.abi_header is None:
        ap.error("--abi-header is required for a cli or runtime release")
    if toolchain and (a.llvm_version is None or a.llvm_revision is None):
        ap.error("--llvm-version and --llvm-revision are required for the toolchain")
    if not toolchain and (a.llvm_version is not None or a.llvm_revision is not None):
        ap.error("LLVM metadata belongs to the toolchain only")
    abi = abi_version(Path(a.abi_header).read_text()) if a.abi_header else None
    if (component == "appimage-runtime") != bool(a.appimage_upstream):
        ap.error("--appimage-upstream is required for AppImage releases only")
    upstream = (a.llvm_version, a.llvm_revision) if toolchain else a.appimage_upstream
    m = build(a.tag, a.dir, abi, a.target, a.require_all_hosts, a.github_base, a.mirror_base,
              upstream=upstream)
    out = Path(a.dir)
    for name, data in metadata(m).items():
        (out / name).write_bytes(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
