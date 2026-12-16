# servo-script 0.9.0

[Servo source](https://github.com/servo/servo/tree/d3c09dcb1e33f1106af961a2bb2e9db953b1edf8/components/script)
from the [crates.io release](https://static.crates.io/crates/servo-script/servo-script-0.9.0.crate).
SHA-256: `3fc8f877264cb7ff9371003223bbca36fee826d06a0c5937c930af57f3c95208`.

License: `MPL-2.0`. Keep covered sources and changes available under MPL-2.0;
see LICENSE. Preserve all bundled third-party notices.

Compute isolation before creating a realm, propagate it to dedicated workers, and keep SpiderMonkey shared clones local to their cluster.

Report module evaluation errors on promise rejection instead of treating a
pending top-level await as a synchronous failure. Regression page:
`runtime/host/wasm-servo/tests/module-evaluation.html` (title must be PASS).

Selected by `runtime/host/wasm-servo/Cargo.toml`. Rebase changes onto the
verified crate archive when updating all six patches together. Re-run the
isolation and worker structured clone tests before changing versions.
