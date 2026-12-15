# wgpu-native

`gfx-rs/wgpu-native` v29.0.1.1, MIT OR Apache-2.0 (LICENSE.MIT and
LICENSE.APACHE). Upstream source tarball SHA-256:
`6008651e1d10022d4ded15b69405b4ba88577be5d623938ba98ad241b2cbf818`.
Only the library, build script, Cargo files and FFI header are included.
Build with `cargo build --locked --release --manifest-path runtime/third_party/wgpu-native/Cargo.toml`, using a separate target directory.

`ffi/webgpu-headers` contains webgpu.h, webgpu.yml and LICENSE from
`webgpu-native/webgpu-headers` commit `673658bc2bd70ec39fc55ebe6bb0173cf6d0a603`
(BSD-3-Clause). The header and schema match the v29.0.1.1 release archive.
