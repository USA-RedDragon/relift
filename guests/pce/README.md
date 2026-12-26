# guests/pce

The PC Engine / TurboGrafx-16 format and code discovery crates. They read `.pce` and `.sgx` HuCard images and find their code; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-pce-formats` | `formats` | Copier header, bit-reversed dumps, 8 KiB bank map and mirroring, the 2.5 MiB SF2 mapper, SuperGrafx flag, system card size check |
| `relift-pce-analyze` | `analyze` | Code discovery over the HuC6280's MPR-banked 21-bit physical space: MPRs tracked through `TAM`, the five interrupt vectors, the SF2 window, bounded `JMP (abs,X)` tables, code in work RAM; misses are reported, never guessed |
| `relift-pce-tools` | `tools` | `relift-pcerom`: `info` prints the result as text or JSON; `syscard` checks a system card size |

A 512-byte copier header is skipped. A bit-reversed dump is found from the five vectors at the end of the first bank (they must point into `$E000-$FFFF` in the right bit order, otherwise the result is `ambiguous`); `--bits` overrides it. Sizes that are not a power of two mirror their last block. The 2.5 MiB image uses the Street Fighter II style mapper: a 512 KiB window picked by writes to `$1FF0-$1FF3`. A `.sgx` file or `--console supergrafx` marks a SuperGrafx card. System cards are supplied by the user; only their size is checked.

```sh
cargo test -p relift-pce-formats -p relift-pce-tools -p relift-pce-analyze
relift-pcerom info game.pce
relift-pcerom info --bits reversed --json game.bin
relift-pcerom syscard syscard3.pce
```

Tests build their input with `synth`; no game data is used.
