# Launcher dependency notices

`launcher/build.rs` writes `launcher-dependency-notices.json` in Cargo's `OUT_DIR`.
When `docs/project/third-party-licenses.md` is present, the build reads its docgen
records: launcher Cargo and optional npm tables with fenced full texts, and
bundled notices that apply to the launcher. Bundled records carry a stable ID,
exact UTF-8 body length and SHA-256 in their opening comment and a matching
closing comment. Validate these against the original bytes before reading any
component text; the launcher and in-game readers exercise the same fixture
corpus. The Rust table comes from the shared
`rust_notices.py --format markdown-section --artifact launcher --launcher-web`
generator. Its release-target union includes the browser and excludes build/dev
packages; it is not a per-binary SBOM. The build rejects stale lockfile hashes,
invalid Markdown references, and missing, unexpected, or orphaned package rows.
The launcher verifies the identity frame's ID, UTF-8 byte length, and SHA-256
before parsing its JSON. The displayed Cargo rows must match the name/version
pairs, order, and target membership in that frame. A docgen check regenerates
both from the actual locked target graph. Run `docgen update` from the repository
root; do not hand-edit the page.

A checkout without the consolidated page builds its reader inventory from locked,
checksum-verified local archives instead. The build does not require Python,
run another Cargo command, install packages, fetch anything, or extract archives
to disk. `CARGO_HOME` selects the registry cache.

A direct-rustc browser build can use the output of a native Cargo build: pass that
build's `OUT_DIR` to rustc. The inventory is target-independent, so the same JSON
applies. A previously compiled `build-script-build` can also regenerate it
without invoking Cargo when supplied `CARGO_MANIFEST_DIR` pointing to `launcher/`
and `OUT_DIR` pointing to an existing output directory.

The fallback Rust inventory is the union of registry packages pinned in
`launcher/Cargo.lock`, not a list of everything linked or shipped on a particular
target. For each package, the generator checks its local `.crate` archive
against the Cargo lock checksum, reads the license declaration from the packaged
manifest, and includes its named license, copyright and notice files verbatim.
It includes relevant nested notices such as epaint's font terms and zstd's C
library terms. Uncached
archives are labeled unavailable and a checksum mismatch is a build error. Some
packages declare their license but do not ship a separate notice file. This is
not coverage of system libraries, separate relift components/web packs, or user
game content.

The egui 0.35.0 workspace archive manifests refer to top-level license files
which the crates.io archives omit. The files in `egui-0.35.0/` are verbatim
[Apache](https://github.com/emilk/egui/blob/6f15dc0e16b26edce1fc2a05212eaf7e749c1d05/LICENSE-APACHE)
and [MIT](https://github.com/emilk/egui/blob/6f15dc0e16b26edce1fc2a05212eaf7e749c1d05/LICENSE-MIT)
texts from revision `6f15dc0e16b26edce1fc2a05212eaf7e749c1d05`. The generator
only uses these files for explicitly reviewed egui packages whose
checksum-verified archive contains that exact clean Git revision and matching
workspace path in `.cargo_vcs_info.json`. Both texts' SHA-256 digests are checked
against the pinned upstream bytes. Other missing upstream texts are not borrowed.

The browser launcher ships first-party ES modules and generated wasm-bindgen
JavaScript. That glue is accounted for by the locked wasm-bindgen crate. There
are currently no npm runtime packages, CDN JavaScript imports, or npm lockfiles
to report. Node built-ins and browser APIs are not bundled dependencies.

If `launcher/web/package-lock.json` is added, npm lockfile v2/v3 production
package entries automatically join the same `{name, version, license, files}`
array. The generator skips the lock's root and dev-only entries, includes
production optional entries, and deduplicates matching package name, version and
integrity. This is a lock inventory, not a browser bundle analysis. A standalone
`package.json`, unsupported lockfile, or linked production package requires
review rather than being silently ignored.

For npm notices, the generator verifies the cached tarball bytes against the
lock entry's SHA-512 integrity before reading the manifest and UTF-8 notices,
including files named by `SEE LICENSE IN`. It reads `_cacache/content-v2/sha512`
under `npm_config_cache` (also `NPM_CONFIG_CACHE`), `~/.npm` by default, or
`%LOCALAPPDATA%/npm-cache` on Windows. Relative cache overrides are resolved
from `launcher/web/`. It does not trust installed `node_modules` or use the
lock's download URLs. Missing tarballs and entries without SHA-512 remain
visible as unavailable; integrity or archive identity mismatches are build
errors.

Run the generator fixtures with
`cargo test --locked --offline --manifest-path launcher/Cargo.toml --test dependency_notices`.
The GNU GPL v3 text is separate from the dependency inventory (`../COPYING`,
verbatim from <https://www.gnu.org/licenses/gpl-3.0.txt>).
