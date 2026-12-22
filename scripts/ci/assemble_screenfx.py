import os
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from release_manifest import SCREENFX_TARGETS, build, metadata, verify_signature


def assemble(tag, source, destination, github, mirror, public_key=None):
    hosts = {f"screenfx-{host}" for host in SCREENFX_TARGETS}
    if {path.name for path in source.iterdir()} != hosts:
        raise ValueError("incomplete ScreenFX build matrix")
    destination.mkdir()
    notice = "rustlib-screenfx-LICENSE.txt"
    for host in SCREENFX_TARGETS:
        directory = source / f"screenfx-{host}"
        asset = f"toolchain-rustlib-screenfx-{host}.tar.zst"
        expected = {asset, notice, "manifest.json", "SHA256SUMS"}
        if public_key:
            expected.add("manifest.json.sig")
        if directory.is_symlink() or {p.name for p in directory.iterdir()} != expected or any(
            p.is_symlink() or not p.is_file() for p in directory.iterdir()
        ):
            raise ValueError(f"unexpected files for ScreenFX host {host}")
        if public_key:
            verify_signature(directory / "manifest.json", directory / "manifest.json.sig", public_key)
        manifest = build(tag, directory, None, github_base=github, mirror_base=mirror, signed=bool(public_key))
        for name, data in metadata(manifest).items():
            if (directory / name).read_bytes() != data:
                raise ValueError(f"{host}/{name} does not match its archive and notice")
        shutil.copyfile(directory / asset, destination / asset)
        path = destination / notice
        if path.exists() and path.read_bytes() != (directory / notice).read_bytes():
            raise ValueError(f"{host}: inconsistent ScreenFX notices")
        shutil.copyfile(directory / notice, path)
    manifest = build(tag, destination, None, require_all=True, github_base=github, mirror_base=mirror)
    for name, data in metadata(manifest).items():
        (destination / name).write_bytes(data)


if __name__ == "__main__":
    tag, source, destination = sys.argv[1:]
    assemble(tag, Path(source), Path(destination),
             f"https://github.com/{os.environ['GITHUB_REPOSITORY']}/releases/download", os.environ["MIRROR_BASE"],
             os.environ["MANIFEST_PUBLIC_KEY_HEX"] if os.environ["GITHUB_EVENT_NAME"] == "push" else None)
