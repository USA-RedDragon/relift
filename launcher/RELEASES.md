# Launcher components

## Launcher releases and updates

The `launcher-vMAJOR.MINOR.PATCH` tag sets the launcher version. No manifest
edit is needed. The workflow verifies the tag signature and commit before
building. It signs the native package manifest and verifies the exact package
bytes and `SHA256SUMS` before scanning and attaching them to the draft. It
never makes the draft public. Publishing the draft on GitHub triggers a
separate job that downloads the public attachments, verifies the same signature
and checksums, scans the result, and reads every mirrored object back from R2.
The R2 job needs no signing key. For offline checks, run
`python3 -B launcher/test_release.py` and `python3 -B launcher/release.py "$TAG"`
with `TAG` set to the proposed launcher tag.
`workflow_dispatch` rehearses packaging without using production keys.
Before building from the signed launcher tag, CI verifies the signed mirror
index and checks that the `0.0.0` AppImage kit, CLI, LLVM toolchain and ten
runtime releases are publicly readable on GitHub and carry the same signed
manifests at their mirror addresses.
Keep those baseline releases indexed through the first launcher release. This
check does not create tags or replace a clean-host install and build rehearsal.

Linux, Windows and macOS each have x64 and arm64 packages. The Android APK
is arm64 only. The iOS job verifies that the arm64 executable links; it does
not provision, sign or distribute an iOS app. The experimental [PlayStation 4
host](../docs/guides/packaging.md#playstation-4-gamecube-host) is a GameCube
runtime library, not a launcher target. There is no PS4 package or update feed.

The launcher checks for newer
stable packages at startup and every six hours unless disabled in Settings.
Checking never installs anything. Downloads require consent and SHA-256
verification, then a separate choice of when to install. On Android the
system installer makes the final decision. Other desktop programs and
runtime components have their own versions and are not launcher updates.

### Android

From `launcher/`, set `ANDROID_HOME` and `ANDROID_NDK_HOME` (Linux x64,
SDK 36, build-tools 36.0.0 and NDK r27d or newer). Install the Rust target
`aarch64-linux-android`, then run `bash android/build.sh --release`.
`android/package.sh` takes the path to `librelift_launcher.so`, an unused
staging directory and the destination APK. Set `RELIFT_LAUNCHER_VERSION`
before building and `VERSION_CODE` from `release.version_code` before
packaging. Each minor and patch must fit three digits.

The package script requires `KEYSTORE`, `KEY_ALIAS` and `STORE_PASSWORD`.
For a disposable test use `LAUNCHER_DEBUG=1` and a test key: this installs
`dev.relift.launcher.test`, not the release app. For a signed tag the
workflow expects `ANDROID_KEYSTORE_BASE64`, `ANDROID_KEY_ALIAS` and
`ANDROID_KEYSTORE_PASSWORD` from the repository. Never commit a key.
The APK and its update must have the same package ID and signing certificate.
The installer gets read access to the verified APK only, not the cache or
other projects. No install permission is granted by the app.

## Linux launcher

The launcher package is a type 2 AppImage only. Build the native binary with
`cargo build --locked --release --manifest-path launcher/Cargo.toml`. From the
repository root, with Python 3, ImageMagick, GNU coreutils and appimagetool
installed:

```sh
launcher/appimage.sh "${CARGO_TARGET_DIR:-launcher/target}/release/relift-launcher" \
  "${XDG_CACHE_HOME:-$HOME/.cache}/relift/sdk/appimage-runtime/toolchain-appimage-runtime-v0.0.0/$(uname -m)" \
  relift-launcher.AppImage
```

The script verifies the CLI's pinned runtime before packing and never fetches
one. Pass the file directly if it is cached elsewhere, or obtain it from the
[runtime release](https://github.com/USA-RedDragon/relift/releases/tag/toolchain-appimage-runtime-v0.0.0).
To fetch and verify it from the configured `MIRROR_BASE` or GitHub, run
`python3 -IB scripts/ci/appimage_runtime_files.py --fetch-runtime "$(uname -m)" <destination>`.
Use a new output path. This packages the launcher, not the CLI or components. The packaging script
writes `<output>.NOTICES.txt` beside the AppImage and embeds the same full
runtime notice next to `AppRun` and in `usr/share/licenses/relift-launcher/`.

For release builds, Linux downloads only the matching relift-built stub from
the runtime release. `appimage-runtime.yaml` stages both architectures and
the corresponding source and link inputs; manual dispatch rehearses without
publishing. Publish the authorized, signed `toolchain-appimage-runtime-v0.0.0`
tag before a launcher or CLI release that uses this stub. Both release jobs
require the GitHub source offer to be publicly accessible; the optional R2
copy is not a substitute. Keep those sources and the offer available for at
least three years after distribution.
The license/relink assets are not installable launcher components.

Run the AppImage, open App settings (gear or F2) and choose **Install launcher**.
Edit the absolute folder path to override `~/Applications`. Installation needs
hard links within each destination filesystem and refuses existing files. The
menu entry and icon live in `$XDG_DATA_HOME` (default `~/.local/share`).
**Uninstall launcher** asks for confirmation and checks the installation receipt
before removing the copy, entry and icon. It leaves the original download,
projects, preferences and components alone. The action is absent in loose builds.

## Controller checks

Use `--pad xbox`, `--pad playstation` or `--pad nintendo` for initial focus and
button hints. Debug builds also accept `--pad xbox:stdin` (or the other
families with `:stdin`) to replay one controller press per line, at most one
per focused frame, without creating a system input device. Send `up`, `down`,
`left`, `right`, `south`, `east`, `west`, `north`, `lb`, `rb` or `start`.
Face buttons are physical positions: Xbox A/B are south/east, Nintendo A/B
are east/south. The replay goes through the normal button mapping; actions
are real, so use a private data directory and test library.

## Component discovery

Opening Get components checks the public `GET /repos/USA-RedDragon/relift/releases`
endpoint on `api.github.com` on a worker thread, without GitHub credentials.
It caches the list, first-page ETag, manifests and rate-limit reset in the components directory.
Restart to check again. A 304 reuses the cached list. Drafts are never shown;
start with `--prereleases` to include GitHub prereleases.

To enable fallback, build with `MIRROR_BASE` (public HTTPS base) and
`MANIFEST_PUBLIC_KEY_HEX` (64 hex digits encoding the raw Ed25519 public key).
The package workflow takes both from repository variables. Without both, discovery
uses GitHub alone. Only a connection failure, HTTP 5xx, rate limit or active
backoff triggers `MIRROR_BASE/index.json`. A successful empty list, authorization
failure or malformed catalog does not. The mirror index cannot authenticate a
component: the launcher checks the detached `manifest.json.sig` over the exact
manifest bytes against the built-in key before reading any payload addresses or
hashes. Mirror data never replaces the GitHub cache. GitHub remains the first
download address. This does not change launcher self-updates or local fixtures.

Each component is its own release stream with its own tag prefix; the highest
semantic version wins separately for each:

- `cli-vX.Y.Z`: the relift CLI. Assets `relift-<host>` (`.exe` on Windows).
- `runtime-<guest>-vX.Y.Z`: a runtime kit for one guest. GB ships one
  `runtime-gb-<target>.tar.zst` per native target, each with its own devices
  library. Other guests share `runtime-<guest>.tar.zst` across native targets.
  GB and NDS also ship `runtime-<guest>-wasm32.tar.zst` for browser builds.
  The Linux release also stages `runtime-linux-wasm32.tar.zst` for browser
  library builds. It contains the header-only `relift-runtime-library-wasm32/`
  pack and its notices. Pass that unpacked directory to browser staging as
  `--runtime-library`; the native Linux source kit is unchanged.
- `toolchain-llvm-wasm-vX.Y.Z`: the browser LLVM toolchain, one archive, with the pinned LLVM version and patch revision in `manifest.json` (`upstream`).
- `toolchain-zig-vX.Y.Z`, `toolchain-ninja-vX.Y.Z`, and
  `toolchain-appimagetool-vX.Y.Z`: build tools. The launcher offers each missing
  tool separately and downloads it only after the user chooses Download.
  Zig and Ninja run on the six desktop hosts; appimagetool runs on Linux x64
  and arm64. These tools are not the browser's LLVM or the AppImage runtime.
- `toolchain-appimage-runtime-vX.Y.Z`: Linux packager stubs, corresponding
  source and relink kit. The manifest records the upstream stub revision. The
  kit is indexed on the mirror, but does not appear as an installable launcher
  component; the packager reads the pinned stubs.
- `launcher-vX.Y.Z`: the launcher itself (see above).

Every component release carries `manifest.json` (and `SHA256SUMS`). The
manifest names the component, tag and version; `abi`, the `RL_ABI_VERSION` the
CLI or runtime was built for; `requires.abi.{min,max}`, the range it accepts of
its counterpart; for runtimes `guest` and `targets`; and for every asset its
`name`, `size`, `sha256` and `urls` (GitHub first, then mirrors, https only).
The launcher requires the manifest to match the tag and the assets GitHub lists,
checks every download against it, tries the mirrors in order when a source fails or
sends the wrong bytes, and refuses to pair a CLI and runtime whose ABIs do not
meet, naming which side must change. A release without a manifest is skipped.
The whole list is read, 100 releases a page. Start with `--prereleases` to include
GitHub prereleases. Archive paths are relative to
`<components>/runtime-<guest>-<host>/<tag>/`; the CLI receives
`--runtime-dir <version-directory>/runtime`.

For tests only, `--components-index` (or `RELIFT_COMPONENTS_INDEX`) accepts a
local path, `file://` path or `http://127.0.0.1:PORT/path`. Supply a Releases
API array like `tests/fixtures/releases.json`, replacing `BASE/` with an empty
string for files or the fixture server's origin and slash for HTTP. Put assets
at the relative file paths or on that same loopback origin. The fixture is
synthetic: no release has to be published to run the tests. Use a private
`--components-dir` for fixtures.
## Tag workflows

`release-cli.yaml` (`cli-v*`) and `release-runtime.yaml` (`runtime-<guest>-v*`)
assemble `scripts/ci/release-components.sh cli|runtime TAG DIR`, which writes the
manifest and checksums. A dash suffix marks a prerelease. A missing signed,
notarized Mac CLI fails assembly. The publish job requires a verified annotated
component tag, signs with `MANIFEST_SIGNING_KEY` matching the public
`MANIFEST_PUBLIC_KEY_HEX` variable, and uploads to R2 before attaching assets to
GitHub. The tag job fails if `R2_ACCOUNT_ID`, `R2_ACCESS_KEY_ID`,
`R2_SECRET_ACCESS_KEY`, `R2_BUCKET` or the public HTTPS `MIRROR_BASE` variable is
missing. Rehearsal packages never need release secrets. Release notes use the
commit subjects since the previous tag of that component. Runtimes are source kits: one
archive per guest, installing one does not install a compiler or SDK. The `gc`
source kit also carries the GameCube runtime Makefile and Flipper renderer; it is for
the standalone GameCube tools, not disc import in the main CLI.

CLI and runtime tag uploads use create-only R2 writes. A retry of a partial or
completed mirror upload may reuse only byte-identical files: every object must
pass anonymous readback before GitHub publication. An unexpected existing object
or any byte mismatch fails the job; no object is overwritten. Use the exact
same artifacts for a retry. The runner's AWS CLI must support
`put-object --if-none-match`, and each file must fit a single R2 `PutObject`.
These jobs never write the root index.

`release-wasi-cli.yaml` publishes the browser's WASI CLI from its own signed
`cli-wasi-v<version>` tag. It attaches the Wasm executable, its target-specific
license notice, checksums and a signed manifest. The R2 job reads back all five
files before the GitHub release is created. Keeping this separate from `cli-v`
leaves the native component manifest compatible with existing launchers. See
[the browser release workflow](web/README.md) for selecting this tag.

`llvm-wasm.yaml` uses a separate signed `toolchain-llvm-wasm-v*` tag. Only a
pin or patch change on `main` kicks off LLVM compilation. The tag run needs a
completed cache for those exact build inputs, then packs, runs its C smoke test,
signs the manifest and stages the mirror copy before attaching the package to
the existing tag. Check that the pin/patch build and pack passed before creating
the first component tag; a tag run on a cold cache fails instead of compiling.

For native build tools, `scripts/ci/native-tool-pins.json` lists the exact
upstream archives and SHA-256 digests. The Zig 0.17.1 digests are from the
upstream download index and the existing CI pins. Ninja 1.13.2 and
appimagetool 1.9.1 use the SHA-256 digests from the upstream GitHub release
asset records; the appimagetool x64 digest also matches `scripts/ci/lib.sh`.
Ninja's two macOS inputs refer to the same universal archive. Verify the
archive digest, executable architecture, and full license/source obligations
before staging. `release_manifest.py` expects the staged, host-named assets
and license sidecar; it records their separate SHA-256 digests and the GitHub
and mirror URLs. An upstream archive is never a launcher download URL.

Zig is a normalized `.tar.zst` with `zig` (or `zig.exe` on Windows) next to
`lib/`. Ninja is the unpacked executable, ending in `.exe` on Windows.
Appimagetool is the original AppImage under its host-specific asset name.
For Linux x64, run `python3 -I scripts/ci/release_manifest.py pack-profdata LLVM-21.1.8-Linux-X64.tar.xz STAGING_DIR`.
It checks the pinned upstream size and SHA-256 before staging `profdata-linux-x64.tar.gz`.
The archive installs `llvm-profdata` beside `libclang_rt.profile.a`; Zig PGO uses that pair on Linux x64 GNU.
Other pinned hosts still ship only the profiler executable. Also stage the `profdata-LICENSE.txt` sidecar.
Do not stage assets for hosts that have no upstream pin. The managed
appimagetool uses extract-and-run so packaging does not require FUSE; the
separate runtime stub is still required for the output image.

## Publish the mirror index

Build the launcher with `MIRROR_BASE` set to the public HTTPS mirror root and
`MANIFEST_PUBLIC_KEY_HEX` set to the 32-byte raw Ed25519 public key in hex.
Component manifests and the root index use the same `MANIFEST_SIGNING_KEY`.
No key file is included in the index bundle.

After the components are public on GitHub and mirrored, dispatch
[Publish the R2 discovery index](../.github/workflows/mirror-index.yaml) on
`main`. Enter the **complete** list of public component tags to keep, separated
by spaces. Include stable versions that must remain discoverable when adding a
prerelease, and keep the launcher baseline listed above. Each component keeps
its own version. This replaces the full catalog and does not merge new rows
into the old index. Do not publish or edit the root index outside this workflow.

The workflow serializes root updates. It fetches the specified published releases
from `USA-RedDragon/relift`, verifies their attached signatures, signed URLs,
sizes and SHA-256 hashes, and reads every indexed asset and metadata file back
anonymously from the immutable mirror tag prefixes. It never writes those
prefixes. It then signs the exact `index.json`, writes `index.json.sha256` with
hashes of `index.json` and `index.json.sig`, and scans the complete bundle before
any upload. It replaces only those three root objects. The signature and
checksum go first and must pass anonymous byte readback before `index.json` is
written. All three objects are read back again before the workflow reports
success.

The three root writes are not atomic. A failed update can leave new sidecars
next to the old `index.json`; a final readback failure may also mean the JSON
was already replaced. Verifiers must reject mixed generations. Retry the same
full tag list to complete the update, or re-dispatch with the last known good
full tag list to restore that catalog. During the first publication, confirm
that an unrelated root object, if one exists, and an indexed tag's manifest
still have their pre-run bytes. Test discovery in a clean launcher with GitHub
unavailable.

Publish the signed root bundle before running the launcher tag workflow. The
launcher release gate verifies the detached root signature before reading the
catalog. Existing launcher binaries still read `index.json` as a discovery hint
and verify each component's detached manifest signature and payload hashes.
They do not check the new root sidecars. This preserves the Releases API JSON
shape and does not add rollback protection or change launcher self-updates.

To verify a public snapshot, download `index.json`, `index.json.sig` and
`index.json.sha256` into an otherwise empty directory. Set
`MANIFEST_PUBLIC_KEY_HEX` from the trusted release configuration, not from the
mirror, then run:

```sh
python3 -EB scripts/ci/mirror_index.py verify downloaded-index
```

The older `release_manifest.py mirror-index` command remains useful for local
fixtures. It does not authenticate GitHub publication or write to the mirror.

## Installation

The worker downloads to `<components>/<id>/<tag>.part`, checks size and SHA-256,
then stages the executable or extracted source tree in a private directory beside
it. The final directory appears by rename only after `component.json` has been
written. CLI executables get execute permission on Unix. The newest installed
CLI for the current host supplies both Settings and build jobs unless `--cli`
selects a different binary. Runtime version pins still win over the newest
installed runtime for a given guest and build target.

Use plain GNU tar regular files with relative paths (up to 100 bytes, no long
name extensions), optionally explicit directories, then compress with Zstandard.
The launcher rejects links, special entries, duplicate files, unexpected roots,
paths outside the tree and incomplete layouts. Limits: 20,000 entries, 128 MiB
per file and less than 512 MiB for the entire decoded tar stream. Installed size
counts extracted payload bytes, not archive or record bytes.
