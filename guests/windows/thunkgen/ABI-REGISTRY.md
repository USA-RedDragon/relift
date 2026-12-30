# Win32 ABI registry

`data/win32-abi.tsv` is generated from the checksum-pinned `Windows.Win32.winmd`
listed in `winmd.toml`. Do not commit the metadata input. See
`NOTICE-windows-rs` for the source license.

```sh
cargo run -p relift-windows-thunkgen -- --winmd /path/to/Windows.Win32.winmd \
  --config guests/windows/thunkgen/winmd.toml \
  --out runtime/guests/windows/gen/win32-callbacks.txt \
  --abi-out guests/windows/thunkgen/data/win32-abi.tsv
```

Rows use lowercase DLL names and case-sensitive export names. `fixed` and
`variadic` rows list the fixed parameter count, the return type and ordered
argument types. `iN`, `fN`, `ptr8`, and `fn8` are integer, float, data pointer
and function pointer types of the given byte widths. `sN/A{offset:type,…}`
represents an aggregate with size `N`, byte alignment `A` and its member
layouts. `aN[type]` is an array of `N` elements. Callback columns retain
legacy metadata positions, including x86-64 structure member offsets. `-`
means that the metadata reports no callback positions.

The registry covers signatures described for both Windows x86-64 and ARM64.
Architecture-specific or conflicting declarations are `unsupported`, with a
reason. An absent DLL/export is unknown, not an empty signature. A variadic
row only describes the fixed portion of the call; it cannot tell a thunk how
many additional arguments a caller actually passed. This generator does not
change the runtime or enable any new calls.

`signature::lookup` takes the table text and an observed argument count. It
returns `None` for unknown or unsupported exports, mismatched fixed arity or
an incomplete prefix. For variadic calls, `untyped_tail` is `Some(n)` even
when `n` is zero. The caller must supply the types of those `n` arguments;
the registry never guesses them.
