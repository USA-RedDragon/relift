"""Fail a launcher release before packages are built if its baseline is absent."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit

PRIMARY = "https://github.com/USA-RedDragon/relift/releases/download"
BASELINE = (
    "toolchain-appimage-runtime-v0.0.0", "cli-v0.0.0", "toolchain-llvm-wasm-v0.0.0",
    *(f"runtime-{guest}-v0.0.0" for guest in (
        "gb", "gba", "gc", "linux", "macos", "n64", "nds", "sms", "switch", "windows")),
)
OPTIONAL_KITS = ("supervision",)


def check(mirror, tags, fetch, verify, optional_kits=()):
    mirror = mirror.rstrip("/")
    address = urlsplit(mirror)
    if (address.scheme != "https" or not address.hostname or address.username is not None
        or address.query or address.fragment or any(c.isspace() or ord(c) < 32 for c in mirror)):
        raise ValueError("MIRROR_BASE must be a public HTTPS base URL")
    index = fetch(f"{mirror}/index.json")
    signature = fetch(f"{mirror}/index.json.sig")
    try:
        verify(index, signature)
    except ValueError as error:
        raise ValueError("invalid root index signature; verify the root index bundle") from error
    rows = json.loads(index)
    selected = list(tags)
    for guest in optional_kits:
        prefix = f"runtime-{guest}-v"
        versions = []
        for row in rows:
            tag = row["tag_name"]
            if not tag.startswith(prefix) or row["draft"] is not False or row["prerelease"] is not False:
                continue
            version = tag[len(prefix):]
            if re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", version):
                versions.append((tuple(map(int, version.split("."))), tag))
        if versions:
            selected.append(max(versions)[1])
        else:
            print(f"No stable runtime-{guest} kit in the signed mirror index; continuing without it.", file=sys.stderr)
    for tag in selected:
        matches = [row for row in rows if row["tag_name"] == tag]
        if len(matches) != 1 or matches[0]["draft"] is not False or matches[0]["prerelease"] is not False:
            raise ValueError(f"mirror must index the public stable {tag} release exactly once")
        release = matches[0]
        verified = []
        for name in ("manifest.json", "manifest.json.sig"):
            remote = f"{mirror}/{tag}/{name}"
            metadata = [asset for asset in release["assets"] if asset["name"] == name]
            if len(metadata) != 1 or metadata[0]["browser_download_url"] != remote:
                raise ValueError(f"mirror index does not point to its canonical {tag}/{name}")
            primary = fetch(f"{PRIMARY}/{tag}/{name}")
            if primary != fetch(remote) or metadata[0]["size"] != len(primary):
                raise ValueError(f"mirror {tag}/{name} differs from GitHub")
            verified.append(primary)
        verify(*verified)
        manifest = json.loads(verified[0])
        if manifest["tag"] != tag:
            raise ValueError(f"signed manifest does not describe {tag}")
        # Discovery matches payload rows against the signed primary, not the
        # mirror URL used for metadata. A broken row rejects the whole catalog.
        payloads = manifest["assets"] + manifest.get("sidecars", [])
        if not manifest["assets"] or len({item["name"] for item in payloads}) != len(payloads):
            raise ValueError(f"signed manifest has missing or duplicate assets: {tag}")
        for item in payloads:
            name = item["name"]
            primary = f"{PRIMARY}/{tag}/{name}"
            fallback = f"{mirror}/{tag}/{name}"
            indexed = [asset for asset in release["assets"] if asset["name"] == name]
            if (len(indexed) != 1 or indexed[0]["browser_download_url"] != primary
                    or indexed[0]["size"] != item["size"] or item["size"] <= 0
                    or item.get("urls", [])[:2] != [primary, fallback]):
                raise ValueError(f"mirror payload does not match signed addresses and size: {tag}/{name}")
    return len(selected)


def download(url):
    result = subprocess.run([
        "curl", "--disable", "--fail", "--silent", "--show-error", "--location",
        "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "8",
        "--max-time", "12", "--max-filesize", "4194304", url,
    ], capture_output=True)
    if result.returncode:
        raise ValueError(f"release metadata is not anonymously available: {url}")
    return result.stdout


def main():
    mirror, public_key = os.environ.get("MIRROR_BASE", ""), os.environ.get("MANIFEST_PUBLIC_KEY_HEX", "")
    if not re.fullmatch(r"[0-9A-Fa-f]{64}", public_key):
        print("MANIFEST_PUBLIC_KEY_HEX must be the raw Ed25519 public key in hex", file=sys.stderr)
        return 1
    try:
        with tempfile.TemporaryDirectory(dir=os.environ.get("RUNNER_TEMP")) as temporary:
            work = Path(temporary)
            key, notice, sig = (work / name for name in ("public.der", "manifest.json", "manifest.json.sig"))
            key.write_bytes(bytes.fromhex("302a300506032b6570032100" + public_key))

            def verify(body, signature):
                notice.write_bytes(body)
                sig.write_bytes(signature)
                if len(signature) != 64 or subprocess.run([
                    "openssl", "pkeyutl", "-verify", "-pubin", "-keyform", "DER",
                    "-inkey", key, "-rawin", "-in", notice, "-sigfile", sig,
                ], capture_output=True).returncode:
                    raise ValueError("component manifest signature does not verify")

            count = check(mirror, BASELINE, download, verify, OPTIONAL_KITS)
    except (OSError, TypeError, ValueError, KeyError) as error:
        print(f"launcher release blocked: {error}", file=sys.stderr)
        return 1
    print(f"verified {count} public component releases and matching mirror metadata")
    return 0


if __name__ == "__main__":
    sys.exit(main())
