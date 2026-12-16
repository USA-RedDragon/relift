# Launcher components

## Launcher releases and updates

The launcher has its own `launcher-vMAJOR.MINOR.PATCH` tags. The tag must
match `launcher/Cargo.toml`. The workflow verifies the tag signature and
commit before building. It creates a draft, not a public release. Run
`python3 -B launcher/test_release.py` and `python3 -B launcher/release.py
launcher-v0.0.0` (substitute the manifest version) for the offline checks.
`workflow_dispatch` rehearses packaging without using production keys.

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
repository root, with ImageMagick, GNU coreutils and appimagetool installed:

```sh
launcher/appimage.sh "${CARGO_TARGET_DIR:-launcher/target}/release/relift-launcher" \
  "${XDG_CACHE_HOME:-$HOME/.cache}/relift/sdk/appimage-runtime/20251108/$(uname -m)" \
  relift-launcher.AppImage
```

The script verifies the CLI's pinned runtime before packing and never fetches
one. Pass the runtime file directly if it is cached elsewhere. Use a new output
path. This packages the launcher, not the CLI or components.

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
endpoint on `api.github.com` once, on a worker thread. The launcher uses the
first page, not a private index or the user's GitHub credentials. It caches the
response, ETag, checksum lists and rate-limit reset in the components directory.
Restart to check again. A 304 reuses the cached list. Drafts are never shown;
start with `--prereleases` to include GitHub prereleases.

Each component is its own release stream with its own tag prefix; the highest
semantic version wins separately for each:

- `cli-vX.Y.Z`: the relift CLI. Assets `relift-<host>` (`.exe` on Windows).
- `runtime-<guest>-vX.Y.Z`: one runtime source kit for one guest. One asset,
  `runtime-<guest>.tar.zst`, serves every host the manifest lists under `targets`.
- `toolchain-llvm-wasm-<llvm>-rN`: the browser LLVM toolchain, one archive.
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
notarized Mac CLI fails assembly. Only the publish job has write access; it signs
the manifest (when `MANIFEST_SIGNING_KEY` exists), uploads to the R2 mirror (when
`R2_ACCOUNT_ID`, `R2_ACCESS_KEY_ID`, `R2_SECRET_ACCESS_KEY`, `R2_BUCKET` exist;
set the repository variable `MIRROR_BASE` to the public https address so manifests
list it), and writes notes from the commit subjects since the previous tag of that
component. Both skip with a log line when unset. Runtimes are source kits: one
archive per guest, installing one does not install a compiler or SDK. The `gc`
source kit also carries the GameCube runtime Makefile and Flipper renderer; it is for
the standalone GameCube tools, not disc import in the main CLI.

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
