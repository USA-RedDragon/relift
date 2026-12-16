# servo-script-bindings 0.9.0

[Servo source](https://github.com/servo/servo/tree/d3c09dcb1e33f1106af961a2bb2e9db953b1edf8/components/script_bindings)
from the [crates.io release](https://static.crates.io/crates/servo-script-bindings/servo-script-bindings-0.9.0.crate).
SHA-256: `09ad82fec7474c9eb617084276fa3e85ea10bbe33cd50e76b7c57f11b37eb423`.

License: `MPL-2.0 AND BSD-3-Clause`. Keep covered sources and changes available under MPL-2.0;
see LICENSE. Preserve all bundled third-party notices.

Generate the isolation API and select shared memory constructor exposure per realm. The optional host initializer is a separate relift extension, not web policy.

Selected by `runtime/host/wasm-servo/Cargo.toml`. Rebase changes onto the
verified crate archive when updating all six patches together. Re-run the
isolation and worker structured clone tests before changing versions.
