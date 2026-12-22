"""Stage the root mirror index from published component releases."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
from urllib.parse import urlsplit

import release_manifest

REPO = "USA-RedDragon/relift"
API = f"https://api.github.com/repos/{REPO}/releases/tags"
PRIMARY = f"https://github.com/{REPO}/releases/download"
METADATA = {"manifest.json", "manifest.json.sig", "SHA256SUMS"}
EXTRAS = Path(__file__).with_name("release-extras.sh")
DER_PREFIX = "302a300506032b6570032100"
INDEX = "index.json"
SIGNATURE = "index.json.sig"
CHECKSUM = "index.json.sha256"
DOCUMENT_LIMIT = 4 * 1024**2


def mirror_url(base):
    base = base.rstrip("/")
    url = urlsplit(base)
    if (url.scheme != "https" or not url.hostname or url.username is not None
            or "?" in base or "#" in base or "\\" in base
            or any(c.isspace() or ord(c) < 32 for c in base)):
        raise ValueError("MIRROR_BASE must be a public HTTPS base without credentials, query or fragment")
    return base


def public_der(pin):
    if not re.fullmatch(r"[0-9a-fA-F]{64}", pin):
        raise ValueError("MANIFEST_PUBLIC_KEY_HEX must be the raw Ed25519 public key in hex")
    return bytes.fromhex(DER_PREFIX + pin)


def fetch(url, destination, limit):
    subprocess.run([
        "curl", "--disable", "--fail", "--silent", "--show-error", "--location",
        "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "10",
        "--max-time", "180", "--max-filesize", str(limit), "--output", destination, url,
    ], check=True)


def readback(directory, tag, mirror):
    subprocess.run(["bash", EXTRAS, "readback", directory, tag], check=True,
                   env={**os.environ, "MIRROR_BASE": mirror})


def stage_release(work, tag, prerelease, public_key, mirror):
    metadata = work / "github.json"
    fetch(f"{API}/{tag}", metadata, DOCUMENT_LIMIT)
    release = json.loads(metadata.read_bytes())
    if (release["tag_name"] != tag or release["draft"] is not False
            or release["prerelease"] is not prerelease or not release.get("published_at")):
        raise ValueError(f"{tag}: expected a matching public release on GitHub")
    sizes = {}
    for asset in release["assets"]:
        name, size = asset["name"], asset["size"]
        if (not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", name) or name in sizes
                or type(size) is not int or size <= 0 or asset["state"] != "uploaded"
                or asset["browser_download_url"] != f"{PRIMARY}/{tag}/{name}"):
            raise ValueError(f"{tag}: invalid GitHub asset {name!r}")
        sizes[name] = size
    if not METADATA <= sizes.keys():
        raise ValueError(f"{tag}: missing signed release metadata on GitHub")

    directory = work / tag
    directory.mkdir()
    for name, size in sizes.items():
        file = directory / name
        fetch(f"{PRIMARY}/{tag}/{name}", file, size)
        if file.stat().st_size != size:
            raise ValueError(f"{tag}/{name}: downloaded size differs from GitHub release")
    row = release_manifest.mirror_release(work, tag, public_key, mirror)
    if sizes != {asset["name"]: asset["size"] for asset in row["assets"]}:
        raise ValueError(f"{tag}: GitHub attachments differ from signed release and metadata")
    readback(directory, tag, mirror)
    return row


def stage(bundle, tags, public_key, mirror):
    mirror = mirror_url(mirror)
    if not tags or len(set(tags)) != len(tags):
        raise ValueError("provide a nonempty list of distinct release tags")
    if any(re.search(r"[^A-Za-z0-9.-]", tag) for tag in tags):
        raise ValueError("invalid characters in release tag")
    releases = []
    for tag in sorted(tags):
        component, _, version = release_manifest.parse_tag(tag)
        if component not in {"cli", "runtime", "toolchain", "appimage-runtime"}:
            raise ValueError(f"{tag}: not a native discovery component")
        releases.append((tag, "-" in version))
    rows = []
    for tag, prerelease in releases:
        with tempfile.TemporaryDirectory() as scratch:
            rows.append(stage_release(Path(scratch), tag, prerelease, public_key, mirror))
    document = (json.dumps(rows, indent=2) + "\n").encode("ascii")
    if len(document) > DOCUMENT_LIMIT:
        raise ValueError("index exceeds the discovery metadata size limit")
    bundle.mkdir(mode=0o700)
    (bundle / INDEX).write_bytes(document)


def require_members(bundle, names):
    if bundle.is_symlink() or not bundle.is_dir() or {p.name for p in bundle.iterdir()} != names:
        raise ValueError(f"bundle must contain exactly {', '.join(sorted(names))}")
    for name in names:
        file = bundle / name
        if file.is_symlink() or not file.is_file():
            raise ValueError(f"{name} must be a regular file")


def checksums(bundle):
    lines = []
    for name in (INDEX, SIGNATURE):
        with (bundle / name).open("rb") as file:
            digest = hashlib.file_digest(file, "sha256").hexdigest()
        lines.append(f"{digest}  {name}\n")
    return "".join(lines).encode("ascii")


def verify_index(bundle, pin):
    index = bundle / INDEX
    if index.stat().st_size > DOCUMENT_LIMIT:
        raise ValueError("index exceeds the discovery metadata size limit")
    release_manifest.verify_signature(index, bundle / SIGNATURE, pin)
    rows = json.loads(index.read_bytes())
    if not isinstance(rows, list) or not rows or any(
        not isinstance(row, dict) or not {"tag_name", "draft", "prerelease", "assets"} <= row.keys()
        for row in rows
    ):
        raise ValueError("signed index must be a nonempty release array")


def seal(bundle, pin):
    require_members(bundle, {INDEX, SIGNATURE})
    verify_index(bundle, pin)
    with (bundle / CHECKSUM).open("xb") as file:
        file.write(checksums(bundle))


def verify(bundle, pin):
    require_members(bundle, {INDEX, SIGNATURE, CHECKSUM})
    verify_index(bundle, pin)
    expected = checksums(bundle)
    with (bundle / CHECKSUM).open("rb") as file:
        if file.read(len(expected) + 1) != expected:
            raise ValueError("index checksum file does not match the index and its signature")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("stage", "seal", "verify"))
    parser.add_argument("bundle", type=Path)
    parser.add_argument("--mirror-base")
    args = parser.parse_args()
    try:
        if args.mirror_base is not None:
            mirror_url(args.mirror_base)
        pin = os.environ["MANIFEST_PUBLIC_KEY_HEX"]
        if args.mode == "stage":
            with tempfile.TemporaryDirectory() as scratch:
                public_key = Path(scratch) / "public.pem"
                subprocess.run(["openssl", "pkey", "-pubin", "-inform", "DER", "-out", public_key],
                               input=public_der(pin), check=True)
                stage(args.bundle, os.environ["RELEASE_TAGS"].split(), public_key, os.environ["MIRROR_BASE"])
        elif args.mode == "seal":
            seal(args.bundle, pin)
        else:
            verify(args.bundle, pin)
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"mirror index: {error}\n")


if __name__ == "__main__":
    main()
