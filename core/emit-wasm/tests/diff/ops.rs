//! The shared check of `relift-emit-check` on WebAssembly: each batch of
//! blocks is one step-mode module, run in wasmtime.

use std::collections::BTreeMap;

pub use relift_emit_check::ops::file;
use relift_emit_check::ops::{CONST, INTRINSICS, wanted_shapes};
use relift_emit_check::{Input, Mix, Printer, Profile, Sizes, Snap, check};
use relift_emit_wasm::{Exits, Function, Insn, Intrinsic, Options, ctx, emit};
use relift_ir::interp::Monitor;
use relift_ir::{Block, Reg};
use wasmtime::Engine;

use crate::support::{
    Bytes, CTX, FIRST_SLOT, Rig, WINDOW, ctx_u64, engine, get_reg, put_reg, scale,
};

/// How the test intrinsics are carried: the hashing ones and `t.effect`
/// are imports, `t.const` and `t.nop` inline.
pub fn intrinsics() -> BTreeMap<String, Intrinsic> {
    let mut m: BTreeMap<String, Intrinsic> = INTRINSICS
        .iter()
        .map(|n| ((*n).to_string(), Intrinsic::Import))
        .collect();
    m.insert("t.const".into(), Intrinsic::Const(CONST));
    m.insert("t.nop".into(), Intrinsic::Nop);
    m
}

/// Emits `blocks` as one step-mode module, one function `f<i>` each.
pub fn module(blocks: &[Block], opts: &Options) -> relift_emit_wasm::Output {
    let fns: Vec<Function<'_>> = blocks
        .iter()
        .enumerate()
        .map(|(i, b)| Function {
            entry: b.pc,
            bank: None,
            name: format!("f{i}"),
            insts: [(b.pc, Insn::Lifted { block: b, raw: 0 })]
                .into_iter()
                .collect(),
            tables: BTreeMap::new(),
        })
        .collect();
    emit(&fns, opts)
}

pub fn step_options() -> Options {
    Options {
        exits: Exits::Step,
        table_base: FIRST_SLOT,
        memory_pages: crate::support::PAGES,
        intrinsics: intrinsics(),
        export: true,
        ..Options::default()
    }
}

/// The WebAssembly emitter in step mode, which expresses every operation.
pub(super) struct Wasm {
    engine: Engine,
    profile: Profile,
}

impl Wasm {
    pub(super) fn new() -> Self {
        Self::with_profile(Profile::ALL)
    }

    fn with_profile(profile: Profile) -> Self {
        Self {
            engine: engine(true),
            profile,
        }
    }
}

impl Printer for Wasm {
    fn profile(&self) -> Profile {
        self.profile
    }

    fn run(&mut self, blocks: &[Block], runs: &[(usize, &Input)]) -> Vec<Snap> {
        let out = module(blocks, &step_options());
        assert!(out.errors.is_empty(), "emit errors: {:?}", out.errors);
        let mut rig = Rig::new(
            &self.engine,
            FIRST_SLOT + blocks.len() as u32,
            file(),
            &INTRINSICS,
        );
        let inst = rig.load(&out).expect("the module loads");
        let fns: Vec<_> = (0..blocks.len())
            .map(|i| rig.func(&inst, &format!("f{i}")))
            .collect();
        runs.iter()
            .map(|(k, i)| step(&mut rig, &fns[*k], i))
            .collect()
    }
}

fn step(rig: &mut Rig, f: &wasmtime::TypedFunc<(i32, i32), i32>, i: &Input) -> Snap {
    let regs = file();
    let m = rig.mem();
    m[CTX as usize..CTX as usize + ctx::size(&regs) as usize].fill(0);
    for (k, v) in i.regs.iter().enumerate() {
        put_reg(m, CTX, Reg(k as u16), *v);
    }
    if let Some(mon) = i.monitor {
        let c = CTX as usize;
        m[c + ctx::MONITOR_ADDR as usize..][..8].copy_from_slice(&mon.addr.to_le_bytes());
        m[c + ctx::MONITOR_SIZE as usize..][..4].copy_from_slice(&mon.size.to_le_bytes());
        m[c + ctx::MONITOR_ARMED as usize..][..4].copy_from_slice(&1u32.to_le_bytes());
    }
    rig.guest()[..WINDOW].copy_from_slice(&i.mem());
    rig.store.data_mut().slow.clear();
    let rc = rig.call(f, CTX).expect("no trap");
    let slow = !rig.store.data().slow.is_empty();
    assert_eq!(rc, i32::from(slow), "the return code follows the slow path");
    let m = rig.mem();
    let c = CTX as usize;
    let word = |at: u32| u32::from_le_bytes(m[c + at as usize..][..4].try_into().expect("4 bytes"));
    let monitor = (word(ctx::MONITOR_ARMED) == 1).then(|| Monitor {
        addr: ctx_u64(m, CTX, ctx::MONITOR_ADDR),
        size: word(ctx::MONITOR_SIZE),
    });
    Snap {
        slow,
        pc: if slow { 0 } else { ctx_u64(m, CTX, ctx::PC) },
        regs: regs
            .decls()
            .iter()
            .enumerate()
            .map(|(k, d)| get_reg(m, CTX, Reg(k as u16), d.width))
            .collect(),
        mem: Bytes(rig.guest()[..WINDOW].to_vec()),
        monitor,
    }
}

#[test]
fn wasm_matches_shared_atomic_and_binary16_corpus() {
    let mut wasm = Wasm::with_profile(Profile::COMMON);
    relift_emit_check::common_parity(&mut wasm).assert("Wasm common parity");
}

#[test]
fn random_blocks_match_the_interpreter() {
    let mut p = Wasm::new();
    let sizes = Sizes {
        blocks: scale(600, 20_000),
        states: scale(6, 40),
        batch: 50,
    };
    let rep = check(&mut p, "ops", Mix::All, sizes);
    rep.assert("ops");
    assert!(rep.slow > 0, "control: no state took the slow path");
}

#[test]
fn atomic_cipher_and_binary16_blocks_match_the_interpreter() {
    let mut p = Wasm::new();
    let sizes = Sizes {
        blocks: scale(1_500, 30_000),
        states: scale(6, 40),
        batch: 50,
    };
    let rep = check(&mut p, "newer", Mix::Newer, sizes);
    rep.assert("atomic, cipher and binary16");
    let missing: Vec<String> = wanted_shapes(Profile::ALL)
        .into_iter()
        .filter(|s| !rep.reached.contains(s))
        .collect();
    assert!(missing.is_empty(), "shapes never generated: {missing:?}");
}
