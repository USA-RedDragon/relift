import argparse
from dataclasses import asdict, dataclass
import hashlib
import json
import os
from pathlib import Path
import stat
import xml.etree.ElementTree as ET


HOST = "linux-x86_64"
GOOGLE_BASE = "https://dl.google.com/android/repository/"
GOOGLE_METADATA = GOOGLE_BASE + "repository2-3.xml"
GOOGLE_LICENSE = "android-sdk-license"
GOOGLE_TERMS = "https://developer.android.com/studio/terms"
GOOGLE_LICENSE_SHA256 = "1f8729233617b193fd619213792ae16a41b95d2bbbf525dfe66998252ba68b16"
JDK_TAG = "jdk-21.0.10+7"
JDK_REPO = "adoptium/temurin21-binaries"
JDK_METADATA = f"https://api.github.com/repos/{JDK_REPO}/releases/tags/jdk-21.0.10%2B7"
JDK_BASE = f"https://github.com/{JDK_REPO}/releases/download/jdk-21.0.10%2B7/"


@dataclass(frozen=True)
class Archive:
    key: str
    package: str
    revision: str
    url: str
    size: int
    sha1: str | None
    sha256: str | None
    publisher_metadata: str


ARCHIVES = (
    Archive("cmdline-tools", "cmdline-tools;20.0", "20.0",
            GOOGLE_BASE + "commandlinetools-linux-14742923_latest.zip", 172789259,
            "48833c34b761c10cb20bcd16582129395d121b27", None, GOOGLE_METADATA),
    Archive("ndk", "ndk;28.2.13676358", "28.2.13676358",
            GOOGLE_BASE + "android-ndk-r28c-linux.zip", 722261334,
            "a7b54a5de87fecd125a17d54f73c446199e72a64", None, GOOGLE_METADATA),
    Archive("build-tools", "build-tools;36.0.0", "36.0.0",
            GOOGLE_BASE + "build-tools_r36_linux.zip", 63737259,
            "b0b6376977657e8ad9b969bacf4093601da2c6fb", None, GOOGLE_METADATA),
    Archive("platform", "platforms;android-36", "2",
            GOOGLE_BASE + "platform-36_r02.zip", 65878410,
            "2c1a80dd4d9f7d0e6dd336ec603d9b5c55a6f576", None, GOOGLE_METADATA),
    Archive("jdk", "temurin-jdk;21.0.10+7", "21.0.10+7",
            JDK_BASE + "OpenJDK21U-jdk_x64_linux_hotspot_21.0.10_7.tar.gz", 207216881,
            None, "ea3b9bd464d6dd253e9a7accf59f7ccd2a36e4aa69640b7251e3370caef896a4",
            JDK_METADATA),
)


def plan():
    google = [archive.package for archive in ARCHIVES if archive.publisher_metadata == GOOGLE_METADATA]
    return {
        "host": HOST,
        "download_ready": False,
        "consent": {
            "status": "user_review_and_acceptance_required",
            "license_id": GOOGLE_LICENSE,
            "terms_url": GOOGLE_TERMS,
            "license_text_sha256": GOOGLE_LICENSE_SHA256,
            "packages": google,
        },
        "missing_sha256": [archive.key for archive in ARCHIVES if archive.sha256 is None],
        "archives": [asdict(archive) for archive in ARCHIVES],
    }


def verify_local(archive, path):
    sha1 = hashlib.sha1() if archive.sha1 is not None else None
    sha256 = hashlib.sha256()
    with open(path, "rb", opener=lambda name, flags: os.open(name, flags | getattr(os, "O_NONBLOCK", 0))) as stream:
        details = os.fstat(stream.fileno())
        if not stat.S_ISREG(details.st_mode):
            raise ValueError(f"{archive.key}: archive must be a regular file")
        if details.st_size != archive.size:
            raise ValueError(f"{archive.key}: size mismatch (expected {archive.size} bytes, got {details.st_size})")
        remaining = archive.size
        while remaining:
            block = stream.read(min(remaining, 1024 * 1024))
            if not block:
                raise ValueError(f"{archive.key}: size mismatch while reading")
            remaining -= len(block)
            sha256.update(block)
            if sha1 is not None:
                sha1.update(block)
        if stream.read(1):
            raise ValueError(f"{archive.key}: size mismatch while reading")
    if sha1 is not None and sha1.hexdigest() != archive.sha1:
        raise ValueError(f"{archive.key}: publisher SHA-1 mismatch")
    digest = sha256.hexdigest()
    result = {"key": archive.key, "url": archive.url, "size": archive.size, "download_ready": False}
    if archive.sha256 is not None:
        if digest != archive.sha256:
            raise ValueError(f"{archive.key}: pinned SHA-256 mismatch")
        return dict(result, status="matches_pinned_sha256", sha256=digest)
    if sha1 is None:
        raise ValueError(f"{archive.key}: no pinned checksum")
    return dict(result, status="candidate_requires_independent_review", sha256_candidate=digest)


