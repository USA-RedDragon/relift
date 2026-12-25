# guests/flash

The Flash (SWF) guest. Ruffle (MIT OR Apache-2.0) is reused for the SWF format now and for the player later; the plan is `.work/design/570-flash-plan.md` in the lane tree.

| Crate | Folder | Does |
|---|---|---|
| `relift-flash-formats` | `formats` | Decompresses a SWF (FWS, CWS, ZWS) with Ruffle's `swf` crate and walks the root timeline and every sprite into AVM1 action blocks with the frame, init, clip event or button that owns them, ABC files from `DoAbc` and `DoAbc2`, binary data with the SWFs embedded in it, imports, exports and symbol classes; `census` counts the code and the features that load code at run time |

```sh
cargo test -p relift-flash-formats
cargo run -p relift-flash-formats --example census -- movies/
```
