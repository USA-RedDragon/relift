# Launcher components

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
