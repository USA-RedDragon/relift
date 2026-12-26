# Vectrex

The CLI imports `.vec` cartridges and lifts their 6809 code to native or WASI programs; Linux, Wasmtime, and Chromium runs are verified with synthetic cartridges. Vector style defaults to Glow and can be changed to Sharp or Phosphor. System ROM code is lifted only when the user supplies it; otherwise transfers into it stop with a diagnostic.
