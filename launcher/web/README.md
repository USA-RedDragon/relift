# Serving the browser Launcher

## Deploy an official browser release

The **Deploy browser Launcher** workflow builds the shell from a verified,
annotated `launcher-web-v<version>` tag. Dispatch the workflow on that tag,
not on a branch. Select nine published GitHub Release tags:

| Workflow input | Tag prefix | Required assets |
| --- | --- | --- |
| `cli_tag` | `cli-wasi-v` | `relift-wasm32-wasip1.wasm` and `relift-cli-LICENSE.txt` |
| `gb_tag` | `runtime-gb-v` | `runtime-gb-wasm32.tar.zst` |
| `gba_tag` | `runtime-gba-v` | `runtime-gba-wasm32.tar.zst` |
| `n64_tag` | `runtime-n64-v` | `runtime-n64-wasm32.tar.zst` |
| `nds_tag` | `runtime-nds-v` | `runtime-nds-wasm32.tar.zst` |
| `sms_tag` | `runtime-sms-v` | `runtime-sms-wasm32.tar.zst` |
| `supervision_tag` | `runtime-supervision-v` | `runtime-supervision-wasm32.tar.zst` |
| `linux_tag` | `runtime-linux-v` | `runtime-linux-wasm32.tar.zst` (Library embed headers) |
| `toolchain_tag` | `toolchain-llvm-wasm-v` | `relift-llvm-wasm-<version>.tar.zst` |

Each input needs a `manifest.json` and detached `manifest.json.sig` signed
with the project key. The workflow verifies the signature against
`MANIFEST_PUBLIC_KEY_HEX`, checks the signed tag and the CLI/runtime ABI
ranges, downloads only from the selected GitHub Releases, and checks the
asset size and SHA-256 before unpacking. It stages the selected WASI CLI and
pack releases as-is. You do not need new CLI, runtime, or LLVM releases to
cut a new browser release. Publish a `cli-wasi-v` release first if no chosen
CLI release carries the WASI asset and its notices yet.

To include the optional N64 Transfer Pak runtime, select a separate signed
`runtime-n64-v` release with `n64_transfer_pak_tag` (`--n64-transfer-pak-tag`
for `release.py stage`). It must have a different version from `n64_tag` and
contain the Transfer Pak WASI pack. From the corresponding pinned source
tag, prepare its artifacts without publishing:

```sh
scripts/ci/release-components.sh runtime "$tag" "$out"
scripts/ci/release-components.sh runtime-wasm "$tag" "$out" --n64-transfer-pak
```

This builds the locked GB devices archive for WASI. The normal runtime release
command and automatic release workflow do not select this mode.

Before dispatching, configure the `MIRROR_BASE` HTTPS R2 custom domain to
serve the `launcher-web-v…/` paths publicly from the same bucket as the
release mirror. Apply these response headers to the browser paths, including
the module workers, with Cloudflare Response Header Transform Rules or the
equivalent on the custom domain:

- `Cross-Origin-Opener-Policy: same-origin`
- `Cross-Origin-Embedder-Policy: require-corp`

Serve HTML as `text/html`, JavaScript as `text/javascript` or
`application/javascript`, and Wasm as `application/wasm`. Keep the shell,
workers, and packs on this origin and do not redirect object URLs. R2 serves
objects rather than directory indexes. The launch URL and the PWA start URL
point to `MIRROR_BASE/<launcher-web-tag>/index.html`.

Deployment uses the existing `MANIFEST_SIGNING_KEY` secret and the same R2
secrets used by component releases. Both workflow artifact handoffs are
scanned with `relift-keyguard`. The staged site also passes the home-path
scan. Its signed `manifest.json` names the selected source tags and binds the
SHA-256 and size of every site payload, including nested files; `SHA256SUMS`
lists the same payloads. The mirror step scans the entire signed tree before
upload, refuses a nonempty tag prefix, and compares every public object to
the local bytes. The workflow lists the launch URL only after the public
isolation headers and MIME types pass. No key material ships with the site.

