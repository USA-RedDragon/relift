//! The register file of a method's register window: for each slot (locals,
//! then the operand stack, then the scope stack) an 8-bit tag and a 64-bit
//! payload, then the base address and the length of the current domain
//! memory. Each window size has its own register file, made once.

use std::collections::HashMap;
use std::sync::Mutex;

use relift_ir::{Reg, RegDecl, RegFile, Width};

static FILES: Mutex<Option<HashMap<u32, RegFile>>> = Mutex::new(None);

fn leak(s: String) -> &'static str {
    Box::leak(s.into_boxed_str())
}

/// The most slots a window may have: two registers each, two more for the
/// domain memory, all numbered in 16 bits.
pub const MAX_SLOTS: u32 = (u16::MAX as u32 - 2) / 2;

/// The register file of a window of `n` slots (at most [`MAX_SLOTS`]).
pub fn window(n: u32) -> RegFile {
    let mut files = FILES.lock().unwrap_or_else(|e| e.into_inner());
    *files
        .get_or_insert_with(HashMap::new)
        .entry(n)
        .or_insert_with(|| {
            let mut d = Vec::new();
            for i in 0..n {
                d.push(RegDecl {
                    name: leak(format!("t{i}")),
                    width: Width::W8,
                });
                d.push(RegDecl {
                    name: leak(format!("p{i}")),
                    width: Width::W64,
                });
            }
            d.push(RegDecl {
                name: "dm_base",
                width: Width::W64,
            });
            d.push(RegDecl {
                name: "dm_len",
                width: Width::W32,
            });
            RegFile::new("avm2", Box::leak(d.into_boxed_slice()))
        })
}

/// The tag register of slot `i`.
pub fn tag(i: u32) -> Reg {
    Reg((2 * i) as u16)
}

/// The payload register of slot `i`.
pub fn payload(i: u32) -> Reg {
    Reg((2 * i + 1) as u16)
}

/// The domain memory's base address, in a window of `n` slots.
pub fn domain_base(n: u32) -> Reg {
    Reg((2 * n) as u16)
}

/// The domain memory's length in bytes, in a window of `n` slots.
pub fn domain_len(n: u32) -> Reg {
    Reg((2 * n + 1) as u16)
}
