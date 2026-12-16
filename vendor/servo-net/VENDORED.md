# servo-net 0.9.0

[Servo source](https://github.com/servo/servo/tree/d3c09dcb1e33f1106af961a2bb2e9db953b1edf8/components/net)
from the [crates.io release](https://static.crates.io/crates/servo-net/servo-net-0.9.0.crate).
SHA-256: `4e4a81cdfd98a2462d0aa61223048c4a33cced3839b14f63034b988c8173456f`.

License: `MPL-2.0`. Keep covered sources and changes available under MPL-2.0;
see LICENSE. Preserve all bundled third-party notices.

Enforce credentialless for opaque cross-origin subresource requests, including redirects.

Selected by `runtime/host/wasm-servo/Cargo.toml`. Rebase changes onto the
verified crate archive when updating all six patches together. Re-run the
isolation and worker structured clone tests before changing versions.
