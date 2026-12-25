# relift-vita-nids

NID names for the PS Vita: a library NID gives its name and kernel flag, a
function or variable NID inside a library gives its name, and a name gives
its NID. The tables come from the vita-headers NID database (MIT,
`NOTICE-vita-headers`, pinned at c00157c2abd6dfa05c126e7f2f4efb29e8431ba6):
every user-mode and kernel library of firmware 3.60, plus the kernel
libraries of 3.63 (their NIDs differ, so both stay).

`src/generated.rs` is committed, sorted and marked generated. Regenerate it
by hand:

```text
guests/vita/nids/gen/fetch.sh DEST
guests/vita/nids/gen/regen.sh DEST/db
```

`fetch.sh` downloads each file and checks it against `gen/sources.txt`.
No YAML is read at run time and no dependency is needed.
