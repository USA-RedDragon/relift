# WASI 0.2 commands: implementation plan, not supported yet

Start with the synchronous wasm32 [wasi:cli/command world](https://github.com/WebAssembly/wasi-cli/blob/v0.2.8/wit/command.wit)
and its `wasi:cli/run` export. Pin a released set of WIT packages together
(initial candidate 0.2.8), record package versions and hashes in the build
inputs, and match the actual imported interface types. Do not rewrite version
strings to make the linker accept an unknown contract. First support just the
imports used by the examples below. Report missing interfaces at import with
package, version and function, not on first invocation. Keep the existing
core module and Preview 1 paths intact. No browser host, JIT or interpreter.

## Build-time decision

Use `wasmparser`'s component validator and nested payload readers for binary
structure, index spaces and types. Use [wit-parser](https://docs.rs/wit-parser/latest/wit_parser/)
for resolved WIT packages, world selection, size/alignment and flattened
signatures. Match its wasm-tools release to wasmparser after a dependency
review. A resolved WIT world alone does **not** say how the component wires
modules together. Preserve the binary's aliases, instances and canonical
options even when WIT is available. Evaluate `wit-bindgen-core`'s instruction
visitor with a C emitter for conversions before writing a second ABI lowering
algorithm; require golden tests for both argument directions and retptrs.
No dependency is added by this plan.

At `5d5f43669`, Cargo.lock has wasmparser 0.261.0 and wasmtime and
wasmtime-environ 50.0.4 but no wit-parser. A lockfile entry is not permission
to link a runtime. Use Wasmtime's component host as an independent **test
oracle** on development machines. Do not embed `wasmtime::component::Linker`
or `wasmtime-wasi` into the generated program: they expect their own store,
call frames and runtime instances rather than relift's lifted C functions.
If component graph translation dominates the first spike, compare a pinned
build-time `wasmtime-environ` component translation with the wasmparser
reader on the same fixtures. Adopt only if its public artifact exposes the
needed initializer and adapter data without private VM offsets, compiler or
runtime dependencies. Prefer wasm-tools by default; changing Wasmtime's
internal IR should not break a relift runtime ABI.

## Import, build and execution

1. Dispatch on the validated binary encoding, not just `\0asm`. Preserve the
   original component. Enumerate embedded modules, component and core
   instances, aliases (including outer scopes), imported/exported functions
   and resources, canonical functions and starts. Assign stable IDs scoped
   by instance, not by export spelling. Validate every edge and reject
   unsupported options before emitting C. Initially allow acyclic static
   instantiation, synchronous calls, wasm32 memory and UTF-8. Reject async,
   memory64, unsupported string encodings, threads and imported arbitrary
   components explicitly. Never silently run the first embedded `_start`.
2. Lift each distinct core body once through `relift_wasm::build` with a
   unique prefix. This includes embedded Preview 1 adapters. Bind each
   instantiation separately: independent globals, dropped segments and
   tables, with imported memories, tables, globals and functions aliased to
   the supplying instance, not copied. Today's `rl_wasm_new_sharing` for
   shared linear memory is insufficient for ordinary imported memories.
   Emit a static initializer sequence, including starts, in binary order.
   Route core-to-core imports through typed per-instance thunks which switch
   `rl_ctx`, preserve the caller's frame and propagate traps. Key generated
   glue by component bytes, WIT pins, generator and runtime ABI versions.
3. Generate typed C bridges from each [canonical ABI](https://github.com/WebAssembly/component-model/blob/main/design/mvp/CanonicalABI.md)
   operation. `canon lift` lowers component arguments into the selected
   core instance and lifts its results; `canon lower` lifts core arguments,
   calls the component function and lowers its results. Carry the named
   memory, `realloc`, encoding and `post-return` per operation; never assume
   memory zero of the main module. For synchronous calls flatten up to 16
   parameter slots and one result slot. Beyond those limits use an indirect
   argument record; lifted exports return a result-area pointer while
   lowered imports receive a trailing result pointer. Test both directions.
4. Generate layouts for scalars, records, tuples, flags, lists, strings,
   variants, options and results. Validate discriminants, Unicode scalars,
   UTF-8, bool encodings, alignment, list stride, multiplication and address
   bounds before access. Use the canonical variant payload join and bitcasts,
   not a C union's host layout. Allocate in the destination via its selected
   realloc, check alignment and range again after growth, and never retain a
   host slice across guest calls. Copy lifted data before the matching
   post-return; call it exactly once after successful lifting, with original
   core return slots. Model entry/lowering restrictions and poisoned
   instances on trap, including traps in realloc or post-return.
5. Give each component instance typed handle tables with explicit ownership,
   borrow scopes, pending borrows, destructor and representation. Implement
   `resource.new`, `resource.rep` and `resource.drop`; move owning handles,
   invalidate the source and reject use after move, wrong types, stale
   handles, drop while borrowed and escaped borrows. Unwind borrows and host
   allocations on errors. A resource ID is neither a host pointer nor a
   Preview 1 fd. Destroy remaining owned resources once at shutdown.
6. Reuse the existing explicit argv/env/preopen policy and library-backed
   file operations. Bind CLI environment, exit and stdio; then `wasi:io`
   streams/errors/pollables, filesystem descriptors/preopens, clocks and
   random. Preserve partial I/O, stream-closed versus failure, blocking and
   readiness semantics instead of casting Preview 1 errno values. No
   implicit network, cwd, environment or directory access. Map `run`'s
   `result` to command success/failure and preserve explicit WASI exits.
   Sockets, HTTP, reactors and Preview 1 `thread-spawn` are not this slice.

## Acceptance gates and effort

Estimates are handwritten source lines, excluding generated files, third-party
code and fixtures. Re-estimate after the first two gates, especially imported
table/global identity and the usable surface of the binding generator.

| Gate | Evidence required before expanding | Estimate |
|---|---|---:|
| Graph and command | A real command component and a two-instance alias fixture; both agree with Wasmtime. A mismatched import fails before C compilation. | 1,200-2,000 |
| Canonical bridges | Round-trip nested strings, lists, variants and oversized records across distinct memories; negative tests for bad pointers, invalid tags, realloc traps, reentry and double post-return. | 2,000-3,500 |
| Resource runtime | Ownership transfer and nested borrows, stale/cross-type handles, trap unwinding and exactly-once destruction under sanitizers. | 900-1,500 |
| WASI bindings | Line counter as an actual component, denied and allowed file, spaced argv and explicit env; streams and poll readiness, partial writes and exits. | 1,500-3,000 |
| Release checks | Compare stdout, stderr, status and file bytes on Linux, Wine, macOS and a Thor test package; verify no interpreter, Wasmtime VM or writable executable pages in the product. | 600-1,000 |

Total: 6,200-11,000 lines for this synchronous command subset. This is not
an estimate for all WASI packages or the async GPU interface.

## GPU boundary

The offscreen `env.wgpu*` imports in `5d5f43669` are direct wasm32 C calls
using the pinned webgpu.h, not a Component Model interface. Emscripten's
[Emdawnwebgpu port](https://github.com/emscripten-core/emscripten/blob/main/tools/ports/emdawnwebgpu.py)
uses JS internally. A native-target guest must instead keep the direct C
imports and use the matching header. See the [emcc fixture](README.md#emscripten-standalone-commands)
for the tested compile/link split. Do not implement the JS glue.

The [wasi-webgpu WIT](https://github.com/WebAssembly/wasi-webgpu/blob/main/wit/webgpu.wit)
formerly reached via wasi-gfx names `wasi:webgpu/webgpu@0.3.0-rc.2` at review
time. Its GPU objects are resources; adapter/device requests are async.
It cannot be supported by renaming C imports or by the synchronous WASI 0.2
slice alone. Pin the exact proposal before implementing it. Add the needed
async canonical operations, cancellation, polling and resource lifetimes in
a separate proposal, then generate WIT-to-native descriptor and result
conversions over the same wgpu-native backend. Require a real component
rendering and reading the same offscreen triangle, including drop and error
paths. No display, canvas or browser event loop is required.