def exactly_one(items, label):
    if len(items) != 1:
        raise ValueError(f"expected one {label}, got {len(items)}")
    return items[0]


def audit_metadata(google_xml, jdk_json, license_sha256=GOOGLE_LICENSE_SHA256):
    root = ET.parse(google_xml).getroot()
    if root.tag != "{http://schemas.android.com/sdk/android/repo/repository2/03}sdk-repository":
        raise ValueError("expected Google repository2-3 XML")
    license_entry = exactly_one(root.findall(f"license[@id='{GOOGLE_LICENSE}']"), GOOGLE_LICENSE)
    if (license_entry.get("type") != "text" or len(license_entry)
            or hashlib.sha256((license_entry.text or "").encode("utf-8")).hexdigest() != license_sha256):
        raise ValueError("Google SDK license text mismatch")

    for pin in ARCHIVES:
        if pin.publisher_metadata != GOOGLE_METADATA:
            continue
        package = exactly_one(root.findall(f"remotePackage[@path='{pin.package}']"), pin.package)
        revision = exactly_one(package.findall("revision"), f"revision for {pin.key}")
        expected_revision = list(zip(("major", "minor", "micro"), pin.revision.split(".")))
        license_ref = exactly_one(package.findall("uses-license"), f"license ref for {pin.key}")
        channel = exactly_one(package.findall("channelRef"), f"channel ref for {pin.key}")
        if ([(field.tag, field.text) for field in revision] != expected_revision
                or license_ref.get("ref") != GOOGLE_LICENSE or channel.get("ref") != "channel-0"):
            raise ValueError(f"{pin.key}: revision, license or channel mismatch")
        expected_os = [] if pin.key == "platform" else ["linux"]
        selected = exactly_one([
            item for item in package.findall("archives/archive")
            if [os_node.text for os_node in item.findall("host-os")] == expected_os
        ], f"host archive for {pin.key}")
        if any(field.tag.startswith("host-") and field.tag != "host-os" for field in selected):
            raise ValueError(f"{pin.key}: unexpected host qualifier")
        complete = exactly_one(selected.findall("complete"), f"complete archive for {pin.key}")
        url = exactly_one(complete.findall("url"), f"archive URL for {pin.key}")
        size = exactly_one(complete.findall("size"), f"size for {pin.key}")
        checksum = exactly_one(complete.findall("checksum"), f"checksum for {pin.key}")
        if (url.text != pin.url.removeprefix(GOOGLE_BASE) or size.text != str(pin.size)
                or checksum.get("type") != "sha1" or checksum.text != pin.sha1):
            raise ValueError(f"{pin.key}: publisher archive metadata mismatch")

    jdk = next(pin for pin in ARCHIVES if pin.key == "jdk")
    release = json.loads(jdk_json.read_text(encoding="utf-8"))
    if (not isinstance(release, dict) or release.get("tag_name") != JDK_TAG
            or release.get("draft") is not False or release.get("prerelease") is not False
            or not isinstance(release.get("assets"), list)):
        raise ValueError("JDK release metadata mismatch")
    asset = exactly_one([
        item for item in release["assets"] if isinstance(item, dict) and item.get("name") == jdk.url.rsplit("/", 1)[1]
    ], "JDK archive asset")
    if (asset.get("state") != "uploaded" or asset.get("browser_download_url") != jdk.url
            or type(asset.get("size")) is not int or asset["size"] != jdk.size
            or asset.get("digest") != f"sha256:{jdk.sha256}"):
        raise ValueError("JDK archive metadata mismatch")
    return {"host": HOST, "matched_archives": [pin.key for pin in ARCHIVES], "download_ready": False}


def main():
    parser = argparse.ArgumentParser(description="Offline Android toolchain pin planning (no downloads or installs).")
    commands = parser.add_subparsers(dest="command", required=True)
    planning = commands.add_parser("plan", help="print pinned archives and pending user consent")
    planning.add_argument("--host", required=True, choices=(HOST,))
    by_key = {archive.key: archive for archive in ARCHIVES}
    verification = commands.add_parser("verify-local", help="check a local archive without extracting it")
    verification.add_argument("--host", required=True, choices=(HOST,))
    verification.add_argument("--key", required=True, choices=tuple(by_key))
    verification.add_argument("path", type=Path)
    audit = commands.add_parser("audit-metadata", help="compare local publisher snapshots to the fixed pins")
    audit.add_argument("--host", required=True, choices=(HOST,))
    audit.add_argument("--google-xml", required=True, type=Path)
    audit.add_argument("--jdk-json", required=True, type=Path)
    args = parser.parse_args()
    try:
        if args.command == "plan":
            result = plan()
        elif args.command == "verify-local":
            result = verify_local(by_key[args.key], args.path)
        else:
            result = audit_metadata(args.google_xml, args.jdk_json)
    except (OSError, ValueError, ET.ParseError) as error:
        parser.error(str(error))
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
