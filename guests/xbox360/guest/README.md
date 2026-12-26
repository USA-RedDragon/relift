# relift-xbox360

The Xbox 360 guest. A decrypted XEX2 (read by `relift-xbox360-formats`) is
loaded at its image base and every piece of its code is found ahead of time.
It is lifted with `relift-cpu-ppc`'s Xenon profile in the mode games run in
(MSR[SF] = 0) and emitted as C for `runtime/guests/xbox360`.

- Load: image base and entry, sections, TLS info, stack size, and the
  `xboxkrnl.exe` and `xam.xex` imports by ordinal. Thunk stubs are left out of
  the code and the runtime binds a host function to each one. Variable imports
  are slots the runtime fills with a cell address.
- Discovery roots: the entry, every `.pdata` start (each function is checked
  against its bounds), the save and restore helper entries, and code addresses
  held in data words. Calls and jump tables are followed from there by
  `relift-analyze`'s PowerPC support.
- Save and restore helpers (`src/helpers.rs`): the `__savegprlr`/`__restgprlr`,
  `__savefpr`/`__restfpr` and `__savevmx`/`__restvmx` families are found by
  their fixed word patterns and lifted as normal code. The patterns are checked
  against the Sail model's decoder.
- Nothing is interpreted. A failed lift, an unresolved computed jump or an
  instruction outside its `.pdata` bounds is listed in `Lifted`. A miss at run
  time stops with a named report.

## Test program

`tests/prog/build.sh OUT` builds `hello.c` with `start.S` and `helpers.S`
(freestanding big-endian ppc64 with clang and ld.lld, no libc) twice:
`hello-xex.elf` prints through an xboxkrnl.exe DbgPrint thunk (ordinal 3) and
`hello-linux.elf` prints through the write system call. `expected.txt` is what
`qemu-ppc64 hello-linux.elf` prints. `tests/run.rs` wraps `hello-xex.elf` as a
XEX (`src/wrap.rs`, over `synth`), then lifts, emits, compiles and runs it with
the runtime. The output must match `expected.txt`, with no dispatch miss.

```sh
cargo test -p relift-xbox360
make -C runtime BUILD=$PWD/build/rt build/rt/xbox360_tests && build/rt/xbox360_tests
```

## Reuse

The Wii U and PS3 guests' shape, `relift-analyze` and `relift-emit`, and
`cpus/ppc`'s Sail-generated Xenon profile. Kernel facts come from public
documentation; no Xenia code is used.
