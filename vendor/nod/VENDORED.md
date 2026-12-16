# nod: GameCube and plaintext Wii payloads

Based on the published `nod` 2.0.0-alpha.9 crate from
[encounter/nod](https://github.com/encounter/nod/tree/6a54b418e541ce5eeb364399116afd6e47b817bb/nod).
The crate archive's SHA-256 is `723ec13ab97a15a518af1b01476a033a4b66935e5222bfa48ecc9e50b8030b33`.
`LICENSE-MIT` and `LICENSE-APACHE` are from the repository root at that
revision (MIT OR Apache-2.0). The upstream README describes the original
crate, not the reduced feature set here.

The workspace pins this version and overrides it via `[patch.crates-io]`.
Do **not** replace this directory with an unmodified registry checkout:
the release contains Wii key material and handles Wii partitions while
opening an image, before the caller can inspect the console type.

Local changes relative to the published crate:

- `Cargo.toml`: use the normalized manifest without its generated preamble;
  remove AES, CBC, block padding and crypto-common dependencies. Make the
  moving average dependency conditional on its only user, threading. Omit the
  crate-local lockfile, original manifest and registry metadata.
- `src/lib.rs`: identify this build and remove NFS from the list of readers.
- `src/build/mod.rs`, `src/disc/mod.rs`, `src/io/mod.rs`, `src/util/mod.rs`:
  omit the Wii builder, partition hash implementation, NFS reader and AES
  implementation. Remove the unused division helper and imports.
- `src/common.rs`, `src/disc/wii.rs`: retain only the passive metadata
  layouts and constants needed by shared APIs. Remove key tables, issuers,
  key types and fields, ticket processing, partition tables, reader and
  verification code. Reserved bytes preserve on-disk layout.
- `src/disc/reader.rs`: reject Wii magic before region or partition access,
  including dual-magic images. Remove Wii metadata loading, alternate
  headers, partition selection and Wii size estimation. Keep the GameCube
  mini-DVD size fallback for containers without a reported length.
- `src/disc/direct.rs`, `src/disc/preloader.rs`, `src/disc/writer.rs`:
  keep raw-sector and GameCube paths only. Remove partition loading,
  cryptographic operations, hash rebuilding and Wii block processing.
- `src/io/block.rs`, `src/io/split.rs`: reject NFS for both entry points;
  remove partition and NFS helpers. Reject zero block sizes before sector
  arithmetic (a truncated GCZ header exposed division by zero).
- `src/io/wia.rs`: keep the raw disc constructor GameCube-only. Remove partition key handling,
  partition processing in the writer and associated imports. Preserve the
  wire layout and empty partition hash for GameCube WIA/RVZ.

- `src/read.rs`, `src/io/wia/partition.rs`, `src/io/wia.rs`: expose a
  separate `WiiPartition::open` reader for WIA/RVZ only. Check the descriptor
  hash, clear reserved bytes before retaining descriptors, find DATA from
  the raw partition table, and stream the stored 0x7c00-byte sector payloads
  through the existing group decoder. No key lookup, decryption, hash
  regeneration or Wii writer. Bound descriptors and check exception padding
  and packed literal lengths before consuming them.

Run `cargo test --locked -p relift --test e2e_gc` for generated WIA/RVZ
fixtures and the binary key scan. Run `cargo test --locked -p relift-gc-formats` from the workspace root.
The constructor regression uses an in-memory image with Wii magic and no
region data; it must return the disabled-console error, not an I/O error.
