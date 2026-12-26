# relift-xbox360-formats

Reads Xbox 360 executables: the XEX2 container (headers, optional headers,
security info and page descriptors, import libraries, resources, execution
info, TLS, basic compression) and the big-endian PowerPC PE basefile inside it
(sections, `.pdata` function table, import records as thunks and variables).
`synth` builds synthetic XEX2 files for tests, including from a big-endian
ppc64 ELF.

## Decrypted inputs only

relift reads only decrypted inputs. Encryption must be none and compression
none or basic. Encrypted, LZX and delta files are refused with an error that
says the XEX must be decrypted and decompressed first by an outside tool. This
crate has no cryptography, no key material and no LZX.

## Reuse

- `xex2` (landaire/acceleration, MIT OR Apache-2.0) was rejected as a
  dependency: it requires `xecrypt`, whose `keys.rs` carries console key
  material, and relift never ships console crypto or keys. It is used only as
  an outside oracle (a cross-check outside the workspace) and read for format
  facts; no code is copied.
- `xenon_types` (MIT OR Apache-2.0, no crypto) was considered. Not used: it
  adds a dependency for little more than a version word and ID newtypes, while
  this crate keeps plain `u32`/small structs with no extra dependencies.

## Tests

`cargo test -p relift-xbox360-formats`
