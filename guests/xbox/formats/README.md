# relift-xbox-formats

Readers for original-Xbox files: the XBE executable (`xbe`) and the XDVDFS
disc file system of XISO and redump images (`xdvdfs`). Both are relift's own
code with no dependencies.

## Reuse check (2026-12-22)

- `xdvdfs` 0.8.3 (antangelo, MIT, last release 2024-11): a good reader and
  writer, but not used. Its directory walks keep no visited set, so a crafted
  cyclic tree loops forever while its stack grows; `read_data_all` allocates
  the full entry size up front; a sync build pulls `ciso`, and every build
  pulls `bincode` 1 (unmaintained), `async-trait`, `maybe-async`,
  `proc-bitfield`, `serde-big-array` and `encoding_rs` for a few hundred lines
  of reading. Our reader bounds depth, skips revisited tables and streams
  extraction in 64 KiB chunks. Its redump offsets (XGD1/2/3) match ours.
- `xbe` 0.1.1 (jonas-schievink, CC0-1.0, last release 2018): not used. Its
  certificate type parses and exposes the LAN, signature and alternate
  signature keys, and it is unmaintained.

## Rules

- Never parse, store or expose the XBE certificate signature, LAN or
  alternate signature keys; the parser skips those bytes.
- Never verify digests or signatures.
- Read decrypted, extracted inputs only.
