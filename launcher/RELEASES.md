# Launcher components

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

## Component discovery

Opening Get components checks the public `GET /repos/USA-RedDragon/relift/releases`
endpoint on `api.github.com` once, on a worker thread. The launcher uses the
first page, not a private index or the user's GitHub credentials. It caches the
response, ETag, checksum lists and rate-limit reset in the components directory.
Restart to check again. A 304 reuses the cached list. Drafts are never shown;
start with `--prereleases` to include GitHub prereleases.

The release tag (for example `v1.2.3` or `v1.3.0-rc.1`) is the version directory.
The highest semantic version wins separately for each component. Use these exact
asset basenames; do not include the tag:

- `relift-<host>`: a standalone executable, with `.exe` appended on Windows.
- `runtime-<guest>-<host>.tar.zst`: runtime sources for a build target.
- `SHA256SUMS`: one `sha256sum` line per asset, 64 hex digits, two spaces and
  its basename. A release without this file is skipped. Missing, duplicate or
  malformed checksums stop discovery. Downloads must match both size and hash.
  This detects corruption, not compromise of the publishing account.

Examples: `relift-linux-x64`, `relift-windows-x64.exe`,
`runtime-gb-macos-arm64.tar.zst`. Use launcher guest IDs, not display names:
`gb` includes Color, `switch` includes Switch 2 and `sms` includes Game Gear.
Archive paths are relative to `<components>/runtime-<guest>-<host>/<tag>/`,
not a repository or tag wrapper. `runtime/core/` and the corresponding
`runtime/guests/` sources sit under `runtime/`; Rust device crates under
`guests/`, GPU sources under `gpus/` and their workspace dependencies sit
alongside it. The CLI receives `--runtime-dir <version-directory>/runtime`.

For tests only, `--components-index` (or `RELIFT_COMPONENTS_INDEX`) accepts a
local path, `file://` path or `http://127.0.0.1:PORT/path`. Supply a Releases
API array like `tests/fixtures/releases.json`, replacing `BASE/` with an empty
string for files or the fixture server's origin and slash for HTTP. Put assets
at the relative file paths or on that same loopback origin. The fixture is
synthetic: no release has to be published to run the tests. Use a private
`--components-dir` for fixtures.
## Tag workflow

The existing `.github/workflows/release-mac.yaml` also assembles components on
`vMAJOR.MINOR.PATCH` tags. A dash suffix marks a prerelease. A missing signed,
notarized Mac CLI fails assembly rather than shipping an unsigned replacement.
Only the final job has write access. It verifies the assembled checksums again
and requires the tag to exist; it does not replace published assets.

CLI hosts: `linux-x64`, `linux-arm64`, `windows-x64`, `windows-arm64`,
`macos-x64`, `macos-arm64`. All nine launcher guest families (`gb`, `gba`,
`nds`, `n64`, `sms`, `switch`, `linux`, `macos`, `windows`) get those source
packages. The first six also get `android-arm64`, `android-x64`, `ios-arm64` and
`ios-sim-arm64` targets.
These are source kits: host copies have identical bytes, and installing one
does not install a compiler, SDK, Rust dependencies or target support.
`scripts/ci/release-components.sh` selects the guest layer and common C tree,
plus the GB device crate or workspace sources for builds that use them.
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