An interrupted upload can leave objects under that tag. Do not overwrite a
published prefix; use a new tag if its content needs to change. If the bytes
are correct but origin headers are wrong, fix the rules on the custom
domain and recheck the existing tag's URLs without replacing objects.

To exercise the release checks without GitHub, R2, or production keys, run
`python3 -B -m unittest discover -s launcher/web/tests -p test_release.py`.
The tests generate disposable Ed25519 keys and signed sample archives in a
temporary directory.

## Build the Rust inputs

From the repository root, use a fresh output directory, the pinned Rust
compiler with `wasm32-unknown-unknown` and `wasm32-wasip1`, Zig and the
`wasm-bindgen` CLI version locked in `launcher/Cargo.lock`. For distribution,
set `RELIFT_CLI_RUST_NOTICES` to the absolute path of the generated WASI CLI
notices before building. Keep the output outside `launcher/web`.

```sh
out="$PWD/target/browser"
python3 -B launcher/web/build_rust.py relift-launcher "$out"
wasm-bindgen --target web --out-dir "$out/pkg" \
  "$out/wasm32-unknown-unknown/release/relift-launcher.wasm"
python3 -B launcher/web/build_rust.py relift "$out"
```

Use `--pkg "$out/pkg" --cli "$out/wasm32-wasip1/release/relift.wasm"` below.
Both builds remap workspace, Cargo home and target paths in Rust source
locations, including dependencies. Do not relink against unmapped cached
libraries. This does not sanitize arbitrary embedded strings or runtime packs.

## Stage the site

The Launcher is a static site. Its default pack URLs in `index.html` are relative
so the page, Wasm, and packs can be served from one origin. On POSIX, select
trusted, compatible releases yourself. Unpack the GB, GBA, N64, NDS, SMS and Supervision
Wasm archives listed above and the LLVM Wasm toolchain separately. Pass the
inner directories containing `manifest.json`, not the archives, their parent
folders or the native runtime packs. From the repository root:

```sh
python3 -B launcher/web/stage.py path/to/staged-site \
  --pkg path/to/pkg --cli path/to/relift.wasm \
  --runtime-gb path/to/relift-runtime-gb-wasm32 \
  --runtime-gba path/to/relift-runtime-gba-wasm32 \
  --runtime-n64 path/to/relift-runtime-n64-wasm32 \
  --runtime-nds path/to/relift-runtime-nds-wasm32 \
  --runtime-sms path/to/relift-runtime-sms-wasm32 \
  --runtime-supervision path/to/relift-runtime-supervision-wasm32 \
  --toolchain path/to/relift-llvm-wasm &&
python3 -B launcher/web/check_paths.py path/to/staged-site
```

For self-hosting, serve only the unchanged tree after **both** commands
succeed. This local recipe does not replace the official deployment workflow.
Run the check again after any changes, before compression or upload.
It looks for embedded `/home/` and `/Users/` paths in raw bytes, including
Wasm and uncompressed archives. It does not unpack compressed files.

Use a new directory under an existing trusted parent, outside the inputs.
`--pkg` is the launcher's wasm-bindgen web output (`relift-launcher.js`,
`relift-launcher_bg.wasm` and generated JS snippets). The separate CLI goes to
`packs/relift.wasm`. GB and GBC use `packs/runtime/`; GBA, N64 and Nintendo DS
use `packs/runtime-gba/`, `packs/runtime-n64/` and `packs/runtime-nds/`, respectively.
All use `packs/toolchain/` with `bin/clang.wasm` and `bin/wasm-ld.wasm`.
SMS and Supervision use `packs/runtime-sms/` and `packs/runtime-supervision/`.
Local staging can omit `--runtime-gba`, `--runtime-n64`, `--runtime-sms` or
`--runtime-supervision` if that console is not needed.

