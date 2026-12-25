//! The register file of a method's frame: one 32-bit slot per Dalvik
//! register `v0` to `vN-1`, then the 64-bit result register `res` that
//! `move-result` reads and invokes and returns write.
//!
//! A wide value is the pair `vN`, `vN+1` with the low half in `vN`, as the
//! bytecode defines it. Each frame size has its own register file, made
//! once, so a method's registers are slots the C emitter keeps in locals.

use std::collections::HashMap;
use std::sync::Mutex;

use relift_ir::{Reg, RegDecl, RegFile, Width};

static FILES: Mutex<Option<HashMap<u16, RegFile>>> = Mutex::new(None);

fn leak(s: String) -> &'static str {
    Box::leak(s.into_boxed_str())
}

/// The register file of a frame of `n` registers.
pub fn frame(n: u16) -> RegFile {
    let mut files = FILES.lock().unwrap_or_else(|e| e.into_inner());
    *files
        .get_or_insert_with(HashMap::new)
        .entry(n)
        .or_insert_with(|| {
            let mut d: Vec<RegDecl> = (0..n)
                .map(|i| RegDecl {
                    name: leak(format!("v{i}")),
                    width: Width::W32,
                })
                .collect();
            d.push(RegDecl {
                name: "res",
                width: Width::W64,
            });
            RegFile::new("dalvik", Box::leak(d.into_boxed_slice()))
        })
}

/// Register `vi`.
pub fn v(i: u16) -> Reg {
    Reg(i)
}

/// The result register of a frame of `n` registers.
pub fn res(n: u16) -> Reg {
    Reg(n)
}
