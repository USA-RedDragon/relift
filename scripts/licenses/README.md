# Audit a release's actual linked and packaged inputs

For a PS4 build, include `ps4_flipper_lock` in the receipt with the relative path
to the build's `gpus/flipperc/Cargo.lock`. The report checks its bytes against
the reviewed checkout and lists candidate versions separately from linked inputs.
The PS4 runtime has its own pinned source notices; do not infer its version from
an installed SDK. To review Rust license changes across locked release targets,
run `python3 -IB scripts/ci/rust_notices.py --compare-spdx OLD_CHECKOUT` with
both workspaces' dependencies cached for both checkouts.

The one-job `license-link-audit.yaml` workflow (15 minutes) takes a *real* build
artifact containing `receipt.json` and the files it references. It can also be
called by release workflows. Do not substitute a source dependency graph for
these inputs. Example receipt (paths relative to the artifact):

```json
{
  "compilation_source_root": "/runner/work/relift/relift",
  "compile_databases": ["runtime/compile_commands.json", "sysroot/compile_commands.json"],
  "link_maps": ["runtime/native.map"],
  "archives": ["runtime/librelift_runtime.a"],
  "executables": ["runtime/lifted-program"],
  "wasi_sysroot": "sysroot/lib",
  "packages": {"appimage": "MyGame.AppDir", "apk": "MyGame.apk", "macos": "MyGame.app.zip"}
}
```

For Linux, supply the actual Type 2 AppImage (unpacked without executing its
stub), or preserve the AppDir passed to appimagetool. Pass the final APK and
macOS app ZIP for Android and macOS. Emit linker maps from the real builds and
keep the original compile databases (a basename matching several sources is
not sufficient evidence). For Ninja, capture its declared compile actions with
`ninja -C BUILD_DIR -t compdb cc asm > compile_commands.json`. Use `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` for CMake and `clang-compdb.py` for Clang driver records. A compilation database whose
membership is known for just one archive can be declared as
`{"file":"path/compile_commands.json","archive":"libexample.a"}` to avoid
attributing same-named members in unrelated archives. For the WASI SDK,
`archive-provenance.py` compares the full ordered `llvm-ar t` result against
Ninja's archive edge, resolves each object by its full compile-output path,
and verifies those source bytes against the pinned tarball. Do not use
this receipt if the actual archive changes. Give it to the gate as
`"archive_provenance": [{"archive":"sysroot/lib/wasm32-wasip1/libc.a",
"file":"archive-provenance/wasi-libc.json"}]` in the build receipt.
The audit also requires exact copies of the current `runtime-NOTICES` in each
staged package and lists the native files found by inspecting their actual package entries. It inventories static members
using `llvm-ar t`, retained archive members from the linker map, and dynamic
imports using `llvm-readobj --needed-libs`. Rust archives and toolchain inputs without matching runtime grants stay unresolved; separate CLI, launcher and WASI notices are not evidence of inclusion in the common runtime bundle.

`link-rules.json` is reviewed attribution guidance, not a dependency list.
Unknown members/imports, an ambiguous source object, or a mapped dependency
with no canonical entry fail the audit. Resolve them against the actual build
receipts and sources; do not mark them platform-provided just to pass. A
bundled library's filename is component evidence, not a version attestation:
verify any host-selected/overridden library against the package's source and
license record before release.

Run the same check locally with `python3 -B scripts/licenses/audit-release.py
PATH_TO_ARTIFACT --out audit.json`. The `python3 -B scripts/licenses/test_link_notices.py` fixture uses real C archives,
an LLD link map and a synthetic APK carrying a real shared object to exercise
both passing and failing paths; that fixture is not evidence of a shipped game.
