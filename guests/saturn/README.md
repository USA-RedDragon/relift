# guests/saturn

The Sega Saturn guest, disc import first.

| Crate | Folder | Does |
|---|---|---|
| `relift-saturn-formats` | `formats` | ISO, BIN/CUE and raw sector readers, the track table and TOC, the IP.BIN system header, the ISO 9660 tree and the 1st read file |
| `relift-saturn-tools` | `tools` | `relift-saturn`: header, tracks, `files` and `extract` |

CUE sheets are read by the `rcue` crate (MIT) and the ISO 9660 tree by the `iso9660` crate (MIT OR Apache-2.0) over our 2048-byte sector reader; both build for `wasm32-wasip1`.

```sh
cargo build --release -p relift-saturn-tools
cargo test -p relift-saturn-formats -p relift-saturn-tools
relift-saturn disc.cue
relift-saturn --json disc.cue
relift-saturn files disc.cue
relift-saturn extract disc.cue first-read -o 1st.bin
```

Tests build their input with `synth`; no game data is used. CHD is not read.
