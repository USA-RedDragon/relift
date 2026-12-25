//! The opcode table `opcodes.tsv`, written by `RELIFT_BLESS=1 cargo test
//! --test census`: every opcode 0x00 to 0xc9 and every wide form with its
//! name and status. `lifted` runs entirely in the IR; `resolved` touches
//! objects through what the resolver gave (a field load or store, a call,
//! or an `rl_j_*` runtime call); `refused` decodes but is outside CLDC;
//! `prefix` is `wide`, which only modifies the next opcode.

use relift_cpu_jvm::{
    Const, Frame, InitAt, Invoke, LiftError, Link, Pool, Resolver, Sig, StaticField, Target, Type,
    decode, lift,
};
use relift_ir::{Flow, Op};

struct All;

impl Pool for All {
    fn constant(&self, i: u16) -> Option<Const> {
        Some(if i == 2 {
            Const::Long(5)
        } else {
            Const::Int(7)
        })
    }
    fn field_type(&self, _i: u16) -> Option<Type> {
        Some(Type::Int)
    }
    fn method_sig(&self, _i: u16) -> Option<Sig> {
        Some(Sig {
            args: 1,
            ret: Type::Int,
        })
    }
}

impl Resolver for All {
    fn class(&self, _i: u16) -> Result<u32, Link> {
        Ok(1)
    }
    fn array_class(&self, _i: u16) -> Result<u32, Link> {
        Ok(2)
    }
    fn primitive_array(&self, _t: u8) -> Result<u32, Link> {
        Ok(3)
    }
    fn instance_field(&self, _i: u16) -> Result<u32, Link> {
        Ok(8)
    }
    fn static_field(&self, _i: u16) -> Result<StaticField, Link> {
        Ok(StaticField {
            addr: 0x1000,
            init: None,
        })
    }
    fn method(&self, _k: Invoke, _i: u16) -> Result<Target, Link> {
        Ok(Target::Direct(0x9000))
    }
    fn string(&self, _i: u16) -> Result<u32, Link> {
        Ok(4)
    }
    fn init(&self, _at: InitAt, _i: u16) -> Option<u32> {
        None
    }
}

fn status(code: &[u8]) -> Result<(&'static str, &'static str), String> {
    let i = decode(code, 0, Some(&All)).map_err(|e| e.to_string())?;
    let frame = Frame {
        locals: 300,
        stack: 8,
    };
    let s = match lift(code, 0, 0x1000, frame, 4, &All) {
        Err(LiftError::Refused(_)) => "refused",
        Err(e) => return Err(format!("{}: {e}", i.name)),
        Ok(l) => {
            let obj = matches!(l.block.exit.flow, Flow::Call { .. })
                || l.block.insts.iter().any(|x| match &x.op {
                    Op::Intrinsic(c) => {
                        !matches!(c.name, "rl_j_frem" | "rl_j_drem" | "rl_j_pending")
                    }
                    Op::Load { .. } | Op::Store { .. } => true,
                    _ => false,
                });
            if obj { "resolved" } else { "lifted" }
        }
    };
    Ok((i.name, s))
}

#[test]
fn the_census_is_current() {
    let mut out = String::from(
        "# title: JVM opcodes of the Sail model and how each lifts\n\
         # source: The Java Virtual Machine Specification, Java SE 25 Edition, chapters 6 and 7, https://docs.oracle.com/javase/specs/jvms/se25/html/ (retrieved 2026-12-25)\n\
         # opcode\tname\tstatus\n",
    );
    let mut counts = std::collections::BTreeMap::new();
    let mut row = |id: String, name: &str, status: &'static str| {
        *counts.entry(status).or_insert(0) += 1;
        out.push_str(&format!("{id}\t{name}\t{status}\n"));
    };
    for op in 0..=0xc9u8 {
        if op == 0xc4 {
            row("0xc4".into(), "wide", "prefix");
            continue;
        }
        let mut code = vec![0u8; 48];
        code[0] = op;
        code[1..5].copy_from_slice(&[1, 1, 1, 1]);
        if op == 0x14 {
            code[1..3].copy_from_slice(&[0, 2]);
        }
        let (name, s) = status(&code).unwrap_or_else(|e| panic!("{op:#04x}: {e}"));
        row(format!("{op:#04x}"), name, s);
    }
    for m in 0..=255u8 {
        let mut code = vec![0u8; 16];
        code[..6].copy_from_slice(&[0xc4, m, 0, 1, 0, 1]);
        if let Ok((name, s)) = status(&code) {
            row(format!("0xc4{m:02x}"), name, s);
        }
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
