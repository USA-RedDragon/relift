# Use an arm64 library from a host C application

This example turns an arm64 Linux shared library into a library for the
current host, then calls it from a C application through shared and static
linking. It is a library compatibility workflow: the input has no executable
entry point and is never launched as a program.

## Source and scope

The complete example is in
[`guests/linux/guest/library`](../../guests/linux/guest/library):

- `counter.c`: the arm64 library, with initialization, state and an imported
  callback;
- `api.toml`: the typed interface for the exported functions and callback;
- `host.c`: the C consumer, including lifecycle and error checks.

These are relift-owned synthetic fixtures covered by the repository's
[MIT license](../../LICENSE). No proprietary executable, library or asset is
needed. The demonstrated path is an arm64 Linux input used by a Linux
x86-64 application. It is not evidence that every library, ABI or host is
supported.

You need the built `relift` command, an arm64 Linux C cross-compiler
(`aarch64-linux-gnu-gcc` in this example), and the host's C compiler. These
commands start in the relift repository root.

`relift build --target windows-x64` cross-builds this Linux arm64 library
as `demo.dll` with the `libdemo.dll.a` import library. Use
`relift build --target macos-arm64` for `libdemo.dylib` with install name
`@rpath/libdemo.dylib`. Both use Zig and write the header and `abi.json`
alongside the artifacts under `build/library/demo/<target>/`. They default
to shared output and reject `--crate-type static`. Cross-linking does not
verify that the library runs on Windows or macOS.

## Build the source library and import it

```sh
repo=$PWD
src="$repo/guests/linux/guest/library"
mkdir ../counter-demo
cd ../counter-demo
cp "$src/api.toml" api.toml
aarch64-linux-gnu-gcc -shared -nostdlib -O2 -fPIC -Wl,-z,now \
  -o counter.so "$src/counter.c"
relift import --as library --abi api.toml counter.so
```

The interface is explicit rather than guessed from a symbol name:

```toml
namespace = "demo"
[exports]
add = "u64(u64,u64)"
bump = "u64(u64)"
peek = "u64(u64)"
poke = "u64(u64)"
first = "u64(inout_bytes)"
reenter = "u64(u64)"
[imports]
notify = "u64(u64)"
```

The source constructor starts the counter at 41. The host supplies
`notify`; the source destructor passes the final counter plus 100 to it.
The interface and the host consumer are part of the example, not a promise
that arbitrary machine-code libraries can be called without an ABI
contract.

## Build the host libraries

```sh
relift --runtime-dir "$repo/runtime" build
cd build/library/demo
```

For this single-namespace project, the default build makes both products:

- `demo.h`: the host C interface;
- `libdemo.a`: the static library;
- `libdemo.so`: the Linux shared library;
- `abi.json`: the build's interface report.

A project with several library namespaces selects one with
`relift build --library demo`. `--crate-type static` or
`--crate-type shared` selects one product instead of both.

## Call it from the host

The consumer opens a library instance, calls its exports, checks the
callback and closes the instance. It also checks reset behavior, missing
imports, invalid arguments and invalid guest-memory accesses.

Shared-library path:

```sh
cc -Wall -Werror -I. "$src/host.c" -DDYNAMIC -ldl -o dynamic
./dynamic
```

Static-library path:

```sh
cc -Wall -Werror -I. "$src/host.c" libdemo.a -lm -pthread -o direct
./direct
```

Both checked paths print:

```text
counter: 41 -> 43 -> fini 143; reset, import and memory errors OK
```

The shared consumer uses the platform's ordinary library loader to open
the already-built host library. It is not a guest interpreter or a
just-in-time compiler.

## Verification and current limits

The executable/library distinction is exercised by launcher tests
`ui::source_view::tests::import_library_from_binary_and_adjacent_interface`
and `addons::tests::real_library_lift`. These are opt-in integration tests;
a passing default unit-test run alone does not prove this example ran.
The latter builds the library through the launcher's real queue. The C
consumer checks both generated products separately.

The native launcher currently exposes general library projects through
its extra-library settings and builds them for the current host. It does
not yet provide the same target and resource selection flow as an
executable project. The current CLI library path accepts native Linux
builds without `--dev` and rejects `settings` and `settings --resources`
queries. This walkthrough states the tested Linux host explicitly; it
does not hide those limitations or establish support for other library
targets. The explicit runtime path keeps the source-checkout recipe
self-contained; the earlier Counter checks did not independently certify
an installed runtime archive.
