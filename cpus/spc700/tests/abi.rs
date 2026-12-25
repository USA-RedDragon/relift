//! The register slots against the runtime's context
//! (`runtime/cpus/spc700/include/relift/spc700/abi.h`): every slot's home
//! is a field of `struct rl_ctx` whose C type holds the slot's width, and the
//! fields come in the order of the slots, at the offsets the header's
//! static asserts pin. SLEEP and STOP become calls into the layer with the
//! instruction's address.

use relift_cpu_spc700::{Options, SLEEP, STOP, Spc700, lift_bytes, regs};
use relift_guest::{Frontend, Home};
use relift_ir::{IoMap, Op, Reg};

fn header() -> String {
    let p = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../runtime/cpus/spc700/include/relift/spc700/abi.h"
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
    let fe = Spc700::new(IoMap::memory());
    let pinned = offsets(&h);
    let mut at = 0usize;
    let mut offset = 0usize;
    for (i, d) in regs::DECLS.iter().enumerate() {
        let Home::Field(lv) = fe.home(Reg(i as u16)) else {
            panic!("{} has no field home", d.name);
        };
        let name = lv.strip_prefix("c->").expect("a context field");
        assert!(d.width.bits() <= 8, "{} is a byte slot", d.name);
        let (pos, (_, fsize)) = fields
            .iter()
            .enumerate()
            .skip(at)
            .find(|(_, (n, _))| n == name)
            .unwrap_or_else(|| panic!("{name} is not a field after the slot before it"));
        assert_eq!(*fsize, 1, "{name}");
        for (_, s) in &fields[at..pos] {
            offset += s;
        }
        let (_, o) = pinned
            .iter()
            .find(|(n, _)| n == name)
            .unwrap_or_else(|| panic!("{name} has a pinned offset"));
        assert_eq!(*o, offset, "{name}");
        offset += 1;
        at = pos + 1;
    }
    assert_eq!(at, fields.iter().position(|(n, _)| n == "state").unwrap());
}

#[test]
fn sleep_and_stop_call_the_layer_with_their_address() {
    let fe = Spc700::new(IoMap::memory());
    for (op, name, call) in [
        (0xEFu8, SLEEP, "rl_spc700_sleep"),
        (0xFF, STOP, "rl_spc700_stop"),
    ] {
        let l = lift_bytes(&[op, 0, 0], 0x1234, &Options::new(IoMap::memory())).expect("lifts");
        let args = l
            .block
            .insts
            .iter()
            .find_map(|i| match &i.op {
                Op::Intrinsic(c) if c.name == name => Some(c.args.clone()),
                _ => None,
            })
            .expect("the halt intrinsic");
        assert_eq!(args.len(), 1);
        assert!(matches!(
            l.block.insts[args[0].index()].op,
            Op::Const(k) if k.get() == 0x1234
        ));
        assert_eq!(
            fe.intrinsic(name, &["UINT16_C(0x1234)".to_string()]),
            Some(format!("{call}(c, mem, UINT16_C(0x1234))"))
        );
        assert!(h_declares(call));
    }
}

fn h_declares(call: &str) -> bool {
    header().contains(&format!(
        "RL_RUNTIME_API void {call}(rl_ctx *c, uint8_t *mem, uint16_t pc);"
    ))
}

#[test]
fn the_header_names_the_brk_vector_and_the_halt_round() {
    let h = header();
    assert!(h.contains("#define RL_SPC700_BRK_VECTOR 0xFFDEu"));
    assert!(h.contains("#define RL_SPC700_HALT_ROUND 2u"));
    let l = lift_bytes(&[0x0F, 0, 0], 0x0300, &Options::new(IoMap::memory())).expect("BRK lifts");
    let reads_vector = l.block.insts.iter().any(|i| {
        matches!(&i.op, Op::IoLoad { addr, .. } | Op::Load { addr, .. }
            if matches!(l.block.insts[addr.index()].op, Op::Const(k) if k.get() == 0xFFDE))
    });
    assert!(reads_vector, "BRK reads its vector at 0xFFDE");
}
