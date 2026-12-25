//! The opcode table `opcodes.tsv`, written by `RELIFT_BLESS=1 cargo test
//! --test census`: every one of the 256 opcodes with its name and status.
//! `lifted` runs entirely in the IR; `primitive` calls a runtime primitive
//! of the object model (`rl_j_*` or `rl_dvk_*`); `payload` is data; `undefined` is no
//! instruction and never lifts.

use relift_cpu_dalvik::{LiftError, decode, lift};
use relift_ir::Op;

#[test]
fn the_census_is_current() {
    let mut out = String::from(
        "# title: Dalvik opcodes of the Sail model and how each lifts\n\
         # source: https://source.android.com/docs/core/runtime/dalvik-bytecode and https://source.android.com/docs/core/runtime/instruction-formats (retrieved 2026-12-24)\n\
         # opcode\tname\tstatus\n",
    );
    let mut counts = std::collections::BTreeMap::new();
    let mut rows: Vec<(u16, &str)> = (0..=255u16).map(|o| (o, "")).collect();
    rows.splice(1..1, [(0x0100, ""), (0x0200, ""), (0x0300, "")]);
    for (w, _) in rows {
        let code = [w, 0, 0, 0, 0, 0, 0, 0];
        let (name, status) = match decode(&code, 0) {
            Err(_) => ("-", "undefined"),
            Ok(i) => {
                let status = match lift(&code, 0, 0x1000, 256) {
                    Err(LiftError::Payload) => "payload",
                    Err(e) => panic!("{w:#06x} {}: {e}", i.name),
                    Ok(l) => {
                        let prim = l.block.insts.iter().any(|x| {
                            matches!(&x.op, Op::Intrinsic(c)
                                if c.name.starts_with("rl_")
                                    && !matches!(c.name, "rl_j_frem" | "rl_j_drem"))
                        });
                        if prim { "primitive" } else { "lifted" }
                    }
                };
                (i.name, status)
            }
        };
        *counts.entry(status).or_insert(0) += 1;
        out.push_str(&format!("{w:#06x}\t{name}\t{status}\n"));
    }
    for (k, v) in &counts {
        out.push_str(&format!("# {k}\t{v}\n"));
    }
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/opcodes.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
