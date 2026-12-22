# Why the runtime is C

Lifted C includes the runtime's ABI headers. Guest memory access, floating-point operations and other frequent operations use inline helpers, so the host compiler can optimize them together with the surrounding lifted code. Moving these helpers behind a separate library would turn them into calls unless both compilers could reliably share an LTO format across all supported targets.

Lifted code, the runtime and fault handlers also share fixed layouts such as `rl_ctx`. The [ABI contract](../abi.md) describes which state each side reads and writes. A Rust implementation would still need unsafe code at this boundary: guest addresses and register state are not ordinary Rust-owned values.

Building the C runtime in the same graph also keeps the runtime objects and lifted code on the same host compiler, target and CPU settings. Rust remains useful for components that have their own state behind a narrow C interface, such as the Game Boy device library. For those components, the ownership checks can help without moving the inline ABI helpers out of the lifted code.
