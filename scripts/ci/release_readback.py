import argparse
import hashlib
import os
import re
import subprocess
import sys
from pathlib import Path
from urllib.parse import quote, urlsplit
from uuid import uuid4


def regular_files(path):
    if path.is_symlink():
        raise ValueError(f"mirror source is a symlink: {path}")
    if path.is_file():
        return [(path.name, path)]
    if not path.is_dir():
        raise ValueError(f"mirror source does not exist: {path}")
    files = []
    for member in sorted(path.rglob("*")):
        if member.is_symlink() or not (member.is_file() or member.is_dir()):
            raise ValueError(f"mirror source is not a regular file or directory: {member}")
        if member.is_file():
            files.append((member.relative_to(path).as_posix(), member))
    if not files:
        raise ValueError(f"mirror source is empty: {path}")
    return files


def public_base(base):
    url = urlsplit(base)
    if (url.scheme != "https" or not url.hostname or url.username is not None
            or url.query or url.fragment or re.search(r"[\s\\?#\x00-\x1f\x7f]", base)):
        raise ValueError("MIRROR_BASE must be an HTTPS base URL without credentials, query or fragment")
    return base.rstrip("/")


def readback(base, prefix, source, validate):
    base = public_base(base)
    if prefix and not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9.-]*", prefix):
        raise ValueError("invalid mirror prefix")
    files = regular_files(source)
    if validate:
        return
    root = f"{base}/{prefix}" if prefix else base
    nonce = uuid4().hex
    for name, path in files:
        url = f"{root}/{quote(name)}?relift-readback={nonce}"
        cmd = ["curl", "--disable", "--fail", "--silent", "--show-error", "--globoff",
               "--proto", "=https", "--location", "--max-redirs", "0", "--connect-timeout", "15",
               "--max-time", "180", "--max-filesize", str(path.stat().st_size),
               "--header", "Cache-Control: no-cache", "--header", "Accept-Encoding: identity", "--", url]
        with path.open("rb") as local:
            expected = hashlib.file_digest(local, "sha256").digest()
        with subprocess.Popen(cmd, stdout=subprocess.PIPE) as download:
            actual = hashlib.file_digest(download.stdout, "sha256").digest()
            if download.wait() or actual != expected:
                raise ValueError(f"mirror byte readback failed: {name}")
    print(f"mirror byte readback verified: {prefix or '/'} ({len(files)} files)")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--validate", action="store_true")
    parser.add_argument("source", type=Path)
    parser.add_argument("prefix", nargs="?", default="")
    args = parser.parse_args()
    try:
        readback(os.environ.get("MIRROR_BASE", ""), args.prefix, args.source, args.validate)
    except (OSError, ValueError) as exc:
        sys.exit(str(exc))


if __name__ == "__main__":
    main()
