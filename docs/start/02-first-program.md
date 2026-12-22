# Run your first executable across architectures

This walkthrough builds a small executable for Linux arm64, imports it,
translates it into a native program for this computer, and checks its
output and exit status. The complete C source is below and also lives in
relift's MIT-licensed Linux test corpus. No console or proprietary input is
needed. This is an executable compatibility workflow, not a prerequisite
to using a console guest.

The checked source/host pair is Linux arm64 to Linux x86-64. Keep the
relift source checkout available for this walkthrough and set `repo` to
its absolute path. This recipe selects that checkout's runtime explicitly;
it is not a test of an independently installed release archive.

```sh
repo=/path/to/relift
```

## Make the program

relift reads a statically linked arm64 Linux executable. This file is `hello.c`, the same program the repository's Linux test corpus (`guests/linux/guest/corpus/hello`) builds:

```c
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argv;
    printf("hello from a static arm64 program, argc=%d\n", argc);
    fputs("to stderr\n", stderr);
    return 3;
}
```

Build it for arm64 Linux with `zig cc`, which cross compiles from any host:

```sh
zig cc -target aarch64-linux-musl -static -O2 -o hello hello.c
```

## Import it

Run `relift` in an empty project folder. `import` reads the executable and writes a `relift.toml` for the project:

```sh
mkdir hello-demo && cd hello-demo
relift import ../hello
```

```text
imported hello (1411592 bytes, aarch64 Linux), into ~/.cache/relift/projects/hello-demo/import; wrote relift.toml, 0.0 s
```

The program that `relift build` makes is named after the project: the `name` in the `[game]` table of `relift.toml` when it has one, otherwise the name of the project folder, cut down to lowercase letters, digits and dashes. Here that is `hello-demo`. Add `name = "Hello Demo"` under `[game]` to choose another; the file becomes `hello-demo`, and the title people see (an app label, a window title) stays what the program says it is.

## Build and run

For this walkthrough on an x86-64 Linux host, `relift build` uses `zig cc`
by default. Ninja is optional. This guest also needs Cargo and Rust with
the host's standard library; use the Rust version listed in [Install](01-install.md).
The ARM64 Linux build compiles a small Rust support library on the host.
If the relift checkout is absent, the CLI uses the matching sources packed
into the binary and extracts them into its cache. Neither a Git checkout
nor a download of that library's dependencies is required. This does not
install tools or add support for other guest or host targets.

```sh
relift --runtime-dir "$repo/runtime" build
```

The build prints its output path. For the default cache and this project
name, an illustrative path is:

```text
  output: ~/.cache/relift/projects/hello-demo/build/host/hello-demo
```

Use the path your own build prints; counts and elapsed time depend on the
compiler and build state.

The output is a native program. It does not need relift, and it prints what the arm64 program would print and returns its exit status:

```sh
RELIFT_LOG=warn ~/.cache/relift/projects/hello-demo/build/host/hello-demo
```

```text
hello from a static arm64 program, argc=1
to stderr
```

Its exit status is 3, which is what `hello.c` returns. `relift run` builds a development build when it needs one and runs it, so it is the short way to run the project:

```sh
RELIFT_LOG=warn relift --runtime-dir "$repo/runtime" run
```

This Linux guest build produces a native executable, not an AppImage or
phone package. `RELIFT_LOG=warn` suppresses runtime INFO messages while
preserving the program's stdout and stderr. Both commands keep this
executable project's artifacts in the cache directory
([Using relift](../guides/usage.md#projects-and-the-cache)).

Next, [use an arm64 library from a host C application](03-first-library.md)
or continue with [Using relift](../guides/usage.md). For console-specific
inputs, the separate [game walkthrough](03-first-game.md) describes that
workflow.
