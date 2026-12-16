#!/usr/bin/env python3
"""Extract one SDK from a local Xcode distribution, without running or installing it."""

import argparse
from collections import deque
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
import lzma
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zlib

MIB = 1 << 20


def exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise ValueError("truncated archive")
    return data


def xar_content(source):
    magic, header, version, packed, size, _ = struct.unpack(">4sHHQQI", exact(source, 28))
    if magic != b"xar!" or header < 28 or version != 1 or max(size, packed) > 8 * MIB:
        raise ValueError("invalid XIP header")
    source.seek(header)
    decoder = zlib.decompressobj()
    xml = decoder.decompress(exact(source, packed), size + 1)
    if len(xml) != size or not decoder.eof:
        raise ValueError("invalid XIP table of contents")
    content = ET.fromstring(xml).find("./toc/file[name='Content']/data")
    if content is None:
        raise ValueError("missing XIP Content")
    offset = int(content.findtext("offset", ""))
    length = int(content.findtext("length", ""))
    start = header + packed + offset
    if offset < 0 or length < 12 or start + length > os.fstat(source.fileno()).st_size:
        raise ValueError("invalid XIP Content range")
    source.seek(start)
    return length, content.find("archived-checksum")


def unpack_chunk(data, size):
    if len(data) == size:
        return data
    decoder = lzma.LZMADecompressor(format=lzma.FORMAT_XZ, memlimit=128 * MIB)
    raw = decoder.decompress(data, max_length=size + 1)
    if not decoder.eof or decoder.unused_data or len(raw) != size:
        raise ValueError("invalid PBZX chunk")
    return raw


def pbzx(source):
    """Keep only a bounded window of independent XZ streams in flight."""
    length, checksum = xar_content(source)
    end = source.tell() + length
    header = exact(source, 12)
    magic, limit = struct.unpack(">4sQ", header)
    if magic != b"pbzx" or not 0 < limit <= 16 * MIB:
        raise ValueError("unsupported XIP payload")
    if checksum is None or checksum.get("style") not in ("sha1", "sha256", "sha512"):
        raise ValueError("missing or unsupported XIP checksum")
    digest = hashlib.new(checksum.get("style"), header)
    pending = deque()
    workers = min(8, os.cpu_count() or 1)
    with ThreadPoolExecutor(workers) as pool:
        while source.tell() < end:
            header = exact(source, 16)
            size, packed = struct.unpack(">QQ", header)
            if not 0 < size <= limit or not 0 < packed <= min(limit, end - source.tell()):
                raise ValueError("invalid PBZX lengths")
            data = exact(source, packed)
            digest.update(header)
            digest.update(data)
            pending.append(pool.submit(unpack_chunk, data, size))
            if len(pending) >= workers:
                yield pending.popleft().result()
        for future in pending:
            yield future.result()
    if digest.hexdigest() != checksum.text:
        raise ValueError("XIP Content checksum mismatch")


class ChunkReader(io.RawIOBase):
    def __init__(self, chunks):
        self.chunks = chunks
        self.rest = memoryview(b"")

    def readable(self):
        return True

    def readinto(self, buffer):
        if not self.rest:
            self.rest = memoryview(next(self.chunks, b""))
        count = min(len(buffer), len(self.rest))
        buffer[:count] = self.rest[:count]
        self.rest = self.rest[count:]
        return count


def consume(stream, size, out=None):
    while size:
        data = exact(stream, min(size, MIB))
        if out is not None:
            out.write(data)
        size -= len(data)


def cpio(stream, shared):
    """Xcode uses portable ASCII (odc) cpio without record alignment."""
    offsets = {}
    while True:
        header = exact(stream, 76)
        if header[:6] != b"070707":
            raise ValueError("invalid XIP cpio header")
        mode = int(header[18:24], 8)
        namesize = int(header[59:65], 8)
        size = int(header[65:], 8)
        if not 1 <= namesize <= 4096 or size < 0:
            raise ValueError("invalid cpio lengths")
        name = exact(stream, namesize)
        if not name.endswith(b"\0"):
            raise ValueError("unterminated cpio path")
        if name == b"TRAILER!!!\0":
            while stream.read(MIB):
                pass
            return
        body = stream
        if stat.S_ISREG(mode) and int(header[36:42], 8) > 1:
            # Xcode deduplicates across SDKs. Later members of a (device,
            # inode) group contain NULLcanary padding, not the file bytes.
            key = header[6:18]
            if key in offsets:
                offset, original = offsets[key]
                if size != original:
                    raise ValueError("inconsistent XIP hard link length")
                consume(stream, size)
            else:
                offset = shared.seek(0, io.SEEK_END)
                offsets[key] = offset, size
                consume(stream, size, shared)
            shared.seek(offset)
            body = shared
        yield name[:-1].decode(), mode, size, body


