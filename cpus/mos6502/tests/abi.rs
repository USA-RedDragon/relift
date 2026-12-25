//! The register slots against the runtime's context
//! (`runtime/cpus/mos6502/include/relift/mos6502/abi.h`): every slot's home
//! is a field of `struct rl_ctx` whose C type has the slot's width, and the
//! fields come in the order of the slots, at the offsets the header's
//! static asserts pin.

use relift_cpu_mos6502::{Mos6502, regs};
use relift_guest::{Frontend, Home};
use relift_ir::{IoMap, Width};

fn header() -> String {
    let p = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../runtime/cpus/mos6502/include/relift/mos6502/abi.h"
    );
    std::fs::read_to_string(p).expect("reads abi.h")
}

/// The fields of `struct rl_ctx` in order: name and size in bytes.
fn fields(h: &str) -> Vec<(String, usize)> {
    let start = h.find("struct rl_ctx {").expect("struct rl_ctx");
    let body = &h[start..h[start..].find("\n};").expect("end of struct") + start];
    let mut out = Vec::new();
    for line in body.lines().skip(1) {
        let line = line.trim();
        if line.starts_with("/**") || line.starts_with('*') || line.is_empty() {
            continue;
        }
        let Some(decl) = line.strip_suffix(';') else {
            continue;
        };
        let (ty, names) = decl.split_once(' ').expect("a declaration");
        let size = match ty {
            "uint8_t" => 1,
            "uint16_t" => 2,
            "uint32_t" => 4,
            _ => 0,
        };
        for n in names.split(',') {
            out.push((n.trim().to_string(), size));
        }
    }
    out
}

fn offsets(h: &str) -> Vec<(String, usize)> {
    h.lines()
        .filter_map(|l| {
            let rest = l.strip_prefix("_Static_assert(offsetof(rl_ctx, ")?;
            let (name, rest) = rest.split_once(')')?;
            let n = rest.trim_start_matches(" == ").split(',').next()?;
            Some((name.to_string(), n.trim().parse().ok()?))
        })
        .collect()
}

#[test]
fn every_slot_is_a_context_field_in_the_model_order() {
    let h = header();
    let fields = fields(&h);
    let fe = Mos6502::new(IoMap::memory());
    let mut at = 0usize;
    let mut offset = 0usize;
    let pinned = offsets(&h);
    for (i, d) in regs::DECLS.iter().enumerate() {
        let Home::Field(lv) = fe.home(relift_ir::Reg(i as u16)) else {
            panic!("{} has no field home", d.name);
        };
        let name = lv.strip_prefix("c->").expect("a context field");
        let size = match d.width {
            Width::W1 | Width::W8 => 1,
            Width::W16 => 2,
            w => panic!("{} has width {w:?}", d.name),
        };
        let (pos, (_, fsize)) = fields
            .iter()
            .enumerate()
            .skip(at)
            .find(|(_, (n, _))| n == name)
            .unwrap_or_else(|| {
                panic!(
                    "{name} ({}) is not a field after the slot before it",
                    d.name
                )
            });
        assert_eq!(*fsize, size, "{name}");
        for (_, s) in &fields[at..pos] {
            offset += s;
        }
        offset = offset.next_multiple_of(size);
        if let Some((_, o)) = pinned.iter().find(|(n, _)| n == name) {
            assert_eq!(*o, offset, "{name}");
        }
        offset += size;
        at = pos + 1;
    }
    assert_eq!(at, fields.iter().position(|(n, _)| n == "state").unwrap());
}
