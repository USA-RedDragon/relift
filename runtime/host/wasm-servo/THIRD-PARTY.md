# Servo adapter: covered source and notices

This is a scoped source-availability guide for the six local Servo patches,
not a complete dependency inventory or a guarantee of license compliance.
The adapter selects them in `runtime/host/wasm-servo/Cargo.toml`.

## Obtaining the source, including local modifications

For an executable distributed with this adapter, obtain the relift source
archive for that executable's release tag/commit from
<https://github.com/usa-reddragon/relift>. The source tree's `vendor/` directories
listed below contain the preferred source form of the local modifications,
not merely the original upstream files. Keep the executable's release identity
with these instructions. A distributor must make the corresponding covered
source available and identify the exact release/commit or accompanying source
archive; an upstream-only URL does not supply these local modifications.

The audited source snapshot is commit
`1ec60180dd398880f989e13f91be34bf5e06fe29`:
<https://github.com/usa-reddragon/relift/tree/1ec60180dd398880f989e13f91be34bf5e06fe29/vendor>.
That snapshot is not a substitute for corresponding source when later releases
change the patches. GitHub availability of a future release is not asserted here.
If distributing an adapter binary, retain a corresponding source archive with
it or verify that its exact public source link is accessible to recipients.

Each directory contains `VENDORED.md` (upstream pin, crate checksum and local
change description), `LICENSE` (complete Mozilla Public License Version 2.0),
and covered sources retaining their existing notices. Preserve all bundled
third-party notices, including BSD notices within script-bindings sources.
These covered sources and their modifications remain under MPL-2.0; relift's
MIT license does not replace their licenses. See MPL sections 3.1–3.4 in the
bundled `LICENSE` files for source/executable distribution and notice terms.

## Pinned upstream and patched paths

Upstream Servo commit: `d3c09dcb1e33f1106af961a2bb2e9db953b1edf8`
<https://github.com/servo/servo/tree/d3c09dcb1e33f1106af961a2bb2e9db953b1edf8>.
All six crate versions are 0.9.0. Original archives below are provenance for
comparison; use the relift source directories for the modified versions.

| Local modified source | Upstream directory | License |
| --- | --- | --- |
| `vendor/servo-constellation` | `components/constellation` | MPL-2.0 |
| `vendor/servo-constellation-traits` | `components/shared/constellation` | MPL-2.0 |
| `vendor/servo-net` | `components/net` | MPL-2.0 |
| `vendor/servo-net-traits` | `components/shared/net` | MPL-2.0 |
| `vendor/servo-script` | `components/script` | MPL-2.0 |
| `vendor/servo-script-bindings` | `components/script_bindings` | MPL-2.0 AND BSD-3-Clause |

Original archives (SHA-256 matches each local `VENDORED.md`):

- <https://static.crates.io/crates/servo-constellation/servo-constellation-0.9.0.crate>
  `6adad68f2692691a0e4ac3db314c3b9128aa7db3d9720974bb192d7582589323`
- <https://static.crates.io/crates/servo-constellation-traits/servo-constellation-traits-0.9.0.crate>
  `cba3350c51ef6ad4a11556194dd0f51b9386c2d5699d02c6dde061344d512bd4`
- <https://static.crates.io/crates/servo-net/servo-net-0.9.0.crate>
  `4e4a81cdfd98a2462d0aa61223048c4a33cced3839b14f63034b988c8173456f`
- <https://static.crates.io/crates/servo-net-traits/servo-net-traits-0.9.0.crate>
  `834bd68f32a2e2e0f1469062b6e9470056309fa0d8ab7b0ee9e92e40d514ebb7`
- <https://static.crates.io/crates/servo-script/servo-script-0.9.0.crate>
  `3fc8f877264cb7ff9371003223bbca36fee826d06a0c5937c930af57f3c95208`
- <https://static.crates.io/crates/servo-script-bindings/servo-script-bindings-0.9.0.crate>
  `09ad82fec7474c9eb617084276fa3e85ea10bbe33cd50e76b7c57f11b37eb423`

Other Servo and transitive components are resolved separately by the adapter's
Cargo workspace. No adapter `Cargo.lock` is tracked in the audited snapshot.
This six-patch list does not discharge their notice or source requirements;
record and review the actual linked dependency set before distribution.
