# Install

This step builds relift and its tools from the repository, so that you can run the commands of the next steps. relift is in early development and has no release builds yet.

## What you need

- The Rust toolchain that the repository pins, which `rustup` installs when you build in a clone:

<!-- docgen:code file=rust-toolchain.toml -->
```toml
[toolchain]
channel = "1.100.1"
components = ["clippy", "rustfmt"]
```
<!-- /docgen:code -->

- Zig 0.17.1, to build the C that relift writes and to build the small Linux program in [the first walkthrough](02-first-program.md). The desktop launcher can download a host-matched Zig; for a standalone CLI, put `zig` on `PATH`. Ninja is optional for CLI builds.
- Host dependencies depend on the build. SDL3 provides window, input and audio backends where used; libopus is a separate dependency for Opus decoding, and Switch games that render need a Vulkan loader (MoltenVK on macOS). A build without SDL3 is not necessarily headless: the WebAssembly browser viewer and the separate PlayStation 4 host use other presentation or audio paths. A Switch build fetches the pinned libvpx (VP9) and dav1d (AV1) sources into the cache the first time, with curl and tar. Phone builds need the Android SDK and NDK, or your [Apple SDK](../guides/packaging.md#supplying-an-apple-sdk-on-the-command-line) or Xcode.
- An input for the workflow you want to use. The [first executable walkthrough](02-first-program.md) includes its own C source. Console guests are optional: their [separate walkthrough](03-first-game.md) requires a supported decrypted dump; relift refuses encrypted dumps and ships no game data.

## Build the tools

```sh
git clone https://github.com/USA-RedDragon/relift.git
cd relift
cargo build --release -p relift
export PATH="$PWD/target/release:$PATH"
```

The `relift` command imports and builds supported executable and library
inputs. Guest-specific inspection tools are optional;
[Using relift](../guides/usage.md) lists them.

## Check the setup

```sh
relift --help
```

Next: [Recompile your first program](02-first-program.md).