For a self-hosted N64 Transfer Pak site, keep `--runtime-n64` set to the
stock pack and pass the separate trusted pack directory with
`--runtime-n64-transfer-pak`. Staging preserves both input manifests and
advertises `window.RELIFT_PACKS.n64TransferPak` only when the second pack is
present. The build worker selects that URL only for an N64 build message
with `n64TransferPak: true` and includes `n64TransferPak: true` in its `done`
payload on success. Stock N64 builds never fetch the second pack.

For a Linux AArch64 library, build a header-only pack with
`python3 scripts/ci/wasm-runtime-pack.py library runtime - out 0.0.0`
(using the version of the selected runtime). Add
`--runtime-library out/relift-runtime-library-wasm32` to stage it at
`packs/runtime-library/`. This requires a CLI that emits library C and a
toolchain with `crt1-reactor.o`. Select the `library` runtime for the build.
The result is a WASI preview1 reactor, not a command: initialize it once,
then use `malloc` and `free` for buffers and the generated typed API for calls.
The browser compiler regression in `tests/build.test.mjs` uses `RELIFT_TC`,
`RELIFT_WASM`, `RELIFT_LIBRARY_RUNTIME` (the unpacked pack) and
`RELIFT_LIBRARY_SO` (a synthetic AArch64 shared object exporting u64 add).

Staging is local: it does not download, build, serve or deploy anything. It
copies each manifest and only its listed files, checks the guest, target,
required paths, sizes and SHA-256 digests, and checks Wasm headers. This does
not authenticate a release or prove that the selected versions work together.
On failure, do not serve the partial directory; retry with a fresh path.

Staging requires Node 22.18+ and runs `tools/preflight.mjs --check` on the
staged CLI. It rejects unsupported worker arguments and stale `preflight.js`
metadata before copying runtime packs. `preflight.js` supplies the Settings schema and
single-target resource defaults before the user agrees to download tools on
Review. When updating the browser CLI, regenerate it from that same Wasm file
and optionally check for drift before staging:

```sh
node launcher/web/tools/preflight.mjs path/to/packs/relift.wasm
node launcher/web/tools/preflight.mjs path/to/packs/relift.wasm --check
```

To serve a successfully staged directory locally:

```sh
python3 -B launcher/web/serve.py path/to/staged-site --port 8000
```

The server opens only regular files and refuses symbolic links at every path
component, including pack directories. It does not list directories. The
compiler-worker browser test uses this same handler, with explicit mounts for
its separate fixture trees. To test the HTTP boundary without building Wasm or
starting a browser, run `python3 -B launcher/web/tests/test_serve.py`.

For a different static host, enforce the same restriction there: publish only
regular files and directories from a trusted staging tree, and do not follow
symlinks when collecting or serving the tree. Do not serve an unpacked pack with
`python -m http.server`; that server follows symlinks. Keep `COOP: same-origin`
and `COEP: require-corp` (the `Cross-Origin-Opener-Policy` and
`Cross-Origin-Embedder-Policy` response headers) and serve Wasm as
`application/wasm`. A browser can verify bytes against a pack manifest, but an
HTTP response does not tell it whether the server followed a symlink.

## Offline startup

Include `sw.js`, `assets/fonts/` (Noto Sans Bold and its license), `index.html`
and all the top-level JavaScript files. Staging takes both font files from
the repository’s shared `assets/fonts/` directory without changing their URLs.
Serve from HTTPS or loopback. After the first successful startup and service
worker installation, the launcher can reopen offline at the same URL. This
caches the shell, its worker modules and the launcher Wasm, **not** games,
pack manifests, runtimes or the compiler. Building a new game may still need
the network; the build worker handles its own verified OPFS cache.

`stage.py` stamps `sw.js` with a cache revision derived from the worker,
shell and `pkg/` contents. Publish the complete staged tree together; don't
overwrite the generated worker with the source template. Keep the worker URL
stable. The browser checks for updates on navigation; a replacement installs
before retiring the previous cache and takes over after old tabs close.
To exercise an actual restart, run `python3 -B launcher/web/tests/offline_shell.py
path/to/staged-site` with Chromium, Python websockets and a real launcher package.
