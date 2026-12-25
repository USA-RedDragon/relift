//! The register slots against the runtime's context
//! (`runtime/cpus/w65c816/include/relift/w65c816/abi.h`): every slot's home
//! is a field of `struct rl_ctx` whose C type holds the slot's width, and the
//! fields come in the order of the slots, at the offsets the header's
//! static asserts pin.

use relift_cpu_w65c816::{W65c816, regs};
use relift_guest::{Frontend, Home};
use relift_ir::{IoMap, Reg, Width};

fn header() -> String {
    let p = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../runtime/cpus/w65c816/include/relift/w65c816/abi.h"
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
    let fe = W65c816::new(IoMap::memory());
    let mut at = 0usize;
    let mut offset = 0usize;
    let pinned = offsets(&h);
    for (i, d) in regs::DECLS.iter().enumerate() {
        let Home::Field(lv) = fe.home(Reg(i as u16)) else {
            panic!("{} has no field home", d.name);
        };
        let name = lv.strip_prefix("c->").expect("a context field");
        let size = match d.width.bits() {
            1..=8 => 1,
            9..=16 => 2,
            17..=32 => 4,
            _ => panic!("{} has width {:?}", d.name, d.width),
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

#[test]
fn the_pc_slot_is_the_entry_return_address_not_the_dispatch_target() {
    let fe = W65c816::new(IoMap::memory());
    assert_eq!(fe.home(regs::PC), Home::Field("c->ret".to_string()));
    assert_eq!(regs::DECLS[regs::PC.index()].width, Width::new(24));
}

#[test]
fn the_header_constants_match_the_lifter() {
    let h = header();
    let def = |name: &str| -> String {
        let l = h
            .lines()
            .find(|l| l.starts_with(&format!("#define {name} ")))
            .unwrap_or_else(|| panic!("{name}"));
        l[format!("#define {name} ").len()..].trim().to_string()
    };
    assert_eq!(relift_cpu_w65c816::MODE_SHIFT, 24);
    assert_eq!(def("RL_W65C816_MODE_SHIFT"), "24u");
    assert_eq!(relift_cpu_w65c816::MODE_SET, 8 << 24);
    assert_eq!(def("RL_W65C816_MODE_SET"), "(8u << RL_W65C816_MODE_SHIFT)");
    assert_eq!(relift_cpu_w65c816::ENTRY, 1 << 28);
    assert_eq!(def("RL_W65C816_ENTRY"), "(1u << 28)");
    use relift_cpu_w65c816::Entry;
    assert_eq!(
        def("RL_W65C816_ENTRY_IRQ"),
        format!("{}u", Entry::Irq as u8)
    );
    assert_eq!(
        def("RL_W65C816_ENTRY_NMI"),
        format!("{}u", Entry::Nmi as u8)
    );
    assert_eq!(
        def("RL_W65C816_ENTRY_ABORT"),
        format!("{}u", Entry::Abort as u8)
    );
    assert_eq!(
        def("RL_W65C816_ENTRY_RESET"),
        format!("{}u", Entry::Reset as u8)
    );
    assert_eq!(
        def("RL_W65C816_EMULATION"),
        format!("{}u", relift_cpu_w65c816::Mode::EMULATION.bits())
    );
}
