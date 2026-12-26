# objc2-foundation 0.2.2

- Source: <https://static.crates.io/crates/objc2-foundation/objc2-foundation-0.2.2.crate>
- Source archive SHA-256: `0ee638a5da3799329310ad4cfa62fbf045d5f56e3ef5ba4149e7452dcf89d5a8`
- Source revision: `e282618be4c3a3b9542957e0c8540e9588472ce8` (`framework-crates/objc2-foundation`, from the archive's `.cargo_vcs_info.json`)
- MIT license: exact bytes from [upstream's root `LICENSE.txt`](https://raw.githubusercontent.com/madsmtm/objc2/e282618be4c3a3b9542957e0c8540e9588472ce8/LICENSE.txt), which the published crate omits. SHA-256: `e353f37b12aefbb9f9b29490e837cfee05d9bda70804b3562839a3285c1df1e5`.

Kept the normalized manifest, source, examples (also used by rustdoc), README, and Cargo VCS metadata. All 168 files in `src/generated/` (50,352 lines) are unmodified. Local changes are limited to `Cargo.toml` and `src/thread.rs`: keep the public `dispatch` feature and replace its unmaintained backend with `dispatch2` 0.3.1. Calls already on the main thread still run inline. Off-thread calls synchronously fill a result slot on the main queue; as before, panics cannot unwind through the dispatch callback's C ABI.