def link_target(stream, size, relative):
    if not 0 < size <= 4096:
        raise ValueError("invalid symlink length")
    target = exact(stream, size).decode()
    # Only leading '..' can be checked without following another archive link.
    parts = target.split("/")
    up = 0
    while up < len(parts) and parts[up] == "..":
        up += 1
    if (
        up > relative.count("/")
        or ".." in parts[up:]
        or target.startswith("/")
        or re.search(r"[:\\\0]", target)
    ):
        raise ValueError(f"unsafe SDK symlink: {relative!r} -> {target!r}")
    return target


def extract_tree(records, platform, dest):
    pattern = re.compile(
        rf"(?:^|/)Contents/Developer/Platforms/{platform}\.platform/Developer/SDKs/"
        rf"{platform}(?:[0-9.]+)?\.sdk/"
    )
    root = None
    links = []
    for name, mode, size, stream in records:
        match = pattern.search(name)
        if not match:
            consume(stream, size)
            continue
        prefix, relative = name[: match.end()], name[match.end() :]
        if root is not None and root != prefix:
            raise ValueError(f"multiple {platform} SDKs in archive")
        root = prefix
        parts = name.removeprefix("./").split("/")
        if (
            any(part in ("", ".", "..") for part in parts)
            or "\\" in name
            or "\0" in name
            or (os.name == "nt" and ":" in name)
        ):
            raise ValueError(f"unsafe SDK path: {name!r}")
        path = dest / relative
        if stat.S_ISDIR(mode) and not size:
            path.mkdir(parents=True, exist_ok=True)
        elif stat.S_ISLNK(mode):
            path.parent.mkdir(parents=True, exist_ok=True)
            links.append((path, link_target(stream, size, relative)))
        elif stat.S_ISREG(mode):
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as out:
                consume(stream, size, out)
        else:
            raise ValueError(f"unsupported SDK entry: {relative!r}")
    if root is None:
        raise ValueError(f"no {platform} SDK in archive")
    # Every parent is already a real directory. No archive write follows a link.
    for path, target in links:
        path.symlink_to(target)


def dmg_records(listing):
    """7-Zip lists HFS+ symlinks as ordinary data with mode 'l'."""
    modes = {"d": stat.S_IFDIR, "-": stat.S_IFREG, "l": stat.S_IFLNK}
    fields = {}
    for line in listing:
        if line.strip():
            key, sep, value = line.rstrip("\r\n").partition(" = ")
            if not sep or key in fields:
                raise ValueError("invalid DMG listing")
            fields[key] = value
        elif fields:
            name = fields.get("Path")
            mode = modes.get(fields.get("Mode", "")[:1])
            size = int(fields.get("Size") or 0)
            if not name or not mode or size < 0:
                raise ValueError("unsupported DMG entry")
            yield name, mode, size
            fields.clear()
    if fields:
        raise ValueError("incomplete DMG listing")


def extract_dmg(source, platform, dest):
    tool = shutil.which("7zz") or shutil.which("7z")
    if not tool:
        raise ValueError("DMG extraction requires local 7-Zip (7zz or 7z)")
    # Use identical selection for the listing and byte stream. Never allow the
    # decoder to create paths, follow archive symlinks, or prompt for input.
    args = ["-t*.Dmg", "-r", "-sns-", "-sccUTF-8", "--", source.absolute(), f"{platform}*.sdk"]
    with subprocess.Popen(
        [tool, "l", "-ba", "-slt", *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, encoding="utf-8"
    ) as listing:
        records = list(dmg_records(listing.stdout))
        if listing.wait():
            raise ValueError("7-Zip could not list the DMG")
    with subprocess.Popen(
        [tool, "x", "-so", *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE
    ) as data:
        extract_tree(((*record, data.stdout) for record in records), platform, dest)
        if data.stdout.read(1) or data.wait():
            raise ValueError("7-Zip could not decode the DMG")


def extract(source, platform, dest):
    dest.mkdir(mode=0o700, parents=True)
    try:
        if source.suffix.lower() == ".dmg":
            extract_dmg(source, platform, dest)
        elif source.suffix.lower() == ".xip":
            with source.open("rb") as archive, io.BufferedReader(ChunkReader(pbzx(archive)), MIB) as stream:
                with tempfile.TemporaryFile(dir=dest.parent) as shared:
                    extract_tree(cpio(stream, shared), platform, dest)
        else:
            raise ValueError("expected an Xcode .xip or .dmg")
    except BaseException:
        shutil.rmtree(dest)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("platform", choices=("MacOSX", "iPhoneOS", "iPhoneSimulator"))
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    try:
        extract(args.source, args.platform, args.destination)
    except (OSError, ValueError, ET.ParseError, zlib.error, lzma.LZMAError) as error:
        parser.exit(1, f"SDK extraction failed: {error}\n")


if __name__ == "__main__":
    main()