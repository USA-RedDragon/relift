//! SPU images lifted to C ahead of time.
//!
//! Each SPU ELF a PPU program embeds becomes a lifted unit of its own,
//! named by a hash of its bytes ([`content_hash`]): its functions are
//! `spu_<hash>_<address>` and its unit table `rl_unit_spu_<hash>`. The
//! runtime finds the unit of an image a program hands to
//! `sys_spu_thread_initialize` by hashing the same bytes, so an image is
//! never run from code lifted for another one. Discovery starts from the
//! ELF's entry and every word of its segments that points at an
//! instruction of an executable segment.
//!
//! The context layout is `runtime/cpus/spu` (`relift/spu/abi.h`): the 128
//! registers `c->r[n]`, `c->srr0` and `c->fpscr`; lifted code gets the
//! local store as `mem`.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{EntryKind, Insn, Transfer, discover, unresolved_transfers};
use relift_cpu_spu::fpcore::{FDBL, FEXT};
use relift_cpu_spu::lift::{
    EXT_COND, FP_UNKNOWN, HALT, INVALID, RCHCNT, RDCH, SET_INTERRUPTS, WRCH,
};
use relift_cpu_spu::{LS_SIZE, regs};
use relift_emit::{Head, Options, Output};
use relift_guest::{
    Frontend, Home, IntrinsicSig, LiftFailure, Module, Root, RootKind, Section, SectionKind,
};
use relift_ir::{Block, FpOp, Reg, RegFile, Width};
use relift_ps3_formats::spu::SpuElf;

const INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: RDCH,
        args: 1,
        result: true,
    },
    IntrinsicSig {
        name: WRCH,
        args: 2,
        result: false,
    },
    IntrinsicSig {
        name: RCHCNT,
        args: 1,
        result: true,
    },
    IntrinsicSig {
        name: EXT_COND,
        args: 0,
        result: true,
    },
    IntrinsicSig {
        name: SET_INTERRUPTS,
        args: 2,
        result: false,
    },
    IntrinsicSig {
        name: FEXT,
        args: 5,
        result: true,
    },
    IntrinsicSig {
        name: FDBL,
        args: 5,
        result: true,
    },
];

/// The SPU frontend: lifting through `relift_cpu_spu::lift` and the
/// context of `runtime/cpus/spu`.
#[derive(Clone, Copy, Debug, Default)]
pub struct Spu;

impl Frontend for Spu {
    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn address_bits(&self) -> u32 {
        32
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::gpr(1))
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::gpr(0))
    }

    fn preserved(&self) -> Vec<Reg> {
        (80..=127).map(regs::gpr).chain([regs::gpr(1)]).collect()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let insn = bytes.get(..4).map_or(0, |w| {
            u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
        });
        relift_cpu_spu::lift(bytes, pc as u32)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn,
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/spu/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        let i = reg.index();
        Home::Field(match reg {
            _ if i < 128 => format!("c->r[{i}]"),
            regs::SRR0 => "c->srr0".into(),
            _ => "c->fpscr".into(),
        })
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (RDCH, [ca]) => format!("rl_spu_rdch(c, (unsigned)({ca}))"),
            (WRCH, [ca, v]) => format!("rl_spu_wrch(c, (unsigned)({ca}), (rl_u128)({v}))"),
            (RCHCNT, [ca]) => format!("rl_spu_rchcnt(c, (unsigned)({ca}))"),
            (EXT_COND, []) => "rl_spu_ext_cond(c)".into(),
            (SET_INTERRUPTS, [t, e]) => {
                format!("rl_spu_set_interrupts(c, (unsigned)({t}), (unsigned)({e}))")
            }
            (FEXT, [op, a, b, x, i]) => format!(
                "rl_spu_fext((unsigned)({op}), (uint32_t)({a}), (uint32_t)({b}), (uint32_t)({x}), (unsigned)({i}))"
            ),
            (FDBL, [op, a, b, x, rn]) => format!(
                "rl_spu_fdbl((unsigned)({op}), (uint64_t)({a}), (uint64_t)({b}), (uint64_t)({x}), (unsigned)({rn}))"
            ),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_spu_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_spu_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "0"
    }

    fn fp(
        &self,
        _op: FpOp,
        _from: Width,
        _to: Width,
        _args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        matches!(code, HALT | FP_UNKNOWN | INVALID).then(|| {
            format!("rl_spu_guard_trap(c, mem, {code:#x}u, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
        })
    }
}

/// The 64-bit FNV-1a hash of an SPU image's bytes, as the runtime computes
/// it (`rl_ps3_spu_hash`) over the ELF as the program holds it.
pub fn content_hash(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0xCBF2_9CE4_8422_2325, |h, &b| {
        (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01B3)
    })
}

/// One SPU image lifted to C.
#[derive(Debug)]
pub struct Image {
    /// [`content_hash`] of its ELF bytes.
    pub hash: u64,
    /// Its entry in the local store.
    pub entry: u32,
    /// The C symbol of its unit table.
    pub unit_symbol: String,
    /// The emitted C.
    pub output: Output,
    /// The functions emitted.
    pub functions: usize,
    /// The instructions lifted.
    pub lifted: usize,
    /// The instructions that did not lift, with the address and the reason.
    pub failed: Vec<(u64, String)>,
    /// The computed transfers discovery did not resolve, with the function
    /// that holds each.
    pub unresolved: Vec<(u64, Transfer)>,
}

/// The module the analysis sees: the local store with the ELF loaded, the
/// executable segments as code, the rest as data.
fn module(elf: &SpuElf) -> Module {
    let image = elf.local_store();
    let is_code = |v: u64| {
        v.is_multiple_of(4)
            && elf.segments.iter().any(|s| {
                s.flags & 1 != 0
                    && (u64::from(s.addr)..u64::from(s.addr) + s.data.len() as u64).contains(&v)
            })
    };
    let mut roots = vec![Root {
        addr: u64::from(elf.entry),
        kind: RootKind::Entry,
        name: None,
    }];
    let mut seen = BTreeSet::from([u64::from(elf.entry)]);
    for s in &elf.segments {
        for w in s.data.as_chunks::<4>().0 {
            let v = u64::from(u32::from_be_bytes(*w));
            if is_code(v) && seen.insert(v) {
                roots.push(Root {
                    addr: v,
                    kind: RootKind::Pointer,
                    name: None,
                });
            }
        }
    }
    let sections = elf
        .segments
        .iter()
        .filter(|s| !s.data.is_empty())
        .map(|s| Section {
            addr: u64::from(s.addr),
            size: s.data.len() as u64,
            kind: if s.flags & 1 != 0 {
                SectionKind::Code
            } else if s.flags & 2 != 0 {
                SectionKind::Data
            } else {
                SectionKind::ReadOnly
            },
        })
        .collect();
    Module {
        name: "spu".into(),
        base: 0,
        image,
        sections,
        roots,
        pads: Vec::new(),
        entry_regs: relift_guest::EntryRegs::default(),
    }
}

/// Lifts every function discovery finds in the SPU ELF `bytes`.
///
/// # Errors
///
/// The bytes are not an SPU ELF.
pub fn lift(bytes: &[u8]) -> Result<Image, relift_ps3_formats::Error> {
    let elf = SpuElf::parse(bytes)?;
    let bytes = &bytes[..elf.size.min(bytes.len())];
    let hash = content_hash(bytes);
    let fe = Spu;
    let m = module(&elf);
    let a = discover(&fe, &m);
    let ls = elf.local_store();
    let word = |pc: u64| {
        let p = (pc as usize) & (LS_SIZE as usize - 1) & !3;
        u64::from(u32::from_be_bytes([ls[p], ls[p + 1], ls[p + 2], ls[p + 3]]))
    };
    let mut fns = Vec::new();
    let mut lifted = 0;
    let mut failed = Vec::new();
    let mut unresolved = Vec::new();
    let preserved = fe.preserved();
    for f in a.functions.values() {
        let not_code = matches!(
            f.kind,
            EntryKind::AddressTaken | EntryKind::Root(RootKind::Pointer)
        ) && f.insts.values().any(|i| matches!(i, Insn::Failed(_)));
        if not_code {
            continue;
        }
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => lifted += 1,
                Insn::Failed(e) => failed.push((pc, format!("in {:#x}: {}", f.entry, e.message))),
            }
        }
        unresolved.extend(
            unresolved_transfers(f, &preserved)
                .into_iter()
                .map(|t| (f.entry, t)),
        );
        let insts = f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted {
                        block: b,
                        raw: word(pc),
                    },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect();
        let mut ef = relift_emit::Function {
            entry: f.entry,
            name: format!("spu_{hash:016x}_{:05x}", f.entry),
            guest_name: f.name.clone(),
            span: 0,
            insts,
            tables: f.tables.clone(),
            pads: f.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        };
        ef.span = Head::of(&ef).span;
        fns.push(ef);
    }
    let unit_symbol = format!("rl_unit_spu_{hash:016x}");
    let opts = Options {
        unit_name: format!("spu_{hash:016x}"),
        unit_symbol: unit_symbol.clone(),
        module_base: 0,
        ..Options::default()
    };
    let output = relift_emit::emit(&fe, &fns, &[], &opts);
    Ok(Image {
        hash,
        entry: elf.entry,
        unit_symbol,
        functions: fns.len(),
        output,
        lifted,
        failed,
        unresolved,
    })
}
