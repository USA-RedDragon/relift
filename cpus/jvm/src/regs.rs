//! The register file of a method's frame: one 32-bit slot per local `l0`
//! to `lL-1`, then one per operand stack slot `s0` to `sS-1`, then the
//! 64-bit result register `res` that returns write and a call's
//! continuation reads.
//!
//! A long or double takes two slots with the low half first, in locals and
//! on the stack. Each frame shape has its own register file, made once, so
//! a method's slots are fields the C emitter keeps in locals.

use std::collections::HashMap;
use std::sync::Mutex;

use relift_ir::{Reg, RegDecl, RegFile, Width};

type Files = HashMap<(u16, u16), RegFile>;

static FILES: Mutex<Option<Files>> = Mutex::new(None);

fn leak(s: String) -> &'static str {
    Box::leak(s.into_boxed_str())
}

/// The register file of a frame of `locals` local and `stack` operand
/// slots.
pub fn frame(locals: u16, stack: u16) -> RegFile {
    let mut files = FILES.lock().unwrap_or_else(|e| e.into_inner());
    *files
        .get_or_insert_with(HashMap::new)
        .entry((locals, stack))
        .or_insert_with(|| {
            let mut d: Vec<RegDecl> = (0..locals)
                .map(|i| RegDecl {
                    name: leak(format!("l{i}")),
                    width: Width::W32,
                })
                .collect();
            d.extend((0..stack).map(|i| RegDecl {
                name: leak(format!("s{i}")),
                width: Width::W32,
            }));
            d.push(RegDecl {
                name: "res",
                width: Width::W64,
            });
            RegFile::new("jvm", Box::leak(d.into_boxed_slice()))
        })
}

/// Local `i`.
pub fn local(i: u16) -> Reg {
    Reg(i)
}

/// Operand slot `i` of a frame of `locals` locals.
pub fn stack(locals: u16, i: u16) -> Reg {
    Reg(locals + i)
}

/// The result register of a frame.
pub fn res(locals: u16, stack: u16) -> Reg {
    Reg(locals + stack)
}
