//! Known answers for the Maxwell (Switch 1) forms the SM53 lowering gives the translator: each Maxwell word is
//! encoded from its fields, lowered by `relift_gpu_sm53::lower`, put in place of the recorded `IMAD R12, R4, R5,
//! R6` of the `int` family (with any other instructions it needs before it), run by the SPIR-V interpreter, and its
//! `R12` compared with a reference computed here from the instruction's definition (Ryujinx's emitters,
//! envytools' and nouveau's operand fields; see `gpus/sm53/src/lower/table.rs` for each row's sources).

use super::{behaviors, exec, file};
use crate::common::translate_with;
use relift_gpu_nv::Inst;
use relift_gpu_nv::translate::pseudo::CC_C;
use relift_gpu_nv::translate::{HostProfile, Options};
use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::lower::flow::Flow;
use relift_gpu_sm53::lower::{Lowered, lower, lower_with};
use relift_gpu_sm53::{Op, Src};
use relift_gpu_spvi::{Denorm, Module};
use std::collections::HashMap;

/// The Maxwell instruction of `op` in form `src` with `fields` (unguarded).
fn maxwell(op: Op, src: Src, fields: &[(&str, u64)]) -> relift_gpu_sm53::Inst {
    let e = ENCODINGS
        .iter()
        .find(|e| (e.op, e.src) == (op, src))
        .expect("an encoding");
    let mut w = e.bits;
    for &(name, v) in fields.iter().chain(&[("Pred", 7)]) {
        let f = e.form.field(name).unwrap_or_else(|| panic!("field {name}"));
        for &(shift, mask) in f.parts {
            let v = if f.kind == Kind::Bool && v != 0 {
                mask
            } else {
                v & mask
            };
            w = (w & !(mask << shift)) | (v << shift);
        }
    }
    relift_gpu_sm53::Inst::decode(w, 8).expect("decodes")
}

/// The translator's instruction of a lowering that is not a stop.
fn ok(l: Lowered) -> Inst {
    match l {
        Lowered::Exact(i) | Lowered::Pseudo(i) => i,
        Lowered::Stop(r) => panic!("stops: {r}"),
    }
}

/// A program's flow with the condition code tests of `mask` read (see `Flow::cc_tests`).
fn flow(mask: u32, znv: bool) -> Flow {
    Flow {
        cc: Some(CC_C),
        cc_tests: mask,
        cc_znv: znv,
        ..Flow::default()
    }
}

/// The recorded `IMAD R12, R4, R5, R6` program with `seq` in place of the IMAD, as a module, its outputs and the
/// denormal behaviors the host may show for it.
fn module(seq: &[Inst]) -> (Module, usize, Vec<(Denorm, bool)>) {
    let f = file::load("int");
    let v = f
        .variants
        .iter()
        .find(|v| v.label == "IMAD")
        .expect("IMAD recorded");
    let mut p = relift_gpu_sm86::program::parse(&v.code);
    let k = p
        .code
        .iter()
        .position(|d| {
            d.as_ref().is_ok_and(|i| {
                i.mnemonic == "IMAD"
                    && i.ops.first() == Some(&relift_gpu_nv::Operand::Reg(12, Default::default()))
            })
        })
        .expect("an IMAD");
    p.code.splice(k..=k, seq.iter().cloned().map(Ok));
    let o = Options {
        host: HostProfile::preset("lavapipe").unwrap(),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{seq:?}: {e}"));
    let m = Module::parse(&s.spirv);
    let b = behaviors(&m, &o.host);
    (m, v.outs, b)
}

/// R12 after `seq` with R4, R5, R6, R7 from `row`, the same under every denormal behavior the host may show.
fn run(m: &(Module, usize, Vec<(Denorm, bool)>), row: [u32; 4]) -> u32 {
    let mut got = None;
    for &b in &m.2 {
        let r = exec(&m.0, b, false, &row, m.1)[0];
        assert!(got.is_none_or(|g| g == r), "behaviors differ on {row:08x?}");
        got = Some(r);
    }
    got.expect("a behavior")
}

/// PSET combines three predicates left to right and materializes a mask or a float, not a predicate pair.
#[test]
fn maxwell_pset_writes_a_register() {
    let lt = ok(lower(&maxwell(
        Op::Isetp,
        Src::Reg,
        &[
            ("SrcA", 4),
            ("SrcB", 5),
            ("IComp", 1),
            ("SrcPred", 7),
            ("DestPred", 1),
            ("DestPredInv", 7),
        ],
    )));
    let word = relift_gpu_sm53::Inst::decode(0x5088_0380_e007_100c, 0x1488).unwrap();
    let mask = module(&[lt.clone(), ok(lower(&word))]);
    let float = module(&[
        lt,
        ok(lower(&maxwell(
            Op::Pset,
            Src::None,
            &[
                ("Dest", 12),
                ("BVal", 1),
                ("BoolOpAB", 1),
                ("BoolOpC", 2),
                ("Src2Pred", 1),
                ("Src2PredInv", 1),
                ("Src1Pred", 7),
                ("Src1PredInv", 1),
                ("SrcPred", 7),
            ],
        ))),
    ]);
    for (a, b, bits, fp) in [(1, 2, u32::MAX, 0x3f80_0000), (2, 1, 0, 0)] {
        assert_eq!(run(&mask, [a, b, 0, 0]), bits);
        assert_eq!(run(&float, [a, b, 0, 0]), fp);
    }
}

/// Two callers, one early return and one ordinary return. The first adds
/// one and takes the early return; the second adds one and then ten.
#[test]
fn maxwell_shared_conditional_return_executes_both_callers() {
    use relift_gpu_sm53::lower::flow::offset;
    let cbuf = |dst, off| {
        maxwell(
            Op::Mov,
            Src::CBuf,
            &[("Dest", dst), ("CbufOffset", off), ("QuadMask", 15)],
        )
        .word
    };
    let add = |v| {
        maxwell(
            Op::Iadd,
            Src::Imm,
            &[("Dest", 12), ("SrcA", 12), ("Imm20", v)],
        )
        .word
    };
    let opcode = |op| ENCODINGS.iter().find(|e| e.op == op).unwrap().bits;
    let cal = |site| opcode(Op::Cal) | (offset(7) - offset(site) - 8) << 20 | 0x40;
    let ret = maxwell(Op::Ret, Src::None, &[("Ccc", 15)]).word;
    let bundles = [
        [
            cbuf(22, 0x168 / 4),
            cbuf(23, 0x16c / 4),
            maxwell(
                Op::Mov,
                Src::Imm32,
                &[("Dest", 12), ("Imm32", 0), ("QuadMask", 15)],
            )
            .word,
        ],
        [
            cal(3),
            cal(4),
            maxwell(
                Op::Stg,
                Src::None,
                &[("Dest", 12), ("SrcA", 22), ("LsSize", 4), ("E", 1)],
            )
            .word,
        ],
        [
            maxwell(Op::Exit, Src::None, &[("Ccc", 15)]).word,
            add(1),
            maxwell(
                Op::Isetp,
                Src::Imm,
                &[
                    ("SrcA", 12),
                    ("Imm20", 2),
                    ("IComp", 1),
                    ("SrcPred", 7),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                ],
            )
            .word,
        ],
        [ret & !(7 << 16), add(10), ret],
    ];
    let code: Vec<u8> = bundles
        .into_iter()
        .flat_map(|[a, b, c]| [0, a, b, c])
        .flat_map(u64::to_le_bytes)
        .collect();
    let p = relift_gpu_sm53::lower::carved_program(&code);
    let o = Options {
        host: HostProfile::preset("lavapipe").unwrap(),
        ..Options::default()
    };
    let check = |p: &relift_gpu_nv::program::Program, want| {
        let s = translate_with(p, &o).expect("translate shared return");
        crate::common::validate(&s.spirv);
        let module = Module::parse(&s.spirv);
        assert_eq!(
            exec(&module, (Denorm::Preserve, false), false, &[0; 4], 1),
            [want]
        );
    };
    check(&p, 12);

    let base = 0x1234_0000;
    let mut guest = relift_gpu_sm53::Program {
        sph: None,
        code,
        indirect: true,
    };
    let set = |guest: &mut relift_gpu_sm53::Program, site, word: u64| {
        let pos = offset(site) as usize;
        guest.code[pos..pos + 8].copy_from_slice(&word.to_le_bytes());
    };
    let located =
        |g: &relift_gpu_sm53::Program| relift_gpu_sm53::lower::program_at(g, base, None).unwrap();
    let addr = (u64::from(base) + offset(7)) << 20;
    for k in [3, 4] {
        set(&mut guest, k, opcode(Op::Jcal) | addr | 0x40);
    }
    check(&located(&guest), 12);
    let continuation = (offset(5) - offset(3) - 8) << 20;
    set(&mut guest, 3, opcode(Op::Pret) | continuation | 0x40);
    for op in [Op::Jmp, Op::Jmx] {
        set(
            &mut guest,
            4,
            opcode(op) | addr | (7 << 16) | (255 << 8) | 15,
        );
        check(&located(&guest), 1);
    }
    set(&mut guest, 2, opcode(Op::Lepc) | (7 << 16) | 12);
    let delta = (offset(7) - offset(2)) << 20;
    set(
        &mut guest,
        4,
        opcode(Op::Jmx) | delta | (7 << 16) | (12 << 8) | 15,
    );
    let runtime = located(&guest);
    assert_eq!(runtime.code[3].as_ref().unwrap().mnemonic, "MXPUSH");
    check(&runtime, base + offset(2) as u32 + 11);
    set(&mut guest, 2, bundles[0][2]);
    set(
        &mut guest,
        7,
        maxwell(Op::Brx, Src::None, &[("SrcA", 255), ("Ccc", 15)]).word,
    );
    set(&mut guest, 8, add(1));
    set(&mut guest, 3, opcode(Op::Plongjmp) | continuation);
    set(&mut guest, 4, cal(4));
    set(
        &mut guest,
        9,
        maxwell(Op::Longjmp, Src::None, &[("Ccc", 15)]).word,
    );
    check(&relift_gpu_sm53::lower::carved_program(&guest.code), 1);

    set(&mut guest, 3, opcode(Op::Pret) | continuation | 0x40);
    set(&mut guest, 4, opcode(Op::Jmp) | addr | (7 << 16) | 15);
    set(&mut guest, 7, opcode(Op::Getcrsptr) | 13);
    set(
        &mut guest,
        8,
        opcode(Op::Pret) | ((offset(11) - offset(8) - 8) << 20) | 0x40,
    );
    set(&mut guest, 9, opcode(Op::Setcrsptr) | (13 << 8));
    set(&mut guest, 10, ret);
    set(&mut guest, 11, bundles[2][0]);
    set(&mut guest, 2, bundles[0][2] | (1 << 20));
    check(&located(&guest), 1);

    set(
        &mut guest,
        3,
        opcode(Op::Pexit) | ((offset(7) - offset(3) - 8) << 20),
    );
    set(&mut guest, 4, opcode(Op::Getcrsptr) | 12);
    set(&mut guest, 7, add(10));
    set(
        &mut guest,
        8,
        opcode(Op::Bra)
            | (7 << 16)
            | 15
            | (((offset(5).wrapping_sub(offset(8) + 8)) & 0xffffff) << 20),
    );
    check(&located(&guest), 1);
    set(&mut guest, 3, opcode(Op::Nop) | (7 << 16) | 15);
    check(&located(&guest), 0);
}

/// A carved compute program with no reconvergence push. The direct walk
/// stops at BRX, before any of the three output stores.
fn carved_brx() -> (Vec<u8>, Vec<u8>) {
    let mov = |dst, imm| {
        maxwell(
            Op::Mov,
            Src::Imm32,
            &[("Dest", dst), ("Imm32", imm), ("QuadMask", 15)],
        )
        .word
    };
    let cbuf = |dst, bank, offset: u64| {
        maxwell(
            Op::Mov,
            Src::CBuf,
            &[
                ("Dest", dst),
                ("CbufSlot", bank),
                ("CbufOffset", offset / 4),
                ("QuadMask", 15),
            ],
        )
        .word
    };
    let store = maxwell(
        Op::Stg,
        Src::None,
        &[("Dest", 12), ("SrcA", 22), ("LsSize", 4), ("E", 1)],
    )
    .word;
    let exit = 0xe300_0000_0007_000f;
    let nop = 0x50b0_0000_0007_0f00;
    let bundles = [
        [cbuf(22, 0, 0x168), cbuf(23, 0, 0x16c), cbuf(0, 1, 0)],
        [
            maxwell(
                Op::Imnmx,
                Src::Imm,
                &[("Dest", 0), ("SrcA", 0), ("Imm20", 2), ("SrcPred", 7)],
            )
            .word,
            maxwell(Op::Shl, Src::Imm, &[("Dest", 0), ("SrcA", 0), ("Imm20", 2)]).word,
            maxwell(
                Op::Ldc,
                Src::None,
                &[
                    ("Dest", 0),
                    ("SrcA", 0),
                    ("CbufSlot", 1),
                    ("CbufOffset", 0x80),
                    ("LsSize", 4),
                ],
            )
            .word,
        ],
        [
            maxwell(Op::Brx, Src::None, &[("SrcA", 0), ("Ccc", 15)]).word,
            nop,
            nop,
        ],
        [mov(12, 0x1142_00a1), store, exit],
        [mov(12, 0x2284_00b2), store, exit],
        [mov(12, 0x33c6_00c3), store, exit],
    ];
    let code: Vec<u8> = bundles
        .into_iter()
        .flat_map(|[a, b, c]| [0, a, b, c])
        .flat_map(u64::to_le_bytes)
        .collect();
    let mut bank = vec![0; relift_gpu_sm53::lower::BANK_WINDOW];
    for (dst, entry) in bank[0x80..0x8c]
        .as_chunks_mut::<4>()
        .0
        .iter_mut()
        .zip([56u32, 16, 88])
    {
        *dst = entry.to_le_bytes();
    }
    (relift_gpu_sm53::lower::with_bank(&code, &bank), bank)
}

#[test]
fn maxwell_drain_orders_memory_without_triggering_a_fault() {
    let code: Vec<_> = [0, 0xe3a0_0000_0000_0140u64, 0xe300_0000_0007_000f, 0]
        .into_iter()
        .flat_map(u64::to_le_bytes)
        .collect();
    let p = relift_gpu_sm53::lower::carved_program(&code);
    let s = translate_with(&p, &Options::default()).unwrap();
    crate::common::validate(&s.spirv);
    assert_eq!(s.interface.trace_words, 0);
    let mut ops = &s.spirv[5..];
    let mut fences = 0;
    while !ops.is_empty() {
        fences += usize::from(ops[0] == (3 << 16 | 225));
        ops = &ops[(ops[0] >> 16) as usize..];
    }
    assert_eq!(fences, 1);
}

/// No trace option: an executed fault reports its Maxwell byte PC and original word.
#[test]
fn maxwell_runtime_fault() {
    use relift_gpu_nv::translate::TRACE_STAGE_WORDS;
    let nop = 0x50b0_0000_0007_0f00;
    for (word, op, src) in [
        (0xe390_0001_2340_0000, Op::Ide, Src::None),
        (0xe390_0001_2340_0020, Op::Ide, Src::None),
        (0xeea0_0000_0ff0_0000, Op::Stp, Src::None),
        (0xeea0_0000_8ff0_0000, Op::Stp, Src::None),
        (0xe3a0_0000_0000_0000, Op::Bpt, Src::None),
        (0xe3a0_0000_0000_0040, Op::Bpt, Src::None),
        (0xe3a0_0000_0000_0080, Op::Bpt, Src::None),
        (0xe3a0_0000_0000_0100, Op::Bpt, Src::None),
        (0xe3a0_0000_0000_0180, Op::Bpt, Src::None),
        (0xe3a0_0000_0000_01c0, Op::Bpt, Src::None),
        (0xe3a0_00ab_cde0_00c0, Op::Bpt, Src::None),
        (0xe360_0000_0000_0000, Op::Rtt, Src::None),
        (0x53f8_0000_0007_0000, Op::Idp, Src::Reg),
        (0x53d8_0000_0007_0000, Op::Idp, Src::CBuf),
    ] {
        let i = relift_gpu_sm53::Inst::decode(word, 40).unwrap();
        assert_eq!((i.op(), i.enc.src), (op, src));
        let code: Vec<_> = [0, nop, nop, nop, 0, word, u64::MAX, u64::MAX]
            .into_iter()
            .flat_map(u64::to_le_bytes)
            .collect();
        let p = relift_gpu_sm53::lower::carved_program(&code);
        let s = translate_with(&p, &Options::default()).expect("fault must translate");
        crate::common::validate(&s.spirv);

        let m = Module::parse(&s.spirv);
        let base = 5 * TRACE_STAGE_WORDS as usize;
        assert_eq!(s.interface.trace_words as usize, base + 16);
        let (_, data) = super::exec_traced(
            &m,
            (Denorm::Preserve, false),
            false,
            &[0; 4],
            0,
            s.interface.trace_words,
        );
        assert_eq!(
            &data[4 * (base + 1)..4 * (base + 5)],
            [1, 40, word as u32, (word >> 32) as u32]
                .map(u32::to_le_bytes)
                .as_flattened()
        );
    }
}

#[test]
fn maxwell_predicated_fault_reports_only_the_taken_path() {
    use relift_gpu_nv::translate::TRACE_STAGE_WORDS;
    for (cmp, expected_pc) in [(1, 24), (2, 16)] {
        let compare = maxwell(
            Op::Isetp,
            Src::Reg,
            &[
                ("SrcA", 255),
                ("SrcB", 255),
                ("IComp", cmp),
                ("SrcPred", 7),
                ("DestPred", 0),
                ("DestPredInv", 7),
            ],
        );
        let code: Vec<_> = [
            0,
            compare.word,
            0x53f8_0000_0000_0000,
            0xe3a0_0000_0000_00c0,
        ]
        .into_iter()
        .flat_map(u64::to_le_bytes)
        .collect();
        let p = relift_gpu_sm53::lower::carved_program(&code);
        let s = translate_with(&p, &Options::default()).unwrap();
        crate::common::validate(&s.spirv);
        let m = Module::parse(&s.spirv);
        let (_, data) = super::exec_traced(
            &m,
            (Denorm::Preserve, false),
            false,
            &[0; 4],
            0,
            s.interface.trace_words,
        );
        let at = 4 * (5 * TRACE_STAGE_WORDS as usize + 2);
        assert_eq!(
            u32::from_le_bytes(data[at..at + 4].try_into().unwrap()),
            expected_pc
        );
    }
}

const BRX_ANSWERS: [(u32, u32); 4] = [
    (0, 0x2284_00b2),
    (1, 0x1142_00a1),
    (2, 0x33c6_00c3),
    (99, 0x33c6_00c3),
];

#[test]
fn maxwell_carved_brx_stores_the_selected_case() {
    let (code, bank) = carved_brx();
    check_brx(&code, &bank, false);
}

#[test]
fn maxwell_runtime_brx_reloads_the_table_each_draw() {
    let (code, mut bank) = carved_brx();
    let (raw, _) = relift_gpu_sm53::lower::split_bank(&code);
    check_brx(raw, &bank, true);
    bank[0x80..0x84].copy_from_slice(&u32::MAX.to_le_bytes());
    check_brx(&relift_gpu_sm53::lower::with_bank(raw, &bank), &bank, true);
}

#[test]
fn maxwell_runtime_brx_unwinds_only_the_matching_stack_token() {
    let pbk = ENCODINGS.iter().find(|e| e.op == Op::Pbk).unwrap().bits | (40 << 20);
    let ssy = ENCODINGS.iter().find(|e| e.op == Op::Ssy).unwrap().bits | (24 << 20);
    let jump = maxwell(Op::Brx, Src::None, &[("SrcA", 255), ("Ccc", 15)]).word;
    let brk = maxwell(Op::Brk, Src::None, &[("Ccc", 15)]).word;
    let trap = ENCODINGS.iter().find(|e| e.op == Op::Bpt).unwrap().bits | (3 << 6);
    for (jump, pc, word) in [
        (jump, 56, trap),
        (jump | (32 << 20), 24, jump | (32 << 20)),
        (jump | (1 << 20), 24, jump | (1 << 20)),
    ] {
        let code: Vec<_> = [0, pbk, ssy, jump, 0, brk, trap, trap]
            .into_iter()
            .flat_map(u64::to_le_bytes)
            .collect();
        let p = relift_gpu_sm53::lower::carved_program(&code);
        let shader = translate_with(&p, &Options::default()).unwrap();
        crate::common::validate(&shader.spirv);
        let (_, data) = super::exec_traced(
            &Module::parse(&shader.spirv),
            (Denorm::Preserve, false),
            false,
            &[0; 4],
            0,
            shader.interface.trace_words,
        );
        let start = 4 * (5 * relift_gpu_nv::translate::TRACE_STAGE_WORDS as usize + 1);
        assert_eq!(
            &data[start..start + 16],
            [1, pc, word as u32, (word >> 32) as u32]
                .map(u32::to_le_bytes)
                .as_flattened()
        );
    }
}

fn check_brx(code: &[u8], bank: &[u8], dynamic: bool) {
    use relift_gpu_nv::translate::{GUEST_MEMORY_SET, cbuf_binding};
    use relift_gpu_spvi::{Env, Memory, Run};
    let p = relift_gpu_sm53::lower::carved_program(code);
    let mut host = super::unmirrored("lavapipe");
    host.bda = false;
    let o = Options {
        host,
        ..Options::default()
    };
    let s = translate_with(&p, &o).expect("translate BRX through bundles after the jump");
    crate::common::validate(&s.spirv);
    let module = Module::parse(&s.spirv);
    let cb = vec![0u8; 0x10000];
    let (mut uniforms, table) = super::base_bindings(&cb);
    const BANK: u64 = 0x5_0000_0000;
    uniforms.insert(cbuf_binding(1), BANK);
    uniforms.insert((GUEST_MEMORY_SET, super::TRACE_BINDING), super::TRACE);
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms,
        arrays: HashMap::from([((GUEST_MEMORY_SET, 0, 0), super::OUT)]),
        images: Default::default(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: true,
        io: Default::default(),
    };
    for (selector, want) in BRX_ANSWERS {
        let mut bank = bank.to_vec();
        if dynamic {
            let delta = [56u32, 16, 88][selector.min(2) as usize];
            bank[0x80..0x84].copy_from_slice(&delta.to_le_bytes());
        } else {
            bank[..4].copy_from_slice(&selector.to_le_bytes());
        }
        let mut run = Run::new(
            &module,
            &env,
            Memory {
                regions: vec![
                    (super::CBUF, cb.clone()),
                    (super::BASE_TABLE, table.clone()),
                    (super::OUT, vec![0; 4]),
                    (BANK, bank),
                    (super::TRACE, vec![0; 4 * s.interface.trace_words as usize]),
                ],
            },
        );
        run.main();
        assert_eq!(
            run.mem.read(super::OUT, 4) as u32,
            want,
            "selector {selector}"
        );
    }
    if !dynamic && let Some(krun) = std::env::var_os("RELIFT_BRX_KRUN") {
        check_brx_vulkan(&krun, &s.spirv, bank);
    }
}

/// Use the compute KAT's Vulkan runner when supplied, requiring the named device rather than treating its absence as a pass.
fn check_brx_vulkan(krun: &std::ffi::OsStr, spv: &[u32], bank: &[u8]) {
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("maxwell-carved-brx-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let spv_path = dir.join("brx.spv");
    let bank_path = dir.join("bank.bin");
    let spec = dir.join("spec");
    let device = std::env::var("RELIFT_BRX_DEVICE").unwrap_or_else(|_| "llvmpipe".into());
    relift_cache::write_if_changed(&spv_path, &super::spirv_bytes(spv)).unwrap();
    relift_cache::write_if_changed(&bank_path, bank).unwrap();
    for (selector, want) in BRX_ANSWERS {
        let output = dir.join(format!("out-{selector}.bin"));
        let text = format!(
            "spv {}\nlocal 1 1 1\ngroups 1 1 1\nsegments 27\nout {} 4\nbank 1 {}\nput 1 0 u32 {selector}\nput 0 0x168 addr 0\n",
            spv_path.display(),
            output.display(),
            bank_path.display(),
        );
        relift_cache::write_if_changed(&spec, text.as_bytes()).unwrap();
        let child = relift_proc::command(krun)
            .arg(&spec)
            .arg(&device)
            .output()
            .expect("run the Vulkan KAT");
        let device_log = String::from_utf8_lossy(&child.stderr);
        assert!(
            child.status.success()
                && device_log
                    .lines()
                    .any(|line| line.starts_with("device ") && line.contains(&device)),
            "{device} selector {selector}: {device_log}"
        );
        assert_eq!(
            std::fs::read(&output).unwrap(),
            want.to_le_bytes(),
            "{device} selector {selector}"
        );
        eprintln!("{device} selector {selector}: {want:#010x}");
    }
    std::fs::remove_dir_all(dir).unwrap();
}

/// The integer rows of the `int` family plus edge words.
fn int_rows() -> Vec<[u32; 4]> {
    let mut v: Vec<[u32; 4]> = file::load("int").rows;
    let edges = [
        0,
        1,
        2,
        0x7f,
        0x80,
        0xff,
        0x7fff,
        0x8000,
        0xffff,
        0x7fff_ffff,
        0x8000_0000,
        0xffff_ffff,
    ];
    for &a in &edges {
        for &b in &edges {
            v.push([a, b, a ^ b.rotate_left(7), b]);
        }
    }
    v
}

/// Float rows: the `fcmp` family's operands (zeros, denormals, infinities, NaNs and ordinary values) as the
/// compared C, with A and B distinct words.
fn float_rows() -> Vec<[u32; 4]> {
    let mut v = Vec::new();
    for r in file::load("fcmp").rows {
        for c in [r[0], r[1]] {
            v.push([0x1111_1111 ^ c, 0x2222_2222 ^ r[1], c, 0]);
        }
    }
    for c in [
        0,
        0x8000_0000,
        1,
        0x8000_0001,
        0x7f80_0000,
        0xff80_0000,
        0x7fc0_0000,
        0xffff_ffff,
        0x3f80_0000,
    ] {
        v.push([0xaaaa_aaaa, 0x5555_5555, c, 0]);
    }
    v
}

fn is_nan(x: u32) -> bool {
    x & 0x7fff_ffff > 0x7f80_0000
}

/// Maxwell's float comparison `cmp` (FComp 0 to 15: F, LT, EQ, LE, GT, NE, GE, NUM, NAN, then the unordered
/// LT to GE, T) of `a` and `b`: ordered tests are false on a NaN, unordered ones true; -0 equals +0.
fn fcomp(cmp: u64, a: f32, b: f32) -> bool {
    let nan = a.is_nan() || b.is_nan();
    let ord = |c: u64| match c {
        1 => a < b,
        2 => a == b,
        3 => a <= b,
        4 => a > b,
        5 => a != b && !nan,
        6 => a >= b,
        _ => unreachable!(),
    };
    match cmp {
        0 => false,
        1..=6 => ord(cmp),
        7 => !nan,
        8 => nan,
        9..=14 => nan || ord(cmp - 8),
        _ => true,
    }
}

/// `FCMP Rd, A, B, C`: Rd = A where C cmp 0.0 holds, else B; `.FTZ` flushes a denormal C to zero first.
#[test]
fn maxwell_fcmp_selects_on_its_third_source_against_zero() {
    let rows = float_rows();
    for cmp in 0..16u64 {
        for ftz in [0, 1] {
            let i = maxwell(
                Op::Fcmp,
                Src::Reg,
                &[
                    ("Dest", 12),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("SrcC", 6),
                    ("FComp", cmp),
                    ("Ftz", ftz),
                ],
            );
            let m = module(&[ok(lower(&i))]);
            for r in &rows {
                let mut c = r[2];
                if ftz == 1 && c & 0x7f80_0000 == 0 {
                    c &= 0x8000_0000;
                }
                let want = if fcomp(cmp, f32::from_bits(c), 0.0) {
                    r[0]
                } else {
                    r[1]
                };
                assert_eq!(run(&m, *r), want, "FCMP {cmp} ftz {ftz} on {r:08x?}");
            }
        }
    }
    // The immediate form: B is the Imm20's float (its top 20 bits).
    let i = maxwell(
        Op::Fcmp,
        Src::Imm,
        &[
            ("Dest", 12),
            ("SrcA", 4),
            ("Imm20", 0x3f800),
            ("SrcC", 6),
            ("FComp", 1),
        ],
    );
    let m = module(&[ok(lower(&i))]);
    for r in &rows {
        let want = if fcomp(1, f32::from_bits(r[2]), 0.0) {
            r[0]
        } else {
            0x3f80_0000
        };
        assert_eq!(run(&m, *r), want, "FCMP.LT imm on {r:08x?}");
    }
}

/// `ICMP Rd, A, B, C`: Rd = A where C cmp 0 holds (signed unless `.U32`), else B, in the register and immediate
/// forms (Ryujinx's EmitIcmp).
#[test]
fn maxwell_icmp_selects_on_its_third_source_against_zero() {
    let holds = |cmp: u64, signed: bool, c: u32| {
        let (lt, eq) = if signed {
            ((c as i32) < 0, c == 0)
        } else {
            (false, c == 0)
        };
        let gt = !lt && !eq;
        match cmp {
            0 => false,
            1 => lt,
            2 => eq,
            3 => lt || eq,
            4 => gt,
            5 => !eq,
            6 => gt || eq,
            _ => true,
        }
    };
    for cmp in 0..8u64 {
        for signed in [false, true] {
            let i = maxwell(
                Op::Icmp,
                Src::Reg,
                &[
                    ("Dest", 12),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("SrcC", 6),
                    ("IComp", cmp),
                    ("Signed", u64::from(signed)),
                ],
            );
            let m = module(&[ok(lower(&i))]);
            for r in int_rows() {
                let want = if holds(cmp, signed, r[2]) { r[0] } else { r[1] };
                assert_eq!(run(&m, r), want, "ICMP {cmp} signed {signed} on {r:08x?}");
            }
        }
    }
    // The immediate form: B is the Imm20 sign extended (0xfffff is -1).
    let i = maxwell(
        Op::Icmp,
        Src::Imm,
        &[
            ("Dest", 12),
            ("SrcA", 4),
            ("Imm20", 0xf_ffff),
            ("SrcC", 6),
            ("IComp", 6),
            ("Signed", 1),
        ],
    );
    let m = module(&[ok(lower(&i))]);
    for r in int_rows() {
        let want = if (r[2] as i32) >= 0 { r[0] } else { u32::MAX };
        assert_eq!(run(&m, r), want, "ICMP.GE imm on {r:08x?}");
    }
}

/// `ISCADD Rd, A, B, s` with a negated A (AvgMode 2, bit 49) or B (AvgMode 1, bit 48): Rd = (±A << s) + ±B,
/// wrapping, in the register and immediate forms.
#[test]
fn maxwell_iscadd_negates_either_operand() {
    let rows = int_rows();
    for (avg, s) in [
        (1u64, 0u64),
        (1, 3),
        (2, 0),
        (2, 1),
        (2, 7),
        (2, 31),
        (0, 5),
    ] {
        let i = maxwell(
            Op::Iscadd,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 5),
                ("Imm5", s),
                ("AvgMode", avg),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            let a = r[0] << s;
            let a = if avg == 2 { a.wrapping_neg() } else { a };
            let b = if avg == 1 { r[1].wrapping_neg() } else { r[1] };
            assert_eq!(
                run(&m, *r),
                a.wrapping_add(b),
                "ISCADD avg {avg} s {s} on {r:08x?}"
            );
        }
    }
    for imm in [0u64, 1, 0x7ffff, 0x80000, 0xfffff] {
        let i = maxwell(
            Op::Iscadd,
            Src::Imm,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("Imm20", imm),
                ("Imm5", 2),
                ("AvgMode", 2),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let b = ((imm as u32) << 12) as i32 >> 12;
        for r in &rows {
            let want = (r[0] << 2).wrapping_neg().wrapping_add(b as u32);
            assert_eq!(run(&m, *r), want, "ISCADD imm {imm:x} on {r:08x?}");
        }
    }
}

/// `ISrcDstFmt` of `(signed, bits)`.
fn ty(signed: bool, bits: u32) -> u64 {
    u64::from(signed) << 2 | u64::from(bits.trailing_zeros() - 3)
}

/// Maxwell `I2I` as Ryujinx's EmitI2I defines it: the selected byte or half extended by the source type, its
/// wrapping absolute value and negation, and with `.SAT` a clamp to the destination type.
fn i2i_ref(
    x: u32,
    d: (bool, u32),
    s: (bool, u32),
    sel: u32,
    sat: bool,
    abs: bool,
    neg: bool,
) -> u32 {
    let mut v = if s.1 == 32 {
        x
    } else {
        let f = (x >> (8 * sel)) & ((1u32 << s.1) - 1);
        if s.0 {
            ((f << (32 - s.1)) as i32 >> (32 - s.1)) as u32
        } else {
            f
        }
    };
    if abs {
        v = (v as i32).wrapping_abs() as u32;
    }
    if neg {
        v = v.wrapping_neg();
    }
    if sat {
        v = match d {
            (true, 32) => v,
            (true, b) => {
                let lo = -(1i64 << (b - 1));
                let hi = (1i64 << (b - 1)) - 1;
                i64::from(v as i32).clamp(lo, hi) as i32 as u32
            }
            (false, 32) => v,
            (false, b) => v.min((1u32 << b) - 1),
        };
    }
    v
}

/// An I2I case: destination and source (signed, bits), selection, `.SAT`, `.ABS`, `.NEG`.
type I2iCase = ((bool, u32), (bool, u32), u32, bool, bool, bool);

/// `I2I` in the cases the lowering takes: narrowing with `.SAT` of the same signedness, `.ABS` and `.NEG`, byte and
/// half selections, and the register and constant forms.
#[test]
fn maxwell_i2i_extends_negates_and_saturates() {
    let rows = int_rows();
    let cases: &[I2iCase] = &[
        ((false, 16), (false, 32), 0, true, false, false),
        ((false, 8), (false, 32), 0, true, false, false),
        ((true, 16), (true, 32), 0, true, false, false),
        ((true, 8), (true, 32), 0, true, false, false),
        ((true, 32), (true, 32), 0, false, true, false),
        ((true, 32), (true, 32), 0, false, false, true),
        ((true, 32), (true, 32), 0, false, true, true),
        ((false, 32), (false, 32), 0, false, false, false),
        ((false, 32), (false, 8), 0, false, false, false),
        ((false, 32), (false, 8), 3, false, false, false),
        ((true, 32), (true, 8), 1, false, false, false),
        ((true, 32), (true, 16), 2, false, false, false),
        ((false, 32), (false, 16), 0, false, true, true),
        ((true, 16), (true, 8), 2, true, false, true),
    ];
    for &(d, s, sel, sat, abs, neg) in cases {
        let i = maxwell(
            Op::I2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("IDstFmt", ty(d.0, d.1)),
                ("ISrcFmt", ty(s.0, s.1)),
                ("ByteSel", u64::from(sel)),
                ("Sat", u64::from(sat)),
                ("AbsB", u64::from(abs)),
                ("NegB", u64::from(neg)),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            let want = i2i_ref(r[1], d, s, sel, sat, abs, neg);
            assert_eq!(
                run(&m, *r),
                want,
                "I2I {d:?} {s:?} sel {sel} sat {sat} abs {abs} neg {neg} on {:08x}",
                r[1]
            );
        }
    }
    for (d, s, sel) in [
        ((true, 16), (false, 32), 0u32),
        ((false, 32), (false, 16), 1),
    ] {
        let i = maxwell(
            Op::I2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("IDstFmt", ty(d.0, d.1)),
                ("ISrcFmt", ty(s.0, s.1)),
                ("ByteSel", u64::from(sel)),
                ("Sat", 1),
            ],
        );
        assert!(
            matches!(lower(&i), Lowered::Stop(_)),
            "{d:?} {s:?} {sel} stops"
        );
    }
}

/// Maxwell's `IADD3` as Ryujinx's EmitIadd3 defines it.
fn iadd3_ref(r: [u32; 4], lrs: u64, parts: [u64; 3], negs: [bool; 3]) -> u32 {
    let src = [r[0], r[1], r[2]];
    let v: Vec<u32> = (0..3)
        .map(|k| {
            let x = match parts[k] {
                1 => src[k] & 0xffff,
                2 => src[k] >> 16,
                _ => src[k],
            };
            if negs[k] { x.wrapping_neg() } else { x }
        })
        .collect();
    let s = v[0].wrapping_add(v[1]);
    let s = match lrs {
        1 => s >> 16,
        2 => s << 16,
        _ => s,
    };
    s.wrapping_add(v[2])
}

/// `IADD3` with the right or left shift of A + B, the half selections and negated sources.
#[test]
fn maxwell_iadd3_shifts_and_selects_halves() {
    let rows = int_rows();
    let cases: &[(u64, [u64; 3], [bool; 3])] = &[
        (0, [0, 0, 0], [false, false, false]),
        (0, [0, 0, 0], [true, false, true]),
        (1, [0, 0, 0], [false, false, false]),
        (1, [1, 2, 0], [false, false, false]),
        (2, [0, 0, 0], [false, true, false]),
        (2, [2, 1, 1], [true, false, false]),
        (0, [1, 1, 2], [false, false, true]),
        (1, [2, 2, 2], [true, true, true]),
    ];
    for &(lrs, parts, negs) in cases {
        let i = maxwell(
            Op::Iadd3,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 5),
                ("SrcC", 6),
                ("Lrs", lrs),
                ("Apart", parts[0]),
                ("Bpart", parts[1]),
                ("Cpart", parts[2]),
                ("NegA", u64::from(negs[0])),
                ("NegB", u64::from(negs[1])),
                ("NegC", u64::from(negs[2])),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            assert_eq!(
                run(&m, *r),
                iadd3_ref(*r, lrs, parts, negs),
                "IADD3 {lrs} {parts:?} {negs:?} on {r:08x?}"
            );
        }
    }
}

/// `BFI Rd, A, ctl, c[0][off]` (the register-constant form): the control from SrcC, the base from the constant.
/// The interpreter's bank 0 holds 1 in its first three words and 0 at 0x20.
#[test]
fn maxwell_bfi_takes_its_base_from_the_constant() {
    for (off, base) in [(0u64, 1u32), (0x20, 0)] {
        let i = maxwell(
            Op::Bfi,
            Src::RegCBuf,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcC", 6),
                ("CbufSlot", 0),
                ("CbufOffset", off / 4),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in int_rows() {
            let (pos, len) = (r[2] & 0xff, (r[2] >> 8) & 0xff);
            let low = if len >= 32 {
                u32::MAX
            } else {
                (1u32 << len) - 1
            };
            let mask = if pos >= 32 { 0 } else { low << pos };
            let put = if pos >= 32 { 0 } else { r[0] << pos };
            let want = (base & !mask) | (put & mask);
            assert_eq!(run(&m, r), want, "BFI c[0][{off:#x}] on {r:08x?}");
        }
    }
}

#[test]
fn maxwell_p2r_replaces_only_masked_bits_in_one_byte() {
    let load = ok(lower(&maxwell(
        Op::R2p,
        Src::Imm,
        &[("SrcA", 4), ("Imm20", 127)],
    )));
    for k in 0..4 {
        for (src, field, value) in [
            (Src::Imm, "Imm20", 0x1ff),
            (Src::Reg, "SrcB", 5),
            (Src::CBuf, "CbufOffset", 0),
        ] {
            let pack = maxwell(
                Op::P2r,
                src,
                &[("Dest", 12), ("SrcA", 6), ("ByteSel", k), (field, value)],
            );
            let m = module(&[load.clone(), ok(lower(&pack))]);
            for r in int_rows() {
                let mask = match src {
                    Src::Reg => r[1] & 255,
                    Src::CBuf => 1,
                    _ => 255,
                };
                let expected = (r[2] & !(mask << (8 * k))) | ((r[0] & 127 & mask) << (8 * k));
                assert_eq!(run(&m, r), expected, "{pack} on {r:08x?}");
            }
        }
    }
}

/// `R2P PR, R4.Bk, R5` after `R2P PR, R7, 0x7f`: each of P0 to P6 whose bit in R5 is set takes bit n + 8k of R4
/// and the others keep R7's bit n (Ryujinx's EmitR2p). R12 = 0 where Pn holds, else 1.
#[test]
fn maxwell_r2p_loads_the_masked_predicates_from_the_selected_byte() {
    for k in 0..4u64 {
        for n in 0..7u64 {
            let seq = [
                maxwell(Op::R2p, Src::Imm, &[("SrcA", 7), ("Imm20", 0x7f)]),
                maxwell(
                    Op::R2p,
                    Src::Reg,
                    &[("SrcA", 4), ("SrcB", 5), ("ByteSel", k)],
                ),
                maxwell(
                    Op::Sel,
                    Src::Imm,
                    &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", n)],
                ),
            ];
            let m = module(&seq.iter().map(|i| ok(lower(i))).collect::<Vec<_>>());
            for r in int_rows() {
                let p = if r[1] >> n & 1 != 0 {
                    r[0] >> (n + 8 * k) & 1
                } else {
                    r[3] >> n & 1
                };
                assert_eq!(run(&m, r), 1 - p, "R2P .B{k} P{n} on {r:08x?}");
            }
        }
    }
}

/// The float the saturating forms give: NaN and anything with the sign bit to +0, from 1 up to 1.
fn sat(x: u32) -> u32 {
    if is_nan(x) || x & 0x8000_0000 != 0 {
        0
    } else if f32::from_bits(x) >= 1.0 {
        0x3f80_0000
    } else {
        x
    }
}

/// `F2F.F32.F32` with an integer rounding and `.SAT`: the rounded value, then saturated.
#[test]
fn maxwell_f2f_saturates_after_rounding() {
    for (mode, f) in [
        (4u64, f32::round_ties_even as fn(f32) -> f32),
        (5, f32::floor),
        (6, f32::ceil),
        (7, f32::trunc),
    ] {
        let i = maxwell(
            Op::F2f,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("SrcFmt", 2),
                ("DstFmt", 2),
                ("RoundMode", mode),
                ("Sat", 1),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in float_rows() {
            let x = r[2];
            let want = if is_nan(x) {
                0
            } else {
                sat(f(f32::from_bits(x)).to_bits())
            };
            assert_eq!(
                run(&m, [r[0], x, r[2], 0]),
                want,
                "F2F mode {mode} on {x:08x}"
            );
        }
    }
}

/// `HADD2` with the F32 output is SM86's `HADD2.F32`; the merge outputs write one half of the plain result and
/// keep the destination's other half (here R12 holds R6 first).
#[test]
fn maxwell_hadd2_writes_f32_and_merges_halves() {
    let rows: Vec<[u32; 4]> = int_rows()
        .into_iter()
        .filter(|r| (0..2).all(|k| r[k] & 0x7c00 != 0x7c00 && (r[k] >> 16) & 0x7c00 != 0x7c00))
        .collect();
    let plain = maxwell(
        Op::Hadd2,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 4), ("SrcB", 5)],
    );
    let pm = module(&[ok(lower(&plain))]);
    let mov = ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 6), ("QuadMask", 0xf)],
    )));
    for (ofmt, keep) in [(2u64, 0xffff_0000u32), (3, 0xffff)] {
        let i = maxwell(
            Op::Hadd2,
            Src::Reg,
            &[("Dest", 12), ("SrcA", 4), ("SrcB", 5), ("OFmt", ofmt)],
        );
        let m = module(&[mov.clone(), ok(lower(&i))]);
        for r in &rows {
            let want = (r[2] & keep) | (run(&pm, *r) & !keep);
            assert_eq!(run(&m, *r), want, "HADD2 OFmt {ofmt} on {r:08x?}");
        }
    }
    let i = maxwell(
        Op::Hadd2,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 4), ("SrcB", 5), ("OFmt", 1)],
    );
    let m = module(&[ok(lower(&i))]);
    let h = |x: u32| half_to_f32(x as u16);
    for r in &rows {
        let want = (h(r[0]) + h(r[1])).to_bits();
        assert_eq!(run(&m, *r), want, "HADD2.F32 on {r:08x?}");
    }
}

/// A binary16's value as an f32 (exact).
fn half_to_f32(h: u16) -> f32 {
    let s = if h & 0x8000 != 0 { -1.0 } else { 1.0 };
    let e = i32::from(h >> 10 & 0x1f);
    let f = f32::from(h & 0x3ff);
    match e {
        0 => s * f * 2f32.powi(-24),
        31 if f == 0.0 => s * f32::INFINITY,
        31 => f32::NAN,
        e => s * (1.0 + f / 1024.0) * 2f32.powi(e - 15),
    }
}

/// `STL` and `LDL`: stores of 8, 32 and 64 bits read back at their thread-local addresses.
#[test]
fn maxwell_local_memory_reads_back_its_stores() {
    let st = |size: u64, src: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Stl,
            Src::None,
            &[
                ("Dest", src),
                ("SrcA", 255),
                ("LsSize", size),
                ("Imm24", off),
            ],
        )))
    };
    let ld = |size: u64, base: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Ldl,
            Src::None,
            &[
                ("Dest", 12),
                ("SrcA", base),
                ("LsSize", size),
                ("Imm24", off),
            ],
        )))
    };
    let m = module(&[st(4, 5, 0x10), st(0, 4, 0x11), ld(4, 255, 0x10)]);
    let m64 = module(&[st(5, 4, 0x20), ld(4, 255, 0x24)]);
    let mreg = module(&[st(4, 6, 0x30), ld(4, 7, 0x30)]);
    for r in int_rows() {
        assert_eq!(
            run(&m, r),
            (r[1] & !0xff00) | (r[0] & 0xff) << 8,
            "STL.U8 on {r:08x?}"
        );
        assert_eq!(run(&m64, r), r[1], "STL.64 on {r:08x?}");
        assert_eq!(
            run(&mreg, [r[0], r[1], r[2], 0]),
            r[2],
            "LDL [R7] on {r:08x?}"
        );
    }
}

/// Ryujinx's `GetCondition` for test `t` of the flags.
fn cc_ref(t: u64, z: bool, n: bool, c: bool, v: bool) -> bool {
    match t {
        0 => false,
        1 => (n && !z) ^ v,
        2 => !n && z,
        3 => n ^ (z || v),
        4 => !((n ^ v) || z),
        5 => !z,
        6 => !(n ^ v),
        7 => !(n && z),
        8 => n && z,
        9 => n ^ v,
        10 => z,
        11 => (n ^ v) || z,
        12 => !n ^ (v || z),
        13 => n || !z,
        14 => (!n || z) ^ v,
        15 => true,
        16 => !v,
        17 => !c,
        18 => !n,
        19 => z || !c,
        20 => c && !z,
        21 => n,
        22 => c,
        23 => v,
        30 => n || z,
        31 => !(n || z),
        _ => unreachable!(),
    }
}

#[test]
fn maxwell_cset_combines_the_condition_and_predicate_before_materializing() {
    let fl = flow(1 << 1, true);
    let add = ok(lower_with(
        &maxwell(
            Op::Iadd,
            Src::Reg,
            &[("Dest", 13), ("SrcA", 4), ("SrcB", 5), ("WriteCC", 1)],
        ),
        &fl,
    ));
    let load = ok(lower(&maxwell(
        Op::R2p,
        Src::Imm,
        &[("SrcA", 6), ("Imm20", 1)],
    )));
    for (op, bf) in [(0, 0), (1, 1), (2, 0)] {
        let set = maxwell(
            Op::Cset,
            Src::None,
            &[
                ("Dest", 12),
                ("Ccc", 1),
                ("Bop", op),
                ("SrcPredInv", 1),
                ("BVal", bf),
            ],
        );
        let m = module(&[add.clone(), load.clone(), ok(lower_with(&set, &fl))]);
        for r in int_rows() {
            let (_, [z, n, c, v]) = iadd_flags(r[0], r[1], false, false, false);
            let a = cc_ref(1, z, n, c, v);
            let b = r[2] & 1 == 0;
            let bit = [a && b, a || b, a ^ b][op as usize];
            let expected = if !bit {
                0
            } else if bf == 1 {
                1.0f32.to_bits()
            } else {
                u32::MAX
            };
            assert_eq!(run(&m, r), expected, "{set} on {r:08x?}");
        }
    }
}

/// A condition code writer: its name, the instruction and its result on a row.
type Writer = (&'static str, relift_gpu_sm53::Inst, fn([u32; 4]) -> u32);

/// The condition code: `ISET.CC`, `FSET.CC` and `I2I.CC` write the zero and sign flags of their result, and a
/// `CSETP` on each test reads them (the carry and overflow flags stay clear); `IADD.CC` writes the carry that
/// `HS` and `LO` read.
#[test]
fn maxwell_condition_code_tests_read_the_flags_writes_set() {
    let tests: Vec<u64> = (0..32).filter(|t| !(24..=29).contains(t)).collect();
    let mask = tests.iter().fold(0u32, |m, &t| m | 1 << t);
    let fl = flow(mask, true);
    // R12 = 0 where the test holds, else 1.
    let read = |t: u64| {
        vec![
            ok(lower_with(
                &maxwell(
                    Op::Csetp,
                    Src::None,
                    &[
                        ("Ccc", t),
                        ("DestPred", 0),
                        ("DestPredInv", 7),
                        ("SrcPred", 7),
                    ],
                ),
                &fl,
            )),
            ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
            ))),
        ]
    };
    let writers: [Writer; 4] = [
        (
            "PSET.CC AND.AND",
            maxwell(
                Op::Pset,
                Src::None,
                &[
                    ("Dest", 13),
                    ("Src2Pred", 7),
                    ("Src1Pred", 7),
                    ("SrcPred", 7),
                    ("WriteCC", 1),
                ],
            ),
            |_| u32::MAX,
        ),
        (
            "ISET.CC NE.U32",
            maxwell(
                Op::Iset,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("IComp", 5),
                    ("Bop", 0),
                    ("SrcPred", 7),
                    ("WriteCC", 1),
                ],
            ),
            |r| if r[0] != r[1] { u32::MAX } else { 0 },
        ),
        (
            "FSET.BF.CC LT",
            maxwell(
                Op::Fset,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("FComp", 1),
                    ("Bop", 0),
                    ("SrcPred", 7),
                    ("BVal", 1),
                    ("WriteCC", 1),
                ],
            ),
            |r| {
                if f32::from_bits(r[0]) < f32::from_bits(r[1]) {
                    0x3f80_0000
                } else {
                    0
                }
            },
        ),
        (
            "I2I.S32.S32.CC",
            maxwell(
                Op::I2i,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcB", 6),
                    ("IDstFmt", 6),
                    ("ISrcFmt", 6),
                    ("WriteCC", 1),
                ],
            ),
            |r| r[2],
        ),
    ];
    let rows = int_rows();
    for (name, w, res) in &writers {
        let w = ok(lower_with(w, &fl));
        for &t in &tests {
            let mut seq = vec![w.clone()];
            seq.extend(read(t));
            let m = module(&seq);
            for r in &rows {
                let x = res(*r);
                let want = u32::from(!cc_ref(t, x == 0, (x as i32) < 0, false, false));
                assert_eq!(run(&m, *r), want, "{name} then test {t} on {r:08x?}");
            }
        }
    }
    let carry = flow(0, false);
    let iadd = ok(lower_with(
        &maxwell(
            Op::Iadd,
            Src::Reg,
            &[("Dest", 13), ("SrcA", 4), ("SrcB", 5), ("WriteCC", 1)],
        ),
        &carry,
    ));
    for t in [22u64, 17] {
        let mut seq = vec![iadd.clone()];
        seq.push(ok(lower_with(
            &maxwell(
                Op::Csetp,
                Src::None,
                &[
                    ("Ccc", t),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("SrcPred", 7),
                ],
            ),
            &carry,
        )));
        seq.push(ok(lower(&maxwell(
            Op::Sel,
            Src::Imm,
            &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
        ))));
        let m = module(&seq);
        for r in &rows {
            let c = u64::from(r[0]) + u64::from(r[1]) > u64::from(u32::MAX);
            assert_eq!(
                run(&m, *r),
                u32::from(!cc_ref(t, false, false, c, false)),
                "IADD.CC test {t} on {r:08x?}"
            );
        }
    }
}

/// `S2R SR_Y_DIRECTION` reads the specialization constant `Y_DIRECTION_SPEC`, whose default is -1.0 (NVN's default
/// lower-left window origin); the runtime sets it from the device's origin mode.
#[test]
fn maxwell_y_direction_is_its_specialization_constant() {
    use relift_gpu_nv::translate::pseudo::Y_DIRECTION_SPEC;
    let i = maxwell(Op::S2r, Src::None, &[("Dest", 12), ("SReg", 0x12)]);
    let seq = [ok(lower(&i))];
    let m = module(&seq);
    for r in int_rows().into_iter().take(4) {
        assert_eq!(run(&m, r), 0xbf80_0000);
    }
    let f = file::load("int");
    let v = f.variants.iter().find(|v| v.label == "IMAD").unwrap();
    let mut p = relift_gpu_sm86::program::parse(&v.code);
    let k = p
        .code
        .iter()
        .position(|d| d.as_ref().is_ok_and(|i| i.mnemonic == "IMAD"))
        .unwrap();
    p.code[k] = Ok(seq[0].clone());
    let s = translate_with(
        &p,
        &Options {
            host: HostProfile::preset("lavapipe").unwrap(),
            ..Options::default()
        },
    )
    .unwrap();
    // OpDecorate <id> SpecId 0x402 on an OpSpecConstant with the bits of -1.0.
    let w = &s.spirv;
    let id = w
        .windows(4)
        .find(|x| x[0] == (4 << 16 | 71) && x[2] == 1 && x[3] == Y_DIRECTION_SPEC)
        .map(|x| x[1])
        .expect("a SpecId decoration");
    assert!(
        w.windows(4)
            .any(|x| x[0] == (4 << 16 | 50) && x[2] == id && x[3] == 0xbf80_0000)
    );
}

// ---- Compute forms: special registers, warp votes, bit counts, shared and global memory, atomics, barriers. ----

/// `MOV Rd, c[0][off]`.
fn movc(d: u64, off: u64) -> Inst {
    ok(lower(&maxwell(
        Op::Mov,
        Src::CBuf,
        &[
            ("Dest", d),
            ("CbufSlot", 0),
            ("CbufOffset", off / 4),
            ("QuadMask", 0xf),
        ],
    )))
}

/// `MOV Rd, Rs`.
fn movr(d: u64, s: u64) -> Inst {
    ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", d), ("SrcA", s), ("QuadMask", 0xf)],
    )))
}

/// The address of the thread's input row (`c[0][0x160]`, R20:R21) and its output slots (`c[0][0x168]`, R22:R23).
fn bases() -> Vec<Inst> {
    vec![
        movc(20, 0x160),
        movc(21, 0x164),
        movc(22, 0x168),
        movc(23, 0x16c),
    ]
}

/// Sign-extends the low `bits` of `v`.
fn sx(v: u32, bits: u32) -> u32 {
    (((v << (32 - bits)) as i32) >> (32 - bits)) as u32
}

/// Lane `k`'s 16 output words of a workgroup run: R12 is the first.
struct Group {
    words: Vec<u32>,
    outs: usize,
}

/// `seq` in place of the recorded IMAD, translated for a workgroup run.
fn group_module(seq: &[Inst]) -> Group {
    group_module_on(seq, HostProfile::preset("lavapipe").unwrap())
}

/// [`group_module`] for `host`.
fn group_module_on(seq: &[Inst], host: HostProfile) -> Group {
    let f = file::load("int");
    let v = f
        .variants
        .iter()
        .find(|v| v.label == "IMAD")
        .expect("IMAD recorded");
    let mut p = relift_gpu_sm86::program::parse(&v.code);
    let k = p
        .code
        .iter()
        .position(|d| {
            d.as_ref().is_ok_and(|i| {
                i.mnemonic == "IMAD"
                    && i.ops.first() == Some(&relift_gpu_nv::Operand::Reg(12, Default::default()))
            })
        })
        .expect("an IMAD");
    p.code.splice(k..=k, seq.iter().cloned().map(Ok));
    let o = Options {
        host,
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{seq:?}: {e}"));
    Group {
        words: s.spirv,
        outs: v.outs,
    }
}

/// Runs `g` as one workgroup of `n` lanes (`n` of x, a multiple of 32), lane `k` reading `rows[k]`, with the
/// workgroup id `group` (its x 0: the wrapper indexes rows by the global x). Gives each lane's R12.
fn run_group(g: &Group, n: u32, group: [u32; 3], rows: &[[u32; 4]]) -> Vec<u32> {
    use relift_gpu_nv::translate::{
        GUEST_MEMORY_SET, POOL_ARRAY_BINDING, POOL_SET, POOL_TABLE_BINDING, TRACE_BINDING,
    };
    use relift_gpu_spvi::group::run_workgroup;
    use relift_gpu_spvi::{Env, Memory, specialize};
    assert_eq!(rows.len(), n as usize);
    assert_eq!(group[0], 0);
    let (cbuf, inp, out, pool) = (super::CBUF, super::IN, super::OUT, super::POOL_TABLE);
    let mut words = g.words.clone();
    for (k, v) in [n, 1, 1].into_iter().enumerate() {
        assert!(
            specialize(&mut words, k as u32, v),
            "workgroup size spec {k}"
        );
    }
    let mut cb = vec![0u8; 0x10000];
    for (k, v) in [n, 1, 1].into_iter().enumerate() {
        cb[4 * k..4 * k + 4].copy_from_slice(&v.to_le_bytes());
    }
    cb[0x160..0x168].copy_from_slice(&inp.to_le_bytes());
    cb[0x168..0x170].copy_from_slice(&out.to_le_bytes());
    let input: Vec<u8> = rows
        .iter()
        .flatten()
        .flat_map(|x| x.to_le_bytes())
        .collect();
    let out_bytes = 64 * n as usize;
    let (mut uniforms, table) = super::base_bindings(&cb);
    let pieces = [(inp, input.len() as u32), (out, out_bytes as u32)];
    let pool_table = super::pool_table_bytes(&pieces);
    let mut arrays = HashMap::new();
    for (k, (at, _)) in pieces.into_iter().enumerate() {
        arrays.insert((POOL_SET, POOL_ARRAY_BINDING, k as u64), at);
    }
    uniforms.insert((POOL_SET, POOL_TABLE_BINDING), pool);
    uniforms.insert((GUEST_MEMORY_SET, TRACE_BINDING), super::TRACE);
    let mem = Memory {
        regions: vec![
            (cbuf, cb),
            (inp, input),
            (out, vec![0; out_bytes]),
            (super::BASE_TABLE, table),
            (pool, pool_table),
            (super::TRACE, vec![]),
        ],
    };
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms,
        arrays,
        io: Default::default(),
        local_id: [0; 3],
        group_id: group,
        local_index: 0,
        subgroup_size: 32,
        fold_identity: true,
        images: HashMap::new(),
        log_stores: false,
    };
    let mut done = run_workgroup(
        &words,
        &env,
        &Memory::default(),
        mem,
        [n, 1, 1],
        32,
        10_000_000,
    )
    .unwrap_or_else(|f| panic!("invocation {} failed: {}", f.invocation, f.message));
    let _ = g.outs;
    (0..n as u64)
        .map(|k| done.mem.read(out + 64 * k, 4) as u32)
        .collect()
}

/// Rows for a workgroup of `n` lanes, varied per lane.
fn lane_rows(n: usize, seed: u32) -> Vec<[u32; 4]> {
    let mut x = seed | 1;
    let mut next = || {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        x
    };
    (0..n).map(|_| [next(), next(), next(), next()]).collect()
}

/// `S2R` of the lane id, the thread and workgroup ids and the lane masks reads what Ryujinx's S2r and the SM86
/// registers give: lane k of a 64-lane workgroup is thread k, lane k % 32 of its warp.
#[test]
fn maxwell_s2r_reads_the_compute_ids_and_lane_masks() {
    let rows = lane_rows(64, 7);
    let group = [0, 5, 9];
    type IdRef = fn(u32, [u32; 3]) -> u32;
    let cases: [(u64, IdRef); 12] = [
        (0, |k, _| k % 32),
        (33, |k, _| k),
        (34, |_, _| 0),
        (35, |_, _| 0),
        (37, |_, g| g[0]),
        (38, |_, g| g[1]),
        (39, |_, g| g[2]),
        (56, |k, _| 1 << (k % 32)),
        (57, |k, _| (1u32 << (k % 32)) - 1),
        (58, |k, _| ((1u64 << (k % 32 + 1)) - 1) as u32),
        (59, |k, _| !(((1u64 << (k % 32 + 1)) - 1) as u32)),
        (60, |k, _| !((1u32 << (k % 32)) - 1)),
    ];
    for (sr, want) in cases {
        let g = group_module(&[ok(lower(&maxwell(
            Op::S2r,
            Src::None,
            &[("Dest", 12), ("SReg", sr)],
        )))]);
        let got = run_group(&g, 64, group, &rows);
        for (k, r) in got.iter().enumerate() {
            assert_eq!(*r, want(k as u32, group), "S2R {sr:#x} lane {k}");
        }
    }
}

/// `VOTE.mode Rd, Pd, Ps`: the ballot of Ps over the warp in Rd and the vote in Pd (ALL, ANY, EQ), each lane's
/// predicate from its row (`ISETP.LT.U32 P0, R4, R5`), possibly inverted. The interpreter has no subgroup votes,
/// so the program is translated for a host without subgroups, whose warps the translator keeps in workgroup memory
/// (`WarpPath::Shared`); SM86 VOTE on host subgroups has its own known answers.
#[test]
fn maxwell_vote_takes_the_warp_ballot_and_vote() {
    let shared = || HostProfile {
        warp_compute: relift_gpu_nv::translate::Warp::Absent,
        ..HostProfile::preset("lavapipe").unwrap()
    };
    let mut rows = lane_rows(64, 11);
    // The second warp: every lane true, so ALL and EQ hold there.
    for r in &mut rows[32..] {
        r[0] = 1;
        r[1] = 2;
    }
    let isetp = ok(lower(&maxwell(
        Op::Isetp,
        Src::Reg,
        &[
            ("SrcA", 4),
            ("SrcB", 5),
            ("IComp", 1),
            ("Bop", 0),
            ("SrcPred", 7),
            ("DestPred", 0),
            ("DestPredInv", 7),
        ],
    )));
    let p = |r: &[u32; 4]| r[0] < r[1];
    for mode in 0..3u64 {
        for inv in [0, 1] {
            let vote = |dest: u64, vp: u64| {
                ok(lower(&maxwell(
                    Op::Vote,
                    Src::None,
                    &[
                        ("Dest", dest),
                        ("VpDest", vp),
                        ("SrcPred", 0),
                        ("SrcPredInv", inv),
                        ("VoteMode", mode),
                    ],
                )))
            };
            let sel = ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 1)],
            )));
            let ballot = run_group(
                &group_module_on(&[isetp.clone(), vote(12, 7)], shared()),
                64,
                [0; 3],
                &rows,
            );
            let voted = run_group(
                &group_module_on(&[isetp.clone(), vote(255, 1), sel], shared()),
                64,
                [0; 3],
                &rows,
            );
            for w in 0..2 {
                let lanes = &rows[32 * w..32 * w + 32];
                let bits: Vec<bool> = lanes.iter().map(|r| p(r) != (inv == 1)).collect();
                let mask = bits
                    .iter()
                    .enumerate()
                    .fold(0u32, |m, (k, b)| m | (u32::from(*b) << k));
                let v = match mode {
                    0 => bits.iter().all(|b| *b),
                    1 => bits.iter().any(|b| *b),
                    _ => bits.iter().all(|b| *b == bits[0]),
                };
                for k in 0..32 {
                    assert_eq!(
                        ballot[32 * w + k],
                        mask,
                        "VOTE {mode} inv {inv} ballot, warp {w}"
                    );
                    // SEL R12, RZ, 1, P1: 0 where the vote holds, else 1.
                    assert_eq!(
                        voted[32 * w + k],
                        u32::from(!v),
                        "VOTE {mode} inv {inv}, warp {w}"
                    );
                }
            }
        }
    }
}

/// Maxwell's FLO: the most significant set bit of the source (signed: of the first bit that differs from the
/// sign), 0xffffffff for none, with `.SH` 31 less it; bit 40 inverts the source first.
fn flo_ref(x: u32, signed: bool, sh: bool, inv: bool) -> u32 {
    let x = if inv { !x } else { x };
    let y = if signed && (x as i32) < 0 { !x } else { x };
    if y == 0 {
        return u32::MAX;
    }
    let msb = 31 - y.leading_zeros();
    if sh { 31 - msb } else { msb }
}

#[test]
fn maxwell_flo_and_popc_count_the_bits_of_the_maybe_inverted_source() {
    let rows = int_rows();
    for (signed, sh, inv) in [
        (false, false, false),
        (false, false, true),
        (false, true, false),
        (false, true, true),
        (true, false, false),
        (true, false, true),
    ] {
        let i = maxwell(
            Op::Flo,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("Signed", u64::from(signed)),
                ("Sh", u64::from(sh)),
                ("NegB", u64::from(inv)),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            assert_eq!(
                run(&m, *r),
                flo_ref(r[1], signed, sh, inv),
                "FLO {signed} {sh} {inv} on {r:08x?}"
            );
        }
    }
    for inv in [0, 1] {
        let m = module(&[ok(lower(&maxwell(
            Op::Popc,
            Src::Reg,
            &[("Dest", 12), ("SrcB", 6), ("NegB", inv)],
        )))]);
        for r in &rows {
            let x = if inv == 1 { !r[2] } else { r[2] };
            assert_eq!(run(&m, *r), x.count_ones(), "POPC inv {inv} on {r:08x?}");
        }
    }
    // The constant and immediate forms read c[0][0x160] (the low word of the input address) and Imm20.
    let m = module(&[ok(lower(&maxwell(
        Op::Popc,
        Src::Imm,
        &[("Dest", 12), ("Imm20", 0x8_0f0f)],
    )))]);
    assert_eq!(run(&m, [0; 4]), 0xfff8_0f0fu32.count_ones());
    let m = module(&[ok(lower(&maxwell(
        Op::Flo,
        Src::CBuf,
        &[("Dest", 12), ("CbufSlot", 0), ("CbufOffset", 0x164 / 4)],
    )))]);
    assert_eq!(
        run(&m, [0; 4]),
        flo_ref((super::IN >> 32) as u32, true, false, false)
    );
}

/// `LDG.E` of every size from the thread's input row: the loaded words, sign- or zero-extended for the small
/// sizes; size 7 (UB128) loads the same four words as B128. `STG.E` of each size writes back what `LDG` reads.
#[test]
fn maxwell_global_loads_and_stores_of_every_size() {
    let rows = int_rows();
    let ldg = |d: u64, size: u64, off: u64, base: u64| {
        ok(lower(&maxwell(
            Op::Ldg,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", base),
                ("LsSize", size),
                ("Imm24", off),
                ("E", 1),
            ],
        )))
    };
    let stg = |s: u64, size: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Stg,
            Src::None,
            &[
                ("Dest", s),
                ("SrcA", 22),
                ("LsSize", size),
                ("Imm24", off),
                ("E", 1),
            ],
        )))
    };
    for (size, off, want) in [
        (
            0u64,
            1u64,
            (|r: [u32; 4]| (r[0] >> 8) & 0xff) as fn([u32; 4]) -> u32,
        ),
        (1, 3, |r| sx(r[0] >> 24, 8)),
        (2, 2, |r| r[0] >> 16),
        (3, 6, |r| sx(r[1] >> 16, 16)),
        (4, 8, |r| r[2]),
    ] {
        let mut seq = bases();
        seq.push(ldg(12, size, off, 20));
        let m = module(&seq);
        for r in &rows {
            assert_eq!(
                run(&m, *r),
                want(*r),
                "LDG size {size} at {off} on {r:08x?}"
            );
        }
    }
    for size in [5u64, 6, 7] {
        let n = if size == 5 { 2 } else { 4 };
        for w in 0..n {
            let mut seq = bases();
            seq.push(ldg(24, size, 0, 20));
            seq.push(movr(12, 24 + w));
            let m = module(&seq);
            for r in &rows {
                assert_eq!(
                    run(&m, *r),
                    r[w as usize],
                    "LDG size {size} word {w} on {r:08x?}"
                );
            }
        }
    }
    // Stores: the row's words to the output slot past R12's, read back.
    for (size, n) in [(4u64, 1u64), (5, 2), (6, 4)] {
        for w in 0..n {
            let mut seq = bases();
            seq.push(stg(4, size, 0x20));
            seq.push(ldg(12, 4, 0x20 + 4 * w, 22));
            let m = module(&seq);
            for r in &rows {
                assert_eq!(
                    run(&m, *r),
                    r[w as usize],
                    "STG size {size} word {w} on {r:08x?}"
                );
            }
        }
    }
    for (size, want) in [
        (
            0u64,
            (|r: [u32; 4]| (r[1] & !0xff) | (r[0] & 0xff)) as fn([u32; 4]) -> u32,
        ),
        (2, |r| (r[1] & !0xffff) | (r[0] & 0xffff)),
    ] {
        let mut seq = bases();
        seq.push(stg(5, 4, 0x20));
        seq.push(stg(4, size, 0x20));
        seq.push(ldg(12, 4, 0x20, 22));
        let m = module(&seq);
        for r in &rows {
            assert_eq!(run(&m, *r), want(*r), "STG size {size} on {r:08x?}");
        }
    }
}

/// `STS` then `LDS` of every size at a shared address, in one lane; across lanes, each lane's word read back by
/// its neighbour after `BAR.SYNC 0`.
#[test]
fn maxwell_shared_memory_and_the_barrier() {
    let rows = int_rows();
    let sts = |s: u64, size: u64, a: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Sts,
            Src::None,
            &[("Dest", s), ("SrcA", a), ("LsSize", size), ("Imm24", off)],
        )))
    };
    let lds = |d: u64, size: u64, a: u64, off: u64, u: u64| {
        ok(lower(&maxwell(
            Op::Lds,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", a),
                ("LsSize", size),
                ("Imm24", off),
                ("U", u),
            ],
        )))
    };
    for (size, want) in [
        (0u64, (|r: [u32; 4]| r[0] & 0xff) as fn([u32; 4]) -> u32),
        (1, |r| sx(r[0], 8)),
        (2, |r| r[0] & 0xffff),
        (3, |r| sx(r[0], 16)),
        (4, |r| r[0]),
    ] {
        let seq = [sts(4, size, 255, 0x40), lds(12, size, 255, 0x40, 1)];
        let m = module(&seq);
        for r in &rows {
            assert_eq!(run(&m, *r), want(*r), "STS/LDS size {size} on {r:08x?}");
        }
    }
    for (size, n) in [(5u64, 2u64), (6, 4)] {
        for w in 0..n {
            let seq = [
                sts(4, size, 255, 0x10),
                lds(24, size, 255, 0x10, 0),
                movr(12, 24 + w),
            ];
            let m = module(&seq);
            for r in &rows {
                assert_eq!(
                    run(&m, *r),
                    r[w as usize],
                    "STS/LDS size {size} word {w} on {r:08x?}"
                );
            }
        }
    }
    // Lane k stores its R4 at 4k; after the barrier it reads lane (k + 1) % 64's.
    let s2r = ok(lower(&maxwell(
        Op::S2r,
        Src::None,
        &[("Dest", 30), ("SReg", 33)],
    )));
    let shl = ok(lower(&maxwell(
        Op::Shl,
        Src::Imm,
        &[("Dest", 31), ("SrcA", 30), ("Imm20", 2)],
    )));
    let next = ok(lower(&maxwell(
        Op::Iadd,
        Src::Imm32,
        &[("Dest", 32), ("SrcA", 31), ("Imm32", 4)],
    )));
    let wrap = ok(lower(&maxwell(
        Op::Lop,
        Src::Imm32,
        &[("Dest", 32), ("SrcA", 32), ("Imm32", 0xff), ("LogicOp", 0)],
    )));
    let bar = ok(lower(&maxwell(
        Op::Bar,
        Src::None,
        &[("SrcA", 0), ("AFixBar", 1), ("Imm12", 0xff), ("SrcPred", 7)],
    )));
    let g = group_module(&[
        s2r,
        shl,
        next,
        wrap,
        sts(4, 4, 31, 0),
        bar,
        lds(12, 4, 32, 0, 0),
    ]);
    let lrows = lane_rows(64, 23);
    let got = run_group(&g, 64, [0; 3], &lrows);
    for k in 0..64 {
        assert_eq!(got[k], lrows[(k + 1) % 64][0], "lane {k} after the barrier");
    }
}

/// PTX's `atom` operations on 32-bit words: the new value from the old one and the operand.
fn atom32(op: u64, signed: bool, old: u32, b: u32) -> u32 {
    match op {
        0 => old.wrapping_add(b),
        1 if signed => (old as i32).min(b as i32) as u32,
        1 => old.min(b),
        2 if signed => (old as i32).max(b as i32) as u32,
        2 => old.max(b),
        3 => {
            if old >= b {
                0
            } else {
                old + 1
            }
        }
        4 => {
            if old == 0 || old > b {
                b
            } else {
                old - 1
            }
        }
        5 => old & b,
        6 => old | b,
        7 => old ^ b,
        _ => b,
    }
}

/// `ATOMS.op.type Rd, [Ra+imm], Rb` on a word `STS` set: the old value in Rd and the new one in memory, for every
/// operation and both 32-bit types; and 64 lanes each adding one to one word see every old value from 0 to 63
/// once.
#[test]
fn maxwell_shared_atomics_apply_every_operation() {
    let rows = int_rows();
    let sts = ok(lower(&maxwell(
        Op::Sts,
        Src::None,
        &[("Dest", 4), ("SrcA", 255), ("LsSize", 4), ("Imm24", 0x30)],
    )));
    let lds = ok(lower(&maxwell(
        Op::Lds,
        Src::None,
        &[("Dest", 12), ("SrcA", 255), ("LsSize", 4), ("Imm24", 0x30)],
    )));
    for op in 0..9u64 {
        for size in [0u64, 1] {
            let atoms = |d: u64| {
                ok(lower(&maxwell(
                    Op::Atoms,
                    Src::None,
                    &[
                        ("Dest", d),
                        ("SrcA", 255),
                        ("SrcB", 5),
                        ("Imm22", 0x30 / 4),
                        ("AtomsSize", size),
                        ("AtomOp", op),
                    ],
                )))
            };
            let old = module(&[sts.clone(), atoms(12)]);
            let new = module(&[sts.clone(), atoms(13), lds.clone()]);
            for r in &rows {
                assert_eq!(run(&old, *r), r[0], "ATOMS {op} {size} old on {r:08x?}");
                assert_eq!(
                    run(&new, *r),
                    atom32(op, size == 1, r[0], r[1]),
                    "ATOMS {op} {size} new on {r:08x?}"
                );
            }
        }
    }
    let one = ok(lower(&maxwell(
        Op::Mov,
        Src::Imm32,
        &[("Dest", 5), ("Imm32", 1), ("QuadMask", 0xf)],
    )));
    let add = ok(lower(&maxwell(
        Op::Atoms,
        Src::None,
        &[
            ("Dest", 12),
            ("SrcA", 255),
            ("SrcB", 5),
            ("Imm22", 0),
            ("AtomOp", 0),
        ],
    )));
    let got = run_group(&group_module(&[one, add]), 64, [0; 3], &lane_rows(64, 5));
    let mut seen = got.clone();
    seen.sort_unstable();
    assert_eq!(seen, (0..64).collect::<Vec<u32>>(), "64 shared adds");
}

/// `ATOM.E.op.type Rd, [Ra+imm], Rb` and `RED.E.op.type [Ra+imm], Rb` on a global word `STG` set: the old value
/// and the new one, for every operation of the 32-bit types, ADD.F32.FTZ.RN, and the 64-bit types' operations
/// on register pairs; 64 lanes adding one to one word through `RED` leave 64.
#[test]
fn maxwell_global_atomics_apply_every_operation() {
    let rows = int_rows();
    let stg = |s: u64, size: u64| {
        ok(lower(&maxwell(
            Op::Stg,
            Src::None,
            &[
                ("Dest", s),
                ("SrcA", 22),
                ("LsSize", size),
                ("Imm24", 0x20),
                ("E", 1),
            ],
        )))
    };
    let ldg = |d: u64| {
        ok(lower(&maxwell(
            Op::Ldg,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", 22),
                ("LsSize", 4),
                ("Imm24", 0x20),
                ("E", 1),
            ],
        )))
    };
    let atom = |d: u64, op: u64, size: u64, b: u64| {
        ok(lower(&maxwell(
            Op::Atom,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", 22),
                ("SrcB", b),
                ("Imm20", 0x20),
                ("Size", size),
                ("Op", op),
                ("E", 1),
            ],
        )))
    };
    let red = |op: u64, size: u64| {
        ok(lower(&maxwell(
            Op::Red,
            Src::None,
            &[
                ("SrcB", 5),
                ("SrcA", 22),
                ("Imm20", 0x20),
                ("RedSize", size),
                ("RedOp", op),
                ("E", 1),
            ],
        )))
    };
    for op in 0..9u64 {
        for size in [0u64, 1] {
            let mut old = bases();
            old.extend([stg(4, 4), atom(12, op, size, 5)]);
            let mut new = bases();
            new.extend([stg(4, 4), atom(13, op, size, 5), ldg(12)]);
            let (old, new) = (module(&old), module(&new));
            let reduced = (op < 8).then(|| {
                let mut v = bases();
                v.extend([stg(4, 4), red(op, size), ldg(12)]);
                module(&v)
            });
            for r in &rows {
                let want = atom32(op, size == 1, r[0], r[1]);
                assert_eq!(run(&old, *r), r[0], "ATOM {op} {size} old on {r:08x?}");
                assert_eq!(run(&new, *r), want, "ATOM {op} {size} new on {r:08x?}");
                if let Some(m) = &reduced {
                    assert_eq!(run(m, *r), want, "RED {op} {size} on {r:08x?}");
                }
            }
        }
    }
    // ADD.F32.FTZ.RN: the sum rounded to nearest, a denormal operand or result flushed to zero.
    let mut seq = bases();
    seq.extend([stg(4, 4), atom(13, 0, 3, 5), ldg(12)]);
    let m = module(&seq);
    let ftz = |x: f32| {
        if x.is_subnormal() {
            0.0f32.copysign(x)
        } else {
            x
        }
    };
    for r in float_rows() {
        let (a, b) = (ftz(f32::from_bits(r[0])), ftz(f32::from_bits(r[1])));
        let want = ftz(a + b);
        let got = run(&m, r);
        assert!(
            got == want.to_bits() || (is_nan(got) && want.is_nan()),
            "ATOM.ADD.F32 on {r:08x?}: {got:08x} want {:08x}",
            want.to_bits()
        );
    }
    // 64-bit: R4:R5 the old pair, R6:R7 the operand.
    for (op, size) in [
        (0u64, 2u64),
        (1, 2),
        (2, 2),
        (5, 2),
        (6, 2),
        (7, 2),
        (8, 2),
        (1, 5),
        (2, 5),
        (0, 5),
    ] {
        for w in 0..2u64 {
            let mut seq = bases();
            seq.extend([stg(4, 5), atom(14, op, size, 6), movr(12, 14 + w)]);
            let old = module(&seq);
            let mut seq = bases();
            seq.extend([stg(4, 5), atom(14, op, size, 6)]);
            seq.push(ok(lower(&maxwell(
                Op::Ldg,
                Src::None,
                &[
                    ("Dest", 12),
                    ("SrcA", 22),
                    ("LsSize", 4),
                    ("Imm24", 0x20 + 4 * w),
                    ("E", 1),
                ],
            ))));
            let new = module(&seq);
            for r in &rows {
                let a = u64::from(r[0]) | (u64::from(r[1]) << 32);
                let b = u64::from(r[2]) | (u64::from(r[3]) << 32);
                let n = match op {
                    0 => a.wrapping_add(b),
                    1 if size == 5 => (a as i64).min(b as i64) as u64,
                    1 => a.min(b),
                    2 if size == 5 => (a as i64).max(b as i64) as u64,
                    2 => a.max(b),
                    5 => a & b,
                    6 => a | b,
                    7 => a ^ b,
                    _ => b,
                };
                assert_eq!(
                    run(&old, *r),
                    (a >> (32 * w)) as u32,
                    "ATOM {op} {size} old word {w}"
                );
                assert_eq!(
                    run(&new, *r),
                    (n >> (32 * w)) as u32,
                    "ATOM {op} {size} new word {w}"
                );
            }
        }
    }
    // Every lane of a workgroup adds one to lane 0's slot past R12.
    let mut seq = bases();
    seq.push(ok(lower(&maxwell(
        Op::Mov,
        Src::Imm32,
        &[("Dest", 5), ("Imm32", 1), ("QuadMask", 0xf)],
    ))));
    seq.push(red(0, 0));
    seq.push(ok(lower(&maxwell(
        Op::Bar,
        Src::None,
        &[("SrcA", 0), ("AFixBar", 1), ("Imm12", 0xff), ("SrcPred", 7)],
    ))));
    seq.push(ldg(12));
    let g = group_module(&seq);
    let got = run_group(&g, 64, [0; 3], &lane_rows(64, 3));
    assert!(
        got.iter().all(|x| *x == 64),
        "64 global reductions: {got:?}"
    );
}

/// Ryujinx's `SetIaddFlags` for `d = a + b (+ carry)`: zero (and-ed with the old zero flag for `.X`), sign,
/// carry, overflow.
fn iadd_flags(a: u32, b: u32, x: bool, cin: bool, zin: bool) -> (u32, [bool; 4]) {
    let d = a.wrapping_add(b).wrapping_add(u32::from(x && cin));
    let c = if x { d < a || (d == a && cin) } else { d < a };
    let v = ((d ^ a) & !(a ^ b)) >> 31 == 1;
    let z = d == 0 && (!x || zin);
    (d, [z, (d as i32) < 0, c, v])
}

/// `IADD.CC` in a program that reads the zero, sign or overflow flag sets all four flags (Ryujinx's
/// `SetIaddFlags`), and `IADD.X.CC` after it chains the carry and the zero flag; every condition code test then
/// reads them.
#[test]
fn maxwell_dset_masks() {
    for (cmp, bf) in [(4, 0), (12, 1)] {
        let i = ok(lower(&maxwell(
            Op::Dset,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 6),
                ("FComp", cmp),
                ("BVal", bf),
                ("SrcPred", 7),
            ],
        )));
        let m = module(&[i]);
        for (a, b) in [
            (1.0_f64, -2.0_f64),
            (-0.0, 0.0),
            (f64::NAN, 1.0),
            (1.0, f64::INFINITY),
            (f64::from_bits(1), 0.0),
        ] {
            let yes = a > b || (cmp == 12 && (a.is_nan() || b.is_nan()));
            let expect = if !yes {
                0
            } else if bf == 1 {
                1f32.to_bits()
            } else {
                u32::MAX
            };
            let (x, y) = (a.to_bits(), b.to_bits());
            assert_eq!(
                run(&m, [x as u32, (x >> 32) as u32, y as u32, (y >> 32) as u32]),
                expect
            );
        }
    }
}

#[test]
fn maxwell_double_minmax_bits() {
    let nan = 0x7ff8_dead_beef_1234_u64;
    let signaling = 0xfff0_0000_0000_0021_u64;
    let quiet = 0xfff8_0000_0000_0021_u64;
    let neg_zero = 1_u64 << 63;
    for max in [false, true] {
        let i = ok(lower(&maxwell(
            Op::Dmnmx,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 6),
                ("SrcPred", 7),
                ("SrcPredInv", max as u64),
            ],
        )));
        let lo = module(std::slice::from_ref(&i));
        let hi = module(&[i, movr(12, 13)]);
        for (a, b, min_bits, max_bits) in [
            (0, neg_zero, neg_zero, 0),
            (neg_zero, 0, neg_zero, 0),
            (neg_zero, neg_zero, neg_zero, neg_zero),
            (neg_zero | 1, 1, neg_zero | 1, 1),
            (nan, 1, 1, 1),
            (neg_zero, signaling, neg_zero, neg_zero),
            (nan, signaling, quiet, quiet),
            (signaling, nan, nan, nan),
        ] {
            let row = [a as u32, (a >> 32) as u32, b as u32, (b >> 32) as u32];
            let actual = u64::from(run(&lo, row)) | (u64::from(run(&hi, row)) << 32);
            assert_eq!(
                actual,
                if max { max_bits } else { min_bits },
                "{a:x} {b:x} max={max}"
            );
        }
    }
}

#[test]
fn maxwell_divide_fast_path_predicate() {
    let select = ok(lower(&maxwell(
        Op::Sel,
        Src::Imm,
        &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 1)],
    )));
    let one = 1f32.to_bits();
    for (word, src) in [
        (0x5c88_0000_0057_0408, Src::Reg),
        (0x3888_003f_8007_0408_u64, Src::Imm),
        (0x4c88_0004_0017_0408, Src::CBuf),
    ] {
        let chk = relift_gpu_sm53::Inst::decode(word, 8).unwrap();
        assert_eq!((chk.op(), chk.enc.src), (Op::Fchk, src));
        let m = module(&[ok(lower(&chk)), select.clone()]);
        for (a, fast) in [
            (one, 1),
            (one | 0x8000_0000, 1),
            (0, 0),
            (1, 0),
            (0x7f80_0000, 0),
            (0xff80_0001, 0),
        ] {
            assert_eq!(run(&m, [a, one, 0, 0]), fast);
        }
        if src != Src::Imm {
            for (a, b, fast) in [
                (one, 0, 0),
                (one, 1, 0),
                (one, 0x7f7f_ffff, 0),
                (0x7f00_0000, 0x0080_0000, 0),
                (0x0080_0000, 0x4000_0000, 0),
                (one, 0xc000_0000, 1),
                (0x00d1_83e0, 0x3bb1_ba30, 0),
                (24 << 23, one, 0),
                (25 << 23, one, 1),
                (252 << 23, 252 << 23, 1),
                (253 << 23, 253 << 23, 0),
                (127 << 23, 252 << 23, 1),
                (126 << 23, 252 << 23, 0),
                (127 << 23, 1 << 23, 1),
                (128 << 23, 1 << 23, 0),
                (one, 0x8000_0000, 0),
                (one, 0x7fc0_0000, 0),
            ] {
                assert_eq!(run(&m, [a, b, 0, 0]), fast);
            }
        }
    }
}

#[test]
fn maxwell_half_constant_float_contract() {
    for (op, src) in [
        (Op::Hmul2, Src::CBuf),
        (Op::Hfma2, Src::CBuf),
        (Op::Hfma2, Src::RegCBuf),
        (Op::Hset2, Src::CBuf),
    ] {
        let word = maxwell(op, src, &[("Dest", 12), ("SrcA", 4), ("CbufSlot", 1)]).word;
        let bytes: Vec<_> = [0, word, 0xe300_0000_0007_000f, 0x50b0_0000_0007_0f00]
            .into_iter()
            .flat_map(u64::to_le_bytes)
            .collect();
        let p = relift_gpu_sm53::lower::carved_program(&bytes);
        let o = Options {
            host: HostProfile::lavapipe(),
            ..Options::default()
        };
        let s = translate_with(&p, &o).unwrap();
        assert!(s.interface.host.check_flush, "{op:?} {src:?}");
    }
}

#[test]
fn maxwell_half_constant_products() {
    let args = (1 << 34) | (2 << 20) | (7 << 16) | (4 << 8) | 12;
    for (bits, op, src, expected) in [
        (0x7880_0000_0000_0000_u64, Op::Hmul2, Src::CBuf, 0x3e01_3c00),
        (
            0x7080_0000_0000_0000 | (5 << 39),
            Op::Hfma2,
            Src::CBuf,
            0x3802_1000,
        ),
        (
            0x6080_0000_0000_0000 | (5 << 39),
            Op::Hfma2,
            Src::RegCBuf,
            0xb7fe_1000,
        ),
    ] {
        let inst = relift_gpu_sm53::Inst::decode(bits | args, 8).unwrap();
        assert_eq!((inst.op(), inst.enc.src), (op, src));
        let m = module(&[ok(lower(&inst))]);
        assert_eq!(
            run(&m, [0x3e00_3c00, 0xbc00_bc00, 0x3f80_1000, 0]),
            expected
        );
    }
}

#[test]
fn maxwell_half_constant_comparison() {
    let bits = 0x7c80_0000_0000_0000_u64
        | (1 << 49)
        | (7 << 39)
        | (1 << 34)
        | (2 << 20)
        | (7 << 16)
        | (4 << 8)
        | 12;
    let inst = relift_gpu_sm53::Inst::decode(bits, 8).unwrap();
    assert_eq!((inst.op(), inst.enc.src), (Op::Hset2, Src::CBuf));
    let m = module(&[ok(lower(&inst))]);
    assert_eq!(run(&m, [0x3e00_3c00, 0, 0x3f80_0001, 0]), 0x0000_ffff);
}

#[test]
fn maxwell_half_constant_modifiers() {
    let args = (1 << 34) | (2 << 20) | (7 << 16) | (4 << 8) | 12;
    let mul = 0x7880_0000_0000_0000_u64 | args;
    let fma = 0x7080_0000_0000_0000 | (5 << 39) | args;
    let rc = 0x6080_0000_0000_0000 | (5 << 39) | args;
    let lt = 0x7c80_0000_0000_0000 | (1 << 49) | (7 << 39) | args;
    let check = |word, row, want| {
        let i = relift_gpu_sm53::Inst::decode(word, 8).unwrap();
        assert_eq!(run(&module(&[ok(lower(&i))]), row), want, "{word:016x}");
    };
    let scalar = (1 << 47) | (1 << 49) | (1 << 51) | (1 << 53);
    check(
        fma | scalar,
        [0x3f80_0001, 1f32.to_bits(), 0x3f7f_fffe, 0],
        0xa880_0000,
    );
    check(
        rc | scalar,
        [0x3f80_0001, 0x3f7f_fffe, 1f32.to_bits(), 0],
        0xa880_0000,
    );
    check(
        fma | (2 << 57) | (1 << 52),
        [0x7c00_fc00, 0x3800_4000, 0, 0],
        0x3800_3c00,
    );
    check(mul | (2 << 39), [0x8000_0000, 0, f32::NAN.to_bits(), 0], 0);
    check(
        mul | (2 << 39),
        [0x0001_0001, 0, f32::INFINITY.to_bits(), 0],
        0,
    );
    check(mul | (2 << 39), [0x7c00_7c00, 0, 1, 0], 0);
    check(rc | (2 << 57) | (1 << 49), [0, 0, 1, 0], 0);
    check(
        mul | (1 << 43) | (1 << 44) | (1 << 54),
        [0xbc00_4000, 0, (-1f32).to_bits(), 0],
        0xbc00_c000,
    );
    check(
        mul | (1 << 39),
        [0x8001_0001, 0, 1f32.to_bits(), 0],
        0x8000_0000,
    );
    check(
        lt | (1 << 47) | (1 << 56) | (1 << 53) | (2 << 45),
        [1f32.to_bits(), 0, 0xbf80_0001, 0],
        0,
    );
    check(
        lt | (1 << 53),
        [0x3e00_3c00, 0, 0x3f80_0001, 0],
        0x0000_3c00,
    );
    check(lt, [0, 0, 1, 0], u32::MAX);
    check(lt | (1 << 54), [0, 0, 1, 0], 0);
}

#[test]
fn maxwell_half_constant_merges() {
    let args = (1 << 34) | (2 << 20) | (7 << 16) | (4 << 8) | 12;
    let seed = ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 7), ("QuadMask", 15)],
    )));
    for (bits, expected) in [
        (0x7880_0000_0000_0000_u64 | (2 << 49), 0xabcd_3c00),
        (
            0x6080_0000_0000_0000 | (3 << 49) | (5 << 39) | (1 << 56) | (2 << 53),
            0xbc00_4321,
        ),
    ] {
        let inst = relift_gpu_sm53::Inst::decode(bits | args, 8).unwrap();
        let m = module(&[seed.clone(), ok(lower(&inst))]);
        assert_eq!(
            run(&m, [0x4000_3c00, 0x4000_3c00, 1f32.to_bits(), 0xabcd_4321]),
            expected
        );
    }
}

#[test]
fn maxwell_half_products() {
    let args = (7 << 16) | (4 << 8) | 12;
    for (bits, expected) in [
        (0x5d08_0000_0000_0000_u64 | (5 << 20), 0x4600_4000_u32),
        (
            0x7800_0000_0000_0000 | (0x100 << 20) | (0x108 << 30),
            0x4600_4000,
        ),
        (0x2a00_0000_0000_0000 | (0x4200_4000 << 20), 0x4600_4000),
        (0x5d00_0000_0000_0000 | (5 << 20) | (6 << 39), 0x4700_4200),
        (
            0x7000_0000_0000_0000 | (0x100 << 20) | (0x108 << 30) | (6 << 39),
            0x4700_4200,
        ),
        (0x2800_0000_0000_0000 | (0x4200_4000 << 20), 0x4700_4200),
    ] {
        let seed = ok(lower(&maxwell(
            Op::Mov,
            Src::Reg,
            &[("Dest", 12), ("SrcA", 6), ("QuadMask", 15)],
        )));
        let op = ok(lower(
            &relift_gpu_sm53::Inst::decode(bits | args, 8).unwrap(),
        ));
        assert_eq!(
            run(
                &module(&[seed, op]),
                [0x4000_3c00, 0x4200_4000, 0x3c00_3c00, 0]
            ),
            expected
        );
    }
}

#[test]
fn maxwell_half_comparisons() {
    let args = (7 << 39) | (7 << 16) | (4 << 8) | 12;
    for (bits, expected) in [
        (
            0x5d18_0000_0000_0000_u64 | (5 << 20) | (1 << 35),
            0x0000_ffff_u32,
        ),
        (
            0x7c00_0000_0000_0000 | (0x100 << 20) | (0xf0 << 30) | (1 << 49) | (1 << 53),
            0x0000_3c00,
        ),
    ] {
        let op = ok(lower(
            &relift_gpu_sm53::Inst::decode(bits | args, 8).unwrap(),
        ));
        assert_eq!(
            run(&module(&[op]), [0x4000_3c00, 0x3c00_4000, 0, 0]),
            expected
        );
    }
}

#[test]
fn maxwell_imadsp_truncates_the_multiplier() {
    for (variant, mask) in [(0_u64, 0xff_ffff_u32), (1, 0xffff)] {
        let word = 0x5a80_0000_0000_0000_u64
            | (variant << 54)
            | (6 << 39)
            | (5 << 20)
            | (7 << 16)
            | (4 << 8)
            | 12;
        let op = ok(lower(&relift_gpu_sm53::Inst::decode(word, 8).unwrap()));
        let m = module(&[op]);
        for row in [
            [3_u32, 0xabc1_2345, 0xffff_1234, 0],
            [u32::MAX, u32::MAX, 7, 0],
        ] {
            assert_eq!(
                run(&m, row),
                row[0].wrapping_mul(row[1] & mask).wrapping_add(row[2])
            );
        }
    }
}

#[test]
fn maxwell_whole_word_video() {
    let args = (6 << 39) | (6 << 36) | (6 << 28) | (5 << 20) | (7 << 16) | (4 << 8) | 12;
    for base in [0x2024_u64, 0x4064, 0x5424, 0x5626, 0x5726, 0x5f04] {
        let op = ok(lower(
            &relift_gpu_sm53::Inst::decode((base << 48) | args, 8).unwrap(),
        ));
        let m = module(&[op]);
        for row in [[3_u32, 33, 13, 0], [u32::MAX, 2, 2, 0], [0, 0, 0, 0]] {
            let [a, b, c, _] = row;
            let value = match base {
                0x2024 => a.wrapping_add(b),
                0x4064 => u32::from(a < b),
                0x5424 => a.abs_diff(b),
                0x5626 => a.wrapping_shr(b),
                0x5726 => a.wrapping_shl(b),
                _ => a.wrapping_mul(b),
            };
            assert_eq!(run(&m, row), value.wrapping_add(c));
        }
    }
}

#[test]
fn maxwell_byte_sad() {
    let word = 0x5038_0000_0000_0000_u64
        | (6 << 39)
        | (3 << 36)
        | (4 << 32)
        | (4 << 28)
        | (5 << 20)
        | (7 << 16)
        | (4 << 8)
        | 12;
    let op = ok(lower(&relift_gpu_sm53::Inst::decode(word, 8).unwrap()));
    let m = module(&[op]);
    for row in [
        [0x00ff_0001_u32, 0xff00_0000, 9, 0],
        [0x0000_00aa, 0x0000_00aa, 7, 0],
        [u32::MAX, 0, u32::MAX, 0],
    ] {
        let expected = row[0]
            .to_le_bytes()
            .into_iter()
            .zip(row[1].to_le_bytes())
            .fold(row[2], |acc, (x, y)| {
                acc.wrapping_add(u32::from(x.abs_diff(y)))
            });
        assert_eq!(run(&m, row), expected);
    }
}

#[test]
fn maxwell_iadd_cc_sets_every_flag_where_a_program_reads_them() {
    let rows = int_rows();
    let tests: Vec<u64> = (1..15).chain(16..24).chain(30..32).collect();
    let mask = tests.iter().fold(0u32, |m, t| m | (1 << t));
    let fl = flow(mask, true);
    let iadd = |d: u64, a: u64, b: u64, x: u64| {
        ok(lower_with(
            &maxwell(
                Op::Iadd,
                Src::Reg,
                &[
                    ("Dest", d),
                    ("SrcA", a),
                    ("SrcB", b),
                    ("WriteCC", 1),
                    ("X", x),
                ],
            ),
            &fl,
        ))
    };
    let read = |t: u64| {
        vec![
            ok(lower_with(
                &maxwell(
                    Op::Csetp,
                    Src::None,
                    &[
                        ("Ccc", t),
                        ("DestPred", 0),
                        ("DestPredInv", 7),
                        ("SrcPred", 7),
                    ],
                ),
                &fl,
            )),
            ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
            ))),
        ]
    };
    for &t in &tests {
        let mut scaled = vec![ok(lower_with(
            &maxwell(
                Op::Iscadd,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("Imm5", 3),
                    ("WriteCC", 1),
                ],
            ),
            &fl,
        ))];
        scaled.extend(read(t));
        let scaled = module(&scaled);
        for r in &rows {
            let (_, [z, n, c, v]) = iadd_flags(r[0] << 3, r[1], false, false, false);
            assert_eq!(
                run(&scaled, *r),
                u32::from(!cc_ref(t, z, n, c, v)),
                "ISCADD.CC test {t} on {r:08x?}"
            );
        }
        let mut one = vec![iadd(13, 4, 5, 0)];
        one.extend(read(t));
        let mut two = vec![iadd(13, 4, 5, 0), iadd(14, 6, 7, 1)];
        two.extend(read(t));
        let (one, two) = (module(&one), module(&two));
        for r in &rows {
            let (_, f1) = iadd_flags(r[0], r[1], false, false, false);
            let want = u32::from(!cc_ref(t, f1[0], f1[1], f1[2], f1[3]));
            assert_eq!(run(&one, *r), want, "IADD.CC then test {t} on {r:08x?}");
            let (_, f2) = iadd_flags(r[2], r[3], true, f1[2], f1[0]);
            let want = u32::from(!cc_ref(t, f2[0], f2[1], f2[2], f2[3]));
            assert_eq!(run(&two, *r), want, "IADD.X.CC then test {t} on {r:08x?}");
        }
    }
    // The sums themselves.
    let m = module(&[iadd(13, 4, 5, 0), iadd(12, 6, 7, 1)]);
    for r in &rows {
        let (_, f1) = iadd_flags(r[0], r[1], false, false, false);
        assert_eq!(run(&m, *r), iadd_flags(r[2], r[3], true, f1[2], f1[0]).0);
    }
}

/// Ryujinx's `Vmnmx` (see the lowering): the selected parts extended, their maximum (`mx`) or minimum, then the
/// secondary operation with C.
fn vmnmx_ref([a, b, c]: [u32; 3], (asel, bsel): (u64, u64), mx: bool, vop: u64, ds: bool) -> u32 {
    let ext = |v: u32, sel: u64| -> i64 {
        let signed = sel & 8 != 0;
        let (at, w) = match sel & 7 {
            s @ 0..=3 => (8 * s as u32, 8),
            s @ 4..=5 => (16 * (s as u32 - 4), 16),
            _ => (0, 32),
        };
        let x = if w == 32 {
            v
        } else {
            (v >> at) & ((1 << w) - 1)
        };
        if signed {
            i64::from(sx(x, w) as i32)
        } else {
            i64::from(x)
        }
    };
    let (x, y) = (ext(a, asel), ext(b, bsel));
    let r = (if mx { x.max(y) } else { x.min(y) }) as u32;
    let ins = |at: u32, w: u32| {
        let m = (((1u64 << w) - 1) as u32) << at;
        (c & !m) | ((r << at) & m)
    };
    match vop {
        0 => ins(16, 16),
        1 => ins(0, 16),
        2 => ins(0, 8),
        3 => ins(16, 8),
        4 => r.wrapping_add(c),
        5 if ds => (r as i32).min(c as i32) as u32,
        5 => r.min(c),
        6 if ds => (r as i32).max(c as i32) as u32,
        _ => r.max(c),
    }
}

#[test]
fn maxwell_vmnmx_selects_compares_and_combines() {
    let rows = int_rows();
    for (asel, bsel) in [
        (6u64, 6u64),
        (14, 14),
        (0, 3),
        (9, 10),
        (4, 5),
        (13, 12),
        (14, 8),
    ] {
        for mx in [0u64, 1] {
            for vop in 0..7u64 {
                for ds in [0u64, 1] {
                    let i = maxwell(
                        Op::Vmnmx,
                        Src::None,
                        &[
                            ("Dest", 12),
                            ("SrcA", 4),
                            ("SrcB", 5),
                            ("SrcC", 6),
                            ("ASelect", asel),
                            ("BSelect", bsel),
                            ("Mn", mx),
                            ("VideoOp", vop),
                            ("DFormat", ds),
                            ("BVideo", 1),
                        ],
                    );
                    let m = module(&[ok(lower(&i))]);
                    for r in &rows {
                        let want =
                            vmnmx_ref([r[0], r[1], r[2]], (asel, bsel), mx == 1, vop, ds == 1);
                        assert_eq!(
                            run(&m, *r),
                            want,
                            "VMNMX {asel} {bsel} mx {mx} op {vop} ds {ds} on {r:08x?}"
                        );
                    }
                }
            }
        }
    }
    // The immediate B: Imm16, sign-extended where B's select is signed.
    for (bsign, imm) in [(0u64, 0x8001u64), (8, 0x8001), (8, 0x0002)] {
        let i = maxwell(
            Op::Vmnmx,
            Src::None,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("Imm16", imm),
                ("SrcC", 6),
                ("ASelect", 6 | bsign),
                ("BSelect", bsign),
                ("Mn", 1),
                ("VideoOp", 6),
                ("DFormat", 1),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let b = if bsign != 0 {
            sx(imm as u32, 16)
        } else {
            imm as u32
        };
        for r in &rows {
            let want = vmnmx_ref([r[0], b, r[2]], (6 | bsign, 6 | bsign), true, 6, true);
            assert_eq!(
                run(&m, *r),
                want,
                "VMNMX imm {imm:#x} sign {bsign} on {r:08x?}"
            );
        }
    }
}

/// The binary16 nearest `x` (binary32 bits) with ties to even, overflow to infinity and a NaN as `0x7fff`; with
/// `ftz` a subnormal result is the signed zero.
fn f32_to_half(x: u32, ftz: bool) -> u32 {
    let s = (x >> 16) & 0x8000;
    let a = x & 0x7fff_ffff;
    if a > 0x7f80_0000 {
        return 0x7fff;
    }
    let v = f64::from(f32::from_bits(a));
    let exp = |v: f64| ((v.to_bits() >> 52) as i32) - 1023;
    let e = if v < 2f64.powi(-14) { -14 } else { exp(v) };
    let ulp = 2f64.powi(e - 10);
    let r = (v / ulp).round_ties_even() * ulp;
    if r >= 65536.0 {
        return s | 0x7c00;
    }
    let h = if r < 2f64.powi(-14) {
        (r / 2f64.powi(-24)) as u32
    } else {
        let e = exp(r);
        (((e + 15) as u32) << 10) | ((r / 2f64.powi(e) * 1024.0) as u32 - 1024)
    };
    if ftz && h < 0x400 { s } else { s | h }
}

/// The two binary32 lanes a half source gives: its halves (low, high) after the swizzle (0 both, 1 the word as one
/// binary32, 2 the low half twice, 3 the high half twice), then the absolute value and negation, widened exactly;
/// with `ftz` a subnormal reads as the signed zero.
fn half_lanes(w: u32, swz: u64, neg: bool, abs: bool, ftz: bool) -> [u32; 2] {
    let flush = |b: u32, e: u32, m: u32| if ftz && b & e == 0 { b & !m } else { b };
    if swz == 1 {
        let mut b = if abs { w & 0x7fff_ffff } else { w };
        if neg {
            b ^= 0x8000_0000;
        }
        let b = flush(b, 0x7f80_0000, 0x7fff_ffff);
        return [b, b];
    }
    let (lo, hi) = (w & 0xffff, w >> 16);
    let (l, h) = match swz {
        2 => (lo, lo),
        3 => (hi, hi),
        _ => (lo, hi),
    };
    [l, h].map(|x| {
        let x = if abs { x & 0x7fff } else { x };
        let x = if neg { x ^ 0x8000 } else { x };
        let x = flush(x, 0x7c00, 0x7fff);
        if x & 0x7fff > 0x7c00 {
            0x7fff_ffff
        } else {
            half_to_f32(x as u16).to_bits()
        }
    })
}

/// A binary32 result as the mixed form gives it: a NaN canonical, with `ftz` a subnormal the signed zero, and with
/// `sat` clamped to [0, 1].
fn wide_result(r: f32, ftz: bool, saturate: bool) -> u32 {
    let mut b = if r.is_nan() { 0x7fff_ffff } else { r.to_bits() };
    if ftz && b & 0x7f80_0000 == 0 {
        b &= 0x8000_0000;
    }
    if saturate { sat(b) } else { b }
}

/// Half rows: R4 and R5 made of binary16 edges (zeros, subnormals, the largest finite, infinities, NaN), R6 a
/// binary32 edge (zeros, subnormals, halfway cases between binary16 values, overflow) and R7 a distinct old value.
fn half_rows() -> Vec<[u32; 4]> {
    let halves = [
        0u32, 0x8000, 0x0001, 0x8001, 0x03ff, 0x3c00, 0xbc00, 0x7bff, 0x7c00, 0xfc00, 0x7e00,
        0x3555,
    ];
    let wides = [
        0u32,
        0x8000_0000,
        1,
        0x8000_0001,
        0x0080_0000,
        0x3f80_1000,
        0x3f80_3000,
        0xbf80_1000,
        0x477f_e000,
        0x477f_f000,
        0x7f80_0000,
        0xff80_0000,
        0x7fc0_0000,
        0xffc0_0001,
        0x3380_0000,
        0x3300_0000,
        0x33c0_0000,
        0x3eaa_aaab,
    ];
    let mut v = Vec::new();
    for (n, &c) in wides.iter().enumerate() {
        for (k, &lo) in halves.iter().enumerate() {
            let hi = halves[(k + n) % halves.len()];
            let b = halves[(k * 5 + n) % halves.len()] | (halves[(k + 3 * n) % halves.len()] << 16);
            v.push([lo | (hi << 16), b, c, 0x1234_5678 ^ c]);
        }
    }
    v
}

/// HADD2 with a constant: each lane of A widened, plus the constant read as one binary32 on both lanes, rounded
/// to binary32 then to binary16 (Ryujinx's Hadd2C and GetHalfPacked); the F32 output is the low lane's sum and
/// the merge outputs keep the other half of the destination (here R7 first).
#[test]
fn maxwell_hadd2_adds_a_binary32_constant_on_each_lane() {
    let mov = ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 7), ("QuadMask", 0xf)],
    )));
    let configs: [[u64; 8]; 8] = [
        [4, 0, 0, 0, 0, 0, 0, 0],
        [255, 2, 1, 0, 0, 2, 0, 0],
        [255, 2, 1, 0, 0, 3, 0, 0],
        [4, 3, 0, 1, 1, 1, 1, 0],
        [4, 2, 1, 0, 1, 0, 0, 1],
        [4, 1, 0, 1, 0, 0, 1, 1],
        [4, 0, 0, 0, 0, 1, 0, 0],
        [4, 0, 1, 1, 0, 0, 1, 0],
    ];
    for [a, swz, neg_a, neg_b, abs_b, ofmt, sat_, ftz] in configs {
        let i = maxwell(
            Op::Hadd2,
            Src::CBuf,
            &[
                ("Dest", 12),
                ("SrcA", a),
                ("CbufSlot", 1),
                ("CbufOffset", 2),
                ("ASwizzle", swz),
                ("NegA", neg_a),
                ("NegB", neg_b),
                ("AbsB", abs_b),
                ("OFmt", ofmt),
                ("Sat", sat_),
                ("Ftz", ftz),
            ],
        );
        let m = module(&[mov.clone(), ok(lower(&i))]);
        let (ftz, saturate) = (ftz != 0, sat_ != 0);
        for r in half_rows() {
            let x = half_lanes(if a == 255 { 0 } else { r[0] }, swz, neg_a != 0, false, ftz);
            let y = half_lanes(r[2], 1, neg_b != 0, abs_b != 0, ftz);
            let lane =
                |k: usize| wide_result(f32::from_bits(x[k]) + f32::from_bits(y[k]), ftz, saturate);
            let h = |k: usize| f32_to_half(lane(k), ftz);
            let want = match ofmt {
                0 => h(0) | (h(1) << 16),
                1 => lane(0),
                2 => (r[3] & 0xffff_0000) | h(0),
                _ => (r[3] & 0xffff) | (h(1) << 16),
            };
            assert_eq!(run(&m, r), want, "HADD2 {i:?} on {r:08x?}");
        }
    }
}

/// HADD2_32I: the immediate's low 16 bits are the low lane's half and its high 16 bits the high lane's, added to
/// A's halves with one rounding to binary16 (Ryujinx's Hadd232i).
#[test]
fn maxwell_hadd2_adds_a_full_immediate() {
    for (imm, swz, neg_a, sat_, ftz) in [
        (0x3c00_4000u64, 0u64, 0u64, 0u64, 0u64),
        (0xbc00_0001, 2, 1, 0, 1),
        (0x7c00_8001, 3, 0, 1, 0),
        (0x0400_7bff, 0, 1, 1, 1),
    ] {
        let i = maxwell(
            Op::Hadd2,
            Src::Imm32,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("Imm", imm),
                ("ASwizzle", swz),
                ("NegA", neg_a),
                ("Sat", sat_),
                ("Ftz", ftz),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let ftz = ftz != 0;
        for r in half_rows() {
            let x = half_lanes(r[0], swz, neg_a != 0, false, ftz);
            let y = half_lanes(imm as u32, 0, false, false, ftz);
            let h = |k: usize| {
                let s = f32::from_bits(x[k]) + f32::from_bits(y[k]);
                let h = f32_to_half(wide_result(s, false, false), ftz);
                if sat_ == 0 {
                    h
                } else if h & 0x7fff > 0x7c00 || h & 0x8000 != 0 {
                    0
                } else {
                    h.min(0x3c00)
                }
            };
            assert_eq!(
                run(&m, r),
                h(0) | (h(1) << 16),
                "HADD2_32I {imm:08x} on {r:08x?}"
            );
        }
    }
}

/// One lane of the mixed form: `x op y` (or `x * y + z`) in binary32 rounded once, then flushed with `ftz`,
/// saturated with `sat`.
fn mixed_lane(kind: u8, x: u32, y: u32, z: u32, ftz: bool, saturate: bool) -> u32 {
    let (x, y, z) = (f32::from_bits(x), f32::from_bits(y), f32::from_bits(z));
    let r = match kind {
        0 => x + y,
        1 => x * y,
        _ => x.mul_add(y, z),
    };
    wide_result(r, ftz, saturate)
}

/// The packed result of the mixed form with output format `ofmt` (binary16, F32, MRG_H0, MRG_H1) from its two
/// binary32 lanes, the destination holding `old` first.
fn mixed_out(lanes: [u32; 2], ofmt: u64, ftz: bool, old: u32) -> u32 {
    let h = |k: usize| f32_to_half(lanes[k], ftz);
    match ofmt {
        0 => h(0) | (h(1) << 16),
        1 => lanes[0],
        2 => (old & 0xffff_0000) | h(0),
        _ => (old & 0xffff) | (h(1) << 16),
    }
}

/// HADD2, HMUL2 and HFMA2 with a source read as F32: that source is one binary32 on both lanes, the halves of the
/// others are widened, each lane computed in binary32 (Ryujinx's EmitHadd2Hmul2 and EmitHfma2) and packed by the
/// output format (here R12 holds R7 first for the merge outputs).
#[test]
fn maxwell_half_arithmetic_reads_a_source_as_f32() {
    let mov = ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 7), ("QuadMask", 0xf)],
    )));
    struct Case {
        op: Op,
        swz: [u64; 3],
        neg: [u64; 3],
        abs: [u64; 2],
        ofmt: u64,
        sat: u64,
        ftz: u64,
    }
    let cases = [
        Case {
            op: Op::Hadd2,
            swz: [1, 2, 0],
            neg: [0, 1, 0],
            abs: [0, 0],
            ofmt: 2,
            sat: 0,
            ftz: 0,
        },
        Case {
            op: Op::Hadd2,
            swz: [1, 3, 0],
            neg: [0, 1, 0],
            abs: [0, 0],
            ofmt: 3,
            sat: 0,
            ftz: 0,
        },
        Case {
            op: Op::Hadd2,
            swz: [1, 1, 0],
            neg: [0, 1, 0],
            abs: [1, 0],
            ofmt: 1,
            sat: 1,
            ftz: 0,
        },
        Case {
            op: Op::Hadd2,
            swz: [1, 1, 0],
            neg: [1, 0, 0],
            abs: [0, 1],
            ofmt: 0,
            sat: 1,
            ftz: 1,
        },
        Case {
            op: Op::Hadd2,
            swz: [0, 1, 0],
            neg: [0, 0, 0],
            abs: [0, 0],
            ofmt: 2,
            sat: 0,
            ftz: 0,
        },
        Case {
            op: Op::Hmul2,
            swz: [1, 1, 0],
            neg: [0, 0, 0],
            abs: [0, 0],
            ofmt: 1,
            sat: 1,
            ftz: 0,
        },
        Case {
            op: Op::Hmul2,
            swz: [2, 1, 0],
            neg: [1, 0, 0],
            abs: [1, 1],
            ofmt: 2,
            sat: 0,
            ftz: 1,
        },
        Case {
            op: Op::Hmul2,
            swz: [1, 3, 0],
            neg: [0, 0, 0],
            abs: [0, 0],
            ofmt: 0,
            sat: 0,
            ftz: 0,
        },
        Case {
            op: Op::Hfma2,
            swz: [2, 2, 1],
            neg: [0, 0, 0],
            abs: [0, 0],
            ofmt: 1,
            sat: 0,
            ftz: 0,
        },
        Case {
            op: Op::Hfma2,
            swz: [3, 2, 1],
            neg: [1, 0, 1],
            abs: [0, 0],
            ofmt: 0,
            sat: 0,
            ftz: 1,
        },
        Case {
            op: Op::Hfma2,
            swz: [1, 1, 3],
            neg: [1, 0, 0],
            abs: [0, 0],
            ofmt: 3,
            sat: 1,
            ftz: 0,
        },
    ];
    for c in cases {
        let kind = match c.op {
            Op::Hadd2 => 0u8,
            Op::Hmul2 => 1,
            _ => 2,
        };
        let mut fields = vec![
            ("Dest", 12),
            ("SrcA", 4),
            ("SrcB", 6),
            ("ASwizzle", c.swz[0]),
            ("BSwizzle", c.swz[1]),
            ("NegA", c.neg[0]),
            ("OFmt", c.ofmt),
            ("Sat", c.sat),
        ];
        match c.op {
            Op::Hadd2 => fields.extend([
                ("NegB", c.neg[1]),
                ("AbsA", c.abs[0]),
                ("AbsB", c.abs[1]),
                ("Ftz", c.ftz),
            ]),
            Op::Hmul2 => fields.extend([("AbsA", c.abs[0]), ("AbsB", c.abs[1]), ("Fmz", c.ftz)]),
            _ => fields.extend([
                ("SrcC", 5),
                ("CSwizzle", c.swz[2]),
                ("NegC", c.neg[2]),
                ("Fmz", c.ftz),
            ]),
        }
        let i = maxwell(c.op, Src::Reg, &fields);
        let m = module(&[mov.clone(), ok(lower(&i))]);
        let ftz = c.ftz != 0;
        let neg_b = kind == 0 && c.neg[1] != 0;
        let abs = |k: usize| kind < 2 && c.abs[k] != 0;
        for r in half_rows() {
            let x = half_lanes(r[0], c.swz[0], c.neg[0] != 0, abs(0), ftz);
            let y = half_lanes(r[2], c.swz[1], neg_b, abs(1), ftz);
            let z = half_lanes(r[1], c.swz[2], c.neg[2] != 0, false, ftz);
            let lanes = [0, 1].map(|k| mixed_lane(kind, x[k], y[k], z[k], ftz, c.sat != 0));
            let want = mixed_out(lanes, c.ofmt, ftz, r[3]);
            assert_eq!(run(&m, [r[0], r[1], r[2], r[3]]), want, "{i:?} on {r:08x?}");
        }
    }
}

/// The compressed-immediate forms with A read as F32: the immediate's halves are widened, A is one binary32.
#[test]
fn maxwell_half_immediates_with_a_source_read_as_f32() {
    for (op, ofmt, neg_a) in [
        (Op::Hadd2, 3u64, 0u64),
        (Op::Hadd2, 1, 1),
        (Op::Hmul2, 1, 0),
        (Op::Hfma2, 1, 0),
    ] {
        let mut fields = vec![
            ("Dest", 12),
            ("SrcA", 6),
            ("BimmH0", 0xe0),
            ("BimmH1", 0x2f0),
            ("ASwizzle", 1),
            ("OFmt", ofmt),
        ];
        if op == Op::Hfma2 {
            fields.extend([("SrcC", 4), ("CSwizzle", 3), ("NegC", 1)]);
        } else {
            fields.push(("NegA", neg_a));
        }
        let i = maxwell(op, Src::Imm, &fields);
        let mov = ok(lower(&maxwell(
            Op::Mov,
            Src::Reg,
            &[("Dest", 12), ("SrcA", 7), ("QuadMask", 0xf)],
        )));
        let m = module(&[mov, ok(lower(&i))]);
        let kind = match op {
            Op::Hadd2 => 0u8,
            Op::Hmul2 => 1,
            _ => 2,
        };
        for r in half_rows() {
            let x = half_lanes(r[2], 1, neg_a != 0, false, false);
            let y = half_lanes(0xbc00_3800, 0, false, false, false);
            let z = half_lanes(r[0], 3, true, false, false);
            let lanes = [0, 1].map(|k| mixed_lane(kind, x[k], y[k], z[k], false, false));
            assert_eq!(
                run(&m, r),
                mixed_out(lanes, ofmt, false, r[3]),
                "{i:?} on {r:08x?}"
            );
        }
    }
}

/// HSETP2 with A read as F32 compares the binary32 with each widened half of B (Ryujinx's Hsetp2R and Hsetp2I).
#[test]
fn maxwell_hsetp2_compares_a_source_read_as_f32() {
    for (src, cmp, bswz) in [(Src::Reg, 6u64, 2u64), (Src::Reg, 1, 0), (Src::Imm, 3, 0)] {
        for (pd, sel) in [(0u64, 0u64), (1, 1)] {
            let mut fields = vec![
                ("DestPred", 0),
                ("DestPredInv", 1),
                ("SrcA", 6),
                ("SrcPred", 7),
                ("ASwizzle", 1),
            ];
            let cmp_field = if src == Src::Reg { "FComp2" } else { "FComp" };
            fields.push((cmp_field, cmp));
            if src == Src::Reg {
                fields.extend([("SrcB", 4), ("BSwizzle", bswz)]);
            } else {
                fields.extend([("BimmH0", 0xe0), ("BimmH1", 0x2f0)]);
            }
            let i = maxwell(Op::Hsetp2, src, &fields);
            let select = ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", sel)],
            )));
            let m = module(&[ok(lower(&i)), select]);
            for r in half_rows() {
                let a = f32::from_bits(half_lanes(r[2], 1, false, false, false)[0]);
                let b = if src == Src::Reg {
                    half_lanes(r[0], bswz, false, false, false)
                } else {
                    half_lanes(0xbc00_3800, 0, false, false, false)
                };
                let holds = fcomp(cmp, a, f32::from_bits(b[pd as usize]));
                assert_eq!(run(&m, r), u32::from(!holds), "{i:?} P{pd} on {r:08x?}");
            }
        }
    }
}

/// The binary16 product (`kind` 1) or fused `x * y + z` (2) of binary16 lanes rounded once to nearest even: with
/// `ftz` subnormal inputs read and results write as zero, with `fmz` also a zero factor makes the product +0, with
/// `sat` the result clamped to [0, 1] (a NaN to +0). A NaN result is `0x7fff`.
fn half_op_ref(kind: u8, x: u32, y: u32, z: u32, ftz: bool, fmz: bool, saturate: bool) -> u32 {
    let flush = |h: u32| {
        if ftz && h & 0x7c00 == 0 {
            h & 0x8000
        } else {
            h
        }
    };
    let (x, y, z) = (flush(x), flush(y), if kind == 2 { flush(z) } else { 0 });
    let wide = |h: u32| half_to_f32(h as u16);
    let zero_factor = fmz && (x & 0x7fff == 0 || y & 0x7fff == 0);
    let special = [x, y, z].iter().any(|h| h & 0x7c00 == 0x7c00);
    let units = |h: u32| {
        let m = i128::from(h & 0x3ff);
        let e = (h >> 10) & 0x1f;
        let v = if e == 0 { m } else { (m | 0x400) << (e - 1) };
        if h & 0x8000 != 0 { -v } else { v }
    };
    let h = if zero_factor || special {
        let p = if zero_factor { 0.0 } else { wide(x) * wide(y) };
        let r = if kind == 2 { p + wide(z) } else { p };
        f32_to_half(if r.is_nan() { 0x7fff_ffff } else { r.to_bits() }, false)
    } else {
        let n = units(x) * units(y) + if kind == 2 { units(z) << 24 } else { 0 };
        if n == 0 {
            let p = wide(x) * wide(y);
            let r = if kind == 2 { p + wide(z) } else { p };
            (r.to_bits() >> 16) & 0x8000
        } else {
            let mag = n.unsigned_abs();
            let top = 127 - mag.leading_zeros() as i32;
            let q = (top - 48).max(-14) - 10;
            let sh = (q + 48) as u32;
            let (mut r, rem) = (mag >> sh, mag & ((1u128 << sh) - 1));
            let half = 1u128 << (sh - 1);
            if rem > half || (rem == half && r & 1 == 1) {
                r += 1;
            }
            let v = (r as f64) * 2f64.powi(q);
            let bits = (v as f32).to_bits() | if n < 0 { 0x8000_0000 } else { 0 };
            f32_to_half(bits, false)
        }
    };
    let h = flush(h);
    if !saturate {
        h
    } else if h & 0x7fff > 0x7c00 || h & 0x8000 != 0 {
        0
    } else {
        h.min(0x3c00)
    }
}

/// HMUL2 and HFMA2 of binary16 sources with a merge output or FMZ: each lane rounded once to binary16 (the SM86
/// half path; Ryujinx's EmitHfma2 rounds the fused sum to binary32 first and ignores FMZ), then MRG_H0 or MRG_H1
/// keeps the other half of the destination (R12 holds R7 first).
#[test]
fn maxwell_half_products_merge_and_flush_zero_products() {
    let mov = ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 7), ("QuadMask", 0xf)],
    )));
    for (op, ofmt, fmz, sat_, swz, neg) in [
        (Op::Hmul2, 2u64, 0u64, 0u64, [2u64, 2, 0], [0u64, 0]),
        (Op::Hmul2, 3, 0, 1, [3, 3, 0], [1, 0]),
        (Op::Hmul2, 0, 2, 0, [0, 0, 0], [0, 0]),
        (Op::Hmul2, 2, 2, 1, [2, 3, 0], [1, 0]),
        (Op::Hfma2, 2, 0, 0, [2, 2, 3], [0, 0]),
        (Op::Hfma2, 3, 0, 0, [0, 0, 0], [1, 1]),
        (Op::Hfma2, 0, 2, 0, [0, 0, 0], [0, 1]),
        (Op::Hfma2, 3, 2, 1, [3, 2, 2], [1, 0]),
    ] {
        let mut fields = vec![
            ("Dest", 12),
            ("SrcA", 4),
            ("SrcB", 5),
            ("ASwizzle", swz[0]),
            ("BSwizzle", swz[1]),
            ("OFmt", ofmt),
            ("Fmz", fmz),
            ("Sat", sat_),
            ("NegA", neg[0]),
        ];
        if op == Op::Hfma2 {
            fields.extend([("SrcC", 6), ("CSwizzle", swz[2]), ("NegC", neg[1])]);
        }
        let i = maxwell(op, Src::Reg, &fields);
        let m = module(&[mov.clone(), ok(lower(&i))]);
        let kind = if op == Op::Hmul2 { 1 } else { 2 };
        let pick = |w: u32, s: u64, k: usize| match s {
            2 => w & 0xffff,
            3 => w >> 16,
            _ if k == 0 => w & 0xffff,
            _ => w >> 16,
        };
        for r in half_rows() {
            let mut rows = vec![r];
            for k in 0..3 {
                let mut q = r;
                q[2] = [0x0000_8000, 0x7c00_fc00, 0x0001_8001][k] ^ (r[2] & 0x3c00_3c00);
                rows.push(q);
            }
            for r in rows {
                let lane = |k: usize| {
                    let x = pick(r[0], swz[0], k) ^ if neg[0] != 0 { 0x8000 } else { 0 };
                    let y = pick(r[1], swz[1], k);
                    let z = pick(r[2], swz[2], k) ^ if neg[1] != 0 { 0x8000 } else { 0 };
                    half_op_ref(kind, x, y, z, fmz != 0, fmz == 2, sat_ != 0)
                };
                let want = match ofmt {
                    2 => (r[3] & 0xffff_0000) | lane(0),
                    3 => (r[3] & 0xffff) | (lane(1) << 16),
                    _ => lane(0) | (lane(1) << 16),
                };
                let got = run(&m, [r[0], r[1], r[2], r[3]]);
                assert_eq!(got, want, "{i:?} on {r:08x?}");
            }
        }
    }
}

/// The mixed form with FMZ: a zero factor gives the product +0, so a fused result is +0 plus the addend (+0 for an
/// addend of -0).
#[test]
fn maxwell_half_fmz_product_is_positive_zero_plus_the_addend() {
    let i = maxwell(
        Op::Hfma2,
        Src::Reg,
        &[
            ("Dest", 12),
            ("SrcA", 4),
            ("SrcB", 5),
            ("SrcC", 6),
            ("ASwizzle", 1),
            ("CSwizzle", 1),
            ("Fmz", 2),
            ("OFmt", 1),
        ],
    );
    let m = module(&[ok(lower(&i))]);
    for (a, b, c, want) in [
        (0u32, 0x7c00_7c00u32, 0x8000_0000u32, 0u32),
        (0x8000_0000, 0x3c00_3c00, 0x8000_0000, 0),
        (f32::INFINITY.to_bits(), 0, 0x8000_0000, 0),
        (f32::NAN.to_bits(), 0, 0x3f80_0000, 0x3f80_0000),
        (0x0000_0001, 0x7c00_7c00, 0xbf80_0000, 0xbf80_0000),
        (0x3f80_0000, 0x4000_4000, 0x8000_0000, 0x4000_0000),
    ] {
        assert_eq!(run(&m, [a, b, c, 0]), want, "{a:08x} {b:08x} {c:08x}");
    }
}

/// HFMA2 of binary16 sources with the F32 output: the low lanes' product is exact in binary32, so the fused sum is
/// rounded once to binary32 (the mixed form; Ryujinx's EmitHfma2 keeps results[0]).
#[test]
fn maxwell_hfma2_of_halves_writes_one_f32() {
    for (swz, neg, sat_) in [
        ([0u64, 0, 0], [0u64, 0], 0u64),
        ([2, 3, 2], [1, 1], 1),
        ([3, 3, 0], [0, 1], 0),
    ] {
        let i = maxwell(
            Op::Hfma2,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 5),
                ("SrcC", 6),
                ("ASwizzle", swz[0]),
                ("BSwizzle", swz[1]),
                ("CSwizzle", swz[2]),
                ("NegA", neg[0]),
                ("NegC", neg[1]),
                ("OFmt", 1),
                ("Sat", sat_),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in half_rows() {
            let x = half_lanes(r[0], swz[0], neg[0] != 0, false, false);
            let y = half_lanes(r[1], swz[1], false, false, false);
            let z = half_lanes(r[2], swz[2], neg[1] != 0, false, false);
            let want = mixed_lane(2, x[0], y[0], z[0], false, sat_ != 0);
            assert_eq!(run(&m, r), want, "{i:?} on {r:08x?}");
        }
    }
}

/// Every binary16 value's edges for the conversion rows: zeros, subnormals, halfway and integral values, the
/// largest finite, infinities and NaNs, each in the low half of R5 with a different high half and the other way
/// round.
fn conversion_rows() -> Vec<[u32; 4]> {
    let halves = [
        0u32, 0x8000, 0x0001, 0x8001, 0x03ff, 0x0400, 0x3800, 0xb800, 0x3c00, 0xbc00, 0x3e00,
        0xbe00, 0x4100, 0xc100, 0x3bff, 0xbbff, 0x6400, 0x7bff, 0xfbff, 0x7c00, 0xfc00, 0x7e00,
        0xfe01, 0x7c01, 0x4a00, 0xca00,
    ];
    let mut v = Vec::new();
    for (k, &h) in halves.iter().enumerate() {
        let other = halves[(k * 7 + 3) % halves.len()];
        v.push([0, h | (other << 16), 0, 0]);
        v.push([0, other | (h << 16), 0, 0]);
    }
    v
}

/// The binary16 nearest `x` (binary32 bits) under the rounding `mode` (0 nearest even, 1 down, 2 up, 3 toward zero):
/// a NaN is `0x7fff`, an infinity stays, a finite overflow is infinity or the largest finite as the mode rounds it.
fn f32_to_half_mode(x: u32, mode: u32) -> u32 {
    let s = (x >> 16) & 0x8000;
    let a = x & 0x7fff_ffff;
    if a > 0x7f80_0000 {
        return 0x7fff;
    }
    if a == 0x7f80_0000 {
        return s | 0x7c00;
    }
    let neg = s != 0;
    let away = match mode {
        1 => neg,
        2 => !neg,
        _ => false,
    };
    let v = f64::from(f32::from_bits(a));
    let exp = |v: f64| ((v.to_bits() >> 52) as i32) - 1023;
    let e = if v < 2f64.powi(-14) { -14 } else { exp(v) };
    let ulp = 2f64.powi(e - 10);
    let t = v / ulp;
    let r = match mode {
        0 => t.round_ties_even(),
        _ if away => t.ceil(),
        _ => t.trunc(),
    } * ulp;
    if r >= 65536.0 || (mode == 0 && r >= 65520.0) {
        return s | if mode == 0 || away { 0x7c00 } else { 0x7bff };
    }
    s | f32_to_half((r as f32).to_bits(), false)
}

/// F2F of F16 to F16: with an integer rounding SM86 FRND.F16 of the selected half, else the half itself with its
/// sign modifiers (a NaN canonical, with .FTZ a subnormal the signed zero); the high half of the result is zero
/// (Ryujinx's EmitF2F and WriteFP).
#[test]
fn maxwell_f2f_rounds_and_copies_halves() {
    for (mode, sh, ftz, abs, neg) in [
        (5u64, 0u64, 0u64, 0u64, 0u64),
        (5, 1, 0, 0, 0),
        (5, 0, 1, 0, 1),
        (4, 1, 0, 1, 0),
        (6, 0, 0, 0, 1),
        (7, 1, 1, 1, 1),
        (0, 0, 0, 1, 0),
        (0, 1, 0, 1, 0),
        (0, 0, 1, 0, 1),
        (2, 1, 0, 0, 0),
    ] {
        let i = maxwell(
            Op::F2f,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("SrcFmt", 1),
                ("DstFmt", 1),
                ("RoundMode", mode),
                ("Sh", sh),
                ("Ftz", ftz),
                ("AbsB", abs),
                ("NegB", neg),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in conversion_rows() {
            let mut h = if sh != 0 { r[1] >> 16 } else { r[1] & 0xffff };
            if abs != 0 {
                h &= 0x7fff;
            }
            if neg != 0 {
                h ^= 0x8000;
            }
            if ftz != 0 && h & 0x7c00 == 0 {
                h &= 0x8000;
            }
            let x = half_to_f32(h as u16);
            let y = match mode {
                4 => x.round_ties_even(),
                5 => x.floor(),
                6 => x.ceil(),
                7 => x.trunc(),
                _ => x,
            };
            let want = if h & 0x7fff > 0x7c00 {
                0x7fff
            } else {
                f32_to_half(y.to_bits(), false)
            };
            assert_eq!(run(&m, r), want, "F2F mode {mode} sh {sh} on {:08x}", r[1]);
        }
    }
}

/// F2F between F16 and F32: the selected half widened exactly, or a binary32 rounded to binary16 by the float
/// rounding into the low half.
#[test]
fn maxwell_f2f_converts_between_f16_and_f32() {
    for (sh, ftz, neg) in [(0u64, 0u64, 0u64), (1, 0, 1), (0, 1, 0)] {
        let i = maxwell(
            Op::F2f,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("SrcFmt", 1),
                ("DstFmt", 2),
                ("Sh", sh),
                ("Ftz", ftz),
                ("NegB", neg),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in conversion_rows() {
            let h = if sh != 0 { r[1] >> 16 } else { r[1] & 0xffff };
            let want = half_lanes(h, 0, neg != 0, false, ftz != 0)[0];
            assert_eq!(run(&m, r), want, "F2F.F32.F16 sh {sh} on {:08x}", r[1]);
        }
    }
    for (mode, abs) in [(0u64, 0u64), (1, 0), (2, 1), (3, 0)] {
        let i = maxwell(
            Op::F2f,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 6),
                ("SrcFmt", 2),
                ("DstFmt", 1),
                ("RoundMode", mode),
                ("AbsB", abs),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in half_rows() {
            let x = if abs != 0 { r[2] & 0x7fff_ffff } else { r[2] };
            let want = f32_to_half_mode(x, mode as u32);
            assert_eq!(run(&m, r), want, "F2F.F16.F32 mode {mode} on {:08x}", r[2]);
        }
    }
}

/// F2I from F16: the selected half rounded by the mode, a NaN 0, clamped to the destination's range (Ryujinx's
/// EmitF2I clamps a 16-bit result).
#[test]
fn maxwell_f2i_converts_a_half() {
    for (dst, mode, sh, neg) in [
        (1u64, 0u64, 0u64, 0u64),
        (1, 1, 1, 0),
        (5, 2, 0, 1),
        (6, 3, 1, 0),
        (2, 0, 0, 1),
    ] {
        let i = maxwell(
            Op::F2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("SrcFmt", 1),
                ("IDstFmt", dst),
                ("RoundMode", mode),
                ("Sh", sh),
                ("NegB", neg),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let (signed, size) = (dst & 4 != 0, [8u32, 16, 32, 64][dst as usize & 3]);
        let (lo, hi) = if signed {
            (
                -(2f64.powi(size as i32 - 1)),
                2f64.powi(size as i32 - 1) - 1.0,
            )
        } else {
            (0.0, 2f64.powi(size as i32) - 1.0)
        };
        for r in conversion_rows() {
            let h = (if sh != 0 { r[1] >> 16 } else { r[1] & 0xffff })
                ^ if neg != 0 { 0x8000 } else { 0 };
            let x = f64::from(half_to_f32(h as u16));
            let y = match mode {
                0 => x.round_ties_even(),
                1 => x.floor(),
                2 => x.ceil(),
                _ => x.trunc(),
            };
            let want = if x.is_nan() {
                0
            } else {
                y.clamp(lo, hi) as i64 as u32
            };
            assert_eq!(run(&m, r), want, "F2I {dst} mode {mode} on {:08x}", r[1]);
        }
    }
}

/// Runs a Maxwell fragment program of `code` whose SPH input map word 6 is `imap` with generic input `loc`
/// component `c` holding `inputs(loc, c)` and FragCoord `frag`, and returns the red, green and blue of its color
/// target 0 (no alpha, so no alpha to coverage).
fn fragment_run(
    code: &[u64],
    imap: u32,
    inputs: impl Fn(u32, u32) -> f32,
    frag: [f32; 4],
) -> [u32; 3] {
    use relift_gpu_spvi::io_key;
    let mut sph = [0u32; 20];
    sph[0] = 2 | (3 << 5) | (5 << 10);
    sph[6] = imap;
    sph[18] = 0x7;
    let mut bytes: Vec<u8> = sph.iter().flat_map(|w| w.to_le_bytes()).collect();
    let exit = 0xe300_0000_0007_000f_u64;
    let mut words = code.to_vec();
    words.push(exit);
    for bundle in words.chunks(3) {
        bytes.extend(0u64.to_le_bytes());
        for w in bundle
            .iter()
            .copied()
            .chain(std::iter::repeat(exit))
            .take(3)
        {
            bytes.extend(w.to_le_bytes());
        }
    }
    let shader = relift_gpu_sm53::lower::carved_program(&bytes);
    let s = crate::common::translate(&shader).unwrap_or_else(|e| panic!("{e}"));
    let module = Module::parse(&s.spirv);
    let base = 0x20_000u64;
    let mut region = Vec::new();
    let mut io = HashMap::new();
    for loc in 0..4u32 {
        io.insert(io_key(1, loc, false), base + region.len() as u64);
        for c in 0..4 {
            region.extend(inputs(loc, c).to_bits().to_le_bytes());
        }
    }
    io.insert(io_key(1, 15, true), base + region.len() as u64);
    for v in frag {
        region.extend(v.to_bits().to_le_bytes());
    }
    let out = base + region.len() as u64;
    io.insert(io_key(3, 0, false), out);
    region.extend([0u8; 16]);
    let env = relift_gpu_spvi::Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: Default::default(),
        arrays: Default::default(),
        images: Default::default(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: false,
        io,
    };
    let mut run = relift_gpu_spvi::Run::new(
        &module,
        &env,
        relift_gpu_spvi::Memory {
            regions: vec![(base, region)],
        },
    );
    run.main();
    std::array::from_fn(|c| run.mem.read(out + 4 * c as u64, 4) as u32)
}

/// AL2P (with its destination predicate) gives `Ra + Imm11` and IPA.IDX reads the generic input component at that
/// address at run time, as Ryujinx's Al2p and Ipa: times FragCoord.w for a perspective input (none for a linear
/// one, as for a direct IPA of it), then times the multiplier with .MUL and clamped with .SAT. The destination may
/// be the index register; an address off the generic inputs reads zero.
#[test]
fn maxwell_indexed_ipa_reads_the_input_at_the_al2p_address() {
    let mov = |d: u64, v: u32| {
        maxwell(
            Op::Mov,
            Src::Imm32,
            &[("Dest", d), ("Imm32", u64::from(v)), ("QuadMask", 0xf)],
        )
        .word
    };
    let al2p = |d: u64, a: u64, imm: u64, p: u64| {
        maxwell(
            Op::Al2p,
            Src::None,
            &[("Dest", d), ("SrcA", a), ("Imm11", imm), ("DestPred", p)],
        )
        .word
    };
    let ipa = |d: u64, a: u64, b: u64, op: u64, sat: u64, p: u64| {
        maxwell(
            Op::Ipa,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", a),
                ("SrcB", b),
                ("SrcC", 255),
                ("IpaOp", op),
                ("Sat", sat),
                ("Idx", 1),
                ("Imm10", 0x80),
                ("SrcPred", p),
            ],
        )
        .word
    };
    let inputs = |loc: u32, c: u32| 0.125 * (1 + 4 * loc + c) as f32;
    let frag = [0.5, 1.5, 0.25, 4.0];
    for (imap, w) in [(0xaaaa_aaaa_u32, 4.0f32), (0x5555_5555, 1.0)] {
        for k in 0..5u32 {
            let code = [
                mov(4, 16 * k),
                mov(5, 0.5f32.to_bits()),
                al2p(6, 4, 0x80, 0),
                al2p(7, 4, 0x84, 1),
                ipa(0, 6, 5, 1, 0, 0),
                ipa(7, 7, 5, 1, 1, 1),
                al2p(1, 4, 0x88, 5),
                ipa(1, 1, 255, 0, 0, 5),
                maxwell(
                    Op::Mov,
                    Src::Reg,
                    &[("Dest", 2), ("SrcA", 7), ("QuadMask", 0xf)],
                )
                .word,
            ];
            let want = |c: u32, mul: f32, sat: bool| {
                let v = if k < 4 { inputs(k, c) * w * mul } else { 0.0 };
                if sat { v.clamp(0.0, 1.0) } else { v }
            };
            let got = fragment_run(&code, imap, inputs, frag);
            assert_eq!(
                got,
                [
                    want(0, 0.5, false).to_bits(),
                    want(2, 1.0, false).to_bits(),
                    want(1, 0.5, true).to_bits(),
                ],
                "imap {imap:#x} input {k}"
            );
        }
    }
}

/// binary32 `b` widened to binary64 bits exactly, a NaN quieted with its payload.
fn widen_bits(b: u32) -> u64 {
    if b & 0x7fff_ffff > 0x7f80_0000 {
        let s = u64::from(b >> 31) << 63;
        let m = u64::from((b & 0x7f_ffff) | 0x40_0000);
        return s | (0x7ff << 52) | (m << 29);
    }
    f64::from(f32::from_bits(b)).to_bits()
}

/// The next binary32 above (`up`) or below `b`, through the signed zeros.
fn f32_step(b: u32, up: bool) -> u32 {
    let neg = b & 0x8000_0000 != 0;
    match (b & 0x7fff_ffff == 0, up) {
        (true, true) => 1,
        (true, false) => 0x8000_0001,
        _ if neg == up => b - 1,
        _ => b + 1,
    }
}

/// The binary64 `v` (bits) rounded to binary32 by `mode` (0 nearest even, 1 down, 2 up, 3 toward zero); a NaN
/// keeps its payload quieted; with `ftz` a subnormal result is the signed zero.
fn f64_to_f32_ref(x: u64, mode: u32, ftz: bool) -> u32 {
    let v = f64::from_bits(x);
    if v.is_nan() {
        let s = ((x >> 63) as u32) << 31;
        return s | 0x7fc0_0000 | ((x & ((1 << 52) - 1)) >> 29) as u32;
    }
    let r = (v as f32).to_bits();
    let rv = f64::from(f32::from_bits(r));
    let (lo, hi) = if rv == v {
        (r, r)
    } else if rv > v {
        (f32_step(r, false), r)
    } else {
        (r, f32_step(r, true))
    };
    let mut out = match mode {
        0 => r,
        1 => lo,
        2 => hi,
        _ if v > 0.0 => lo,
        _ => hi,
    };
    if rv == v && mode != 0 {
        out = r;
    }
    if ftz && out & 0x7f80_0000 == 0 {
        out &= 0x8000_0000;
    }
    out
}

/// The binary64 `v` (bits) rounded once to binary16 by `mode`; a NaN is `0x7fff`; with `ftz` a subnormal result is
/// the signed zero.
fn f64_to_f16_ref(x: u64, mode: u32, ftz: bool) -> u32 {
    let v = f64::from_bits(x);
    if v.is_nan() {
        return 0x7fff;
    }
    let s = ((x >> 63) as u32) << 15;
    let a = v.abs();
    if a.is_infinite() {
        return s | 0x7c00;
    }
    let neg = s != 0;
    let away = match mode {
        1 => neg,
        2 => !neg,
        _ => false,
    };
    let exp = |v: f64| ((v.to_bits() >> 52) as i32) - 1023;
    let e = if a < 2f64.powi(-14) { -14 } else { exp(a) };
    let ulp = 2f64.powi(e - 10);
    let t = a / ulp;
    let r = match mode {
        0 => t.round_ties_even(),
        _ if away => t.ceil(),
        _ => t.trunc(),
    } * ulp;
    let h = if r >= 65536.0 || (mode == 0 && r >= 65520.0) {
        if mode == 0 || away { 0x7c00 } else { 0x7bff }
    } else if r > 65504.0 {
        if away { 0x7c00 } else { 0x7bff }
    } else {
        f32_to_half((r as f32).to_bits(), false)
    };
    if ftz && h & 0x7c00 == 0 { s } else { s | h }
}

/// The binary64 `x` (bits) rounded to an integral value by `dir` (0 nearest even, 1 floor, 2 ceiling, 3 trunc).
fn rint_bits(x: u64, dir: u32) -> u64 {
    let v = f64::from_bits(x);
    if !v.is_finite() {
        return x;
    }
    match dir {
        0 => v.round_ties_even(),
        1 => v.floor(),
        2 => v.ceil(),
        _ => v.trunc(),
    }
    .to_bits()
}

/// `MXF2F` by its definition: binary64 `x` rounded once to `dst` bits by the float rounding `mode`, or with an
/// integer rounding to an integer where the destination's grid is finer than 1 and to the grid in that direction
/// elsewhere; then `.SAT`.
fn mxf2f_ref(x: u64, dst: u32, mode: u32, int: bool, ftz: bool, saturate: bool) -> u64 {
    let conv = |x: u64, mode: u32| -> u64 {
        match dst {
            16 => u64::from(f64_to_f16_ref(x, mode, ftz)),
            32 => u64::from(f64_to_f32_ref(x, mode, ftz)),
            _ => x,
        }
    };
    let out = if int {
        let r = rint_bits(x, mode);
        let grid = match dst {
            16 => 2048.0,
            32 => 16_777_216.0,
            _ => 9_007_199_254_740_992.0,
        };
        if f64::from_bits(r & !(1 << 63)) < grid {
            conv(r, 0)
        } else {
            conv(x, mode)
        }
    } else {
        conv(x, mode)
    };
    if !saturate {
        return out;
    }
    match dst {
        16 => {
            let h = out as u32;
            u64::from(if h & 0x7fff > 0x7c00 || h & 0x8000 != 0 {
                0
            } else {
                h.min(0x3c00)
            })
        }
        32 => u64::from(sat(out as u32)),
        _ => {
            let v = f64::from_bits(out);
            if v.is_nan() || out >> 63 != 0 {
                0
            } else if v >= 1.0 {
                1f64.to_bits()
            } else {
                out
            }
        }
    }
}

/// binary32 edge words: zeros, subnormals, halfway and integral cases for binary16 and integers, the binary16
/// overflow boundary, the largest finite, infinities and NaNs.
const F32_EDGES: [u32; 30] = [
    0,
    0x8000_0000,
    1,
    0x8000_0001,
    0x007f_ffff,
    0x3300_0000,
    0x3380_0000,
    0x33c0_0000,
    0x3f00_0000,
    0xbf00_0000,
    0x3f40_0000,
    0x3fc0_0000,
    0xc020_0000,
    0x4020_0000,
    0x3f80_1000,
    0x3f80_3000,
    0xbf80_1001,
    0x4500_1800,
    0x4500_1666,
    0x44ff_f800,
    0x477f_e000,
    0x477f_f000,
    0x477f_efff,
    0x4b80_0001,
    0x7f7f_ffff,
    0xff7f_ffff,
    0x7f80_0000,
    0xff80_0000,
    0x7fc0_0001,
    0xffa0_0001,
];

/// binary64 edge values: zeros, subnormals, halves and ties for integers, binary16 and binary32, the binary32 and
/// binary16 overflow boundaries, values past every integer range, infinities and NaNs with payloads.
const F64_EDGES: [u64; 33] = [
    0,
    0x8000_0000_0000_0000,
    1,
    0x800f_ffff_ffff_ffff,
    0x3fe0_0000_0000_0000,
    0xbfe0_0000_0000_0001,
    0x3ff8_0000_0000_0000,
    0xc004_0000_0000_0000,
    0x4004_0000_0000_0000,
    0x40a0_04cc_cccc_cccd,
    0x40a0_0300_0000_0000,
    0x40ef_fdff_ffff_ffff,
    0x40ef_fe00_0000_0000,
    0x3ff0_0000_1000_0000,
    0x3ff0_0000_1000_0001,
    0x3ff0_0200_0000_0000,
    0x3ff0_0200_0000_0001,
    0x47ef_ffff_f000_0000,
    0x47ef_ffff_efff_ffff,
    0x3690_0000_0000_0001,
    0x3800_0000_0000_0000,
    0x41df_ffff_ffe0_0000,
    0xc1e0_0000_0010_0000,
    0x41ef_ffff_ffff_0000,
    0x43e0_0000_0000_0000,
    0xc3e0_0000_0000_0001,
    0x43f0_0000_0000_0000,
    0x4340_0000_0000_0001,
    0x7e37_e43c_8800_759c,
    0x7ff0_0000_0000_0000,
    0xfff0_0000_0000_0000,
    0x7ff4_0000_0000_0001,
    0xfff8_0000_0000_0000,
];

/// The source of an `F2F`/`F2I` row as exact binary64 bits, as the conversion reads it: a half by its selector
/// with its sign modifiers (a NaN the canonical binary32 NaN widened), a binary32 with its sign modifiers on the
/// bits, a binary64 pair with its sign modifiers unless it is a NaN; `.FTZ` reads a binary16 or binary32 subnormal
/// as the signed zero.
fn cvt_source(src: u32, r: [u32; 4], sh: u64, neg: bool, abs: bool, ftz: bool) -> u64 {
    match src {
        16 => {
            let mut h = if sh != 0 { r[1] >> 16 } else { r[1] & 0xffff };
            if abs {
                h &= 0x7fff;
            }
            if neg {
                h ^= 0x8000;
            }
            if ftz && h & 0x7c00 == 0 {
                h &= 0x8000;
            }
            if h & 0x7fff > 0x7c00 {
                widen_bits(0x7fff_ffff)
            } else {
                widen_bits(half_to_f32(h as u16).to_bits())
            }
        }
        32 => {
            let mut b = r[2];
            if abs {
                b &= 0x7fff_ffff;
            }
            if neg {
                b ^= 0x8000_0000;
            }
            if ftz && b & 0x7f80_0000 == 0 {
                b &= 0x8000_0000;
            }
            widen_bits(b)
        }
        _ => {
            let x = u64::from(r[2]) | (u64::from(r[3]) << 32);
            if f64::from_bits(x).is_nan() {
                return x;
            }
            let x = if abs { x & !(1 << 63) } else { x };
            if neg { x ^ (1 << 63) } else { x }
        }
    }
}

/// Rows for every source format: binary16 edges in R5 (both halves), binary32 edges in R6, binary64 edges in R6:R7.
fn cvt_rows() -> Vec<[u32; 4]> {
    let mut v = conversion_rows();
    let n = v.len();
    for (k, &b) in F32_EDGES.iter().enumerate() {
        let x = F64_EDGES[k % F64_EDGES.len()];
        v.push([0, v[k % n][1], b, (x >> 32) as u32]);
    }
    for (k, &x) in F64_EDGES.iter().enumerate() {
        v.push([0, v[k % n][1], x as u32, (x >> 32) as u32]);
    }
    v
}

/// The 32-bit result of `seq` and, for a binary64 destination in R12:R13, the high word moved into R12.
fn run_wide(seq: &[Inst], wide: bool) -> impl Fn([u32; 4]) -> u64 + use<> {
    let lo = module(seq);
    let hi = wide.then(|| {
        let mut s = seq.to_vec();
        s.push(ok(lower(&maxwell(
            Op::Mov,
            Src::Reg,
            &[("Dest", 12), ("SrcA", 13), ("QuadMask", 0xf)],
        ))));
        module(&s)
    });
    move |r| {
        let l = u64::from(run(&lo, r));
        match &hi {
            Some(h) => l | (u64::from(run(h, r)) << 32),
            None => l,
        }
    }
}

/// F2F through `MXF2F`: every combination the SM86 forms do not cover (.SAT, F16 with F64, an integer rounding
/// between formats or of F64, .FTZ with F64, F32 to F32 without an integer rounding), each lane rounded once.
#[test]
fn maxwell_f2f_converts_any_formats_exactly() {
    let combos: &[(u64, u64, u64, u64, u64, u64, u64)] = &[
        (1, 3, 0, 0, 0, 1, 0),
        (1, 3, 0, 0, 1, 0, 1),
        (3, 1, 0, 0, 0, 0, 0),
        (3, 1, 1, 0, 0, 0, 0),
        (3, 1, 2, 1, 0, 0, 0),
        (3, 1, 3, 0, 0, 0, 1),
        (3, 1, 0, 0, 1, 0, 0),
        (2, 1, 4, 0, 0, 0, 0),
        (2, 1, 5, 0, 0, 0, 0),
        (2, 1, 6, 1, 0, 0, 0),
        (2, 1, 7, 0, 1, 0, 0),
        (1, 2, 5, 0, 0, 1, 0),
        (1, 2, 6, 0, 0, 0, 0),
        (3, 2, 4, 0, 0, 0, 0),
        (3, 2, 5, 0, 0, 0, 0),
        (3, 2, 6, 0, 0, 0, 0),
        (3, 2, 7, 0, 0, 0, 0),
        (2, 3, 6, 0, 0, 0, 0),
        (1, 3, 5, 0, 0, 1, 0),
        (3, 1, 4, 0, 0, 0, 0),
        (3, 1, 5, 0, 0, 0, 0),
        (3, 3, 4, 0, 0, 0, 0),
        (3, 3, 5, 0, 0, 0, 0),
        (3, 3, 6, 0, 0, 0, 0),
        (3, 3, 7, 0, 0, 0, 0),
        (2, 3, 0, 1, 0, 0, 0),
        (3, 2, 0, 1, 0, 0, 0),
        (3, 2, 1, 1, 0, 0, 0),
        (3, 2, 2, 1, 0, 0, 0),
        (3, 2, 3, 1, 0, 0, 0),
        (2, 2, 0, 0, 0, 0, 0),
        (2, 2, 0, 1, 0, 0, 1),
        (3, 3, 0, 0, 0, 0, 0),
        (1, 1, 5, 0, 1, 0, 0),
        (1, 1, 0, 1, 1, 1, 0),
        (2, 1, 0, 0, 1, 0, 0),
        (2, 1, 3, 0, 1, 0, 0),
        (2, 2, 5, 0, 1, 0, 0),
        (2, 3, 0, 0, 1, 0, 1),
        (3, 2, 0, 0, 1, 0, 0),
        (3, 3, 6, 0, 1, 0, 0),
        (1, 2, 0, 1, 1, 0, 0),
    ];
    for &(src, dst, mode, ftz, sat_, sh, neg) in combos {
        if src == 2 && dst == 2 && mode >= 4 && sat_ == 0 {
            continue;
        }
        let (srcb, dest) = match src {
            1 => (5, 12),
            _ => (6, 12),
        };
        let i = maxwell(
            Op::F2f,
            Src::Reg,
            &[
                ("Dest", dest),
                ("SrcB", srcb),
                ("SrcFmt", src),
                ("DstFmt", dst),
                ("RoundMode", mode),
                ("Ftz", ftz),
                ("Sat", sat_),
                ("Sh", sh),
                ("NegB", neg),
            ],
        );
        let lowered = lower(&i);
        let go = run_wide(&[ok(lowered)], dst == 3);
        let bits = [0, 16, 32, 64];
        for r in cvt_rows() {
            let x = cvt_source(bits[src as usize], r, sh, neg != 0, false, ftz != 0);
            let want = mxf2f_ref(
                x,
                bits[dst as usize],
                (mode & 3) as u32,
                mode >= 4,
                ftz != 0,
                sat_ != 0,
            );
            assert_eq!(
                go(r),
                want,
                "F2F {src}->{dst} mode {mode} ftz {ftz} sat {sat_} on {r:08x?} ({x:016x})"
            );
        }
    }
}

/// F2I from F64: rounded to an integer by the mode, a NaN 0, saturated to the destination's range (out of range
/// and infinite values to the bound, negative values to 0 for unsigned destinations).
#[test]
fn maxwell_f2i_converts_a_double() {
    for (dst, mode, neg) in [
        (6u64, 0u64, 0u64),
        (6, 1, 1),
        (6, 2, 0),
        (6, 3, 0),
        (2, 0, 0),
        (2, 1, 0),
        (5, 2, 0),
        (1, 3, 1),
        (7, 0, 0),
        (7, 1, 0),
        (3, 2, 0),
        (3, 3, 1),
    ] {
        let i = maxwell(
            Op::F2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 6),
                ("SrcFmt", 3),
                ("IDstFmt", dst),
                ("RoundMode", mode),
                ("NegB", neg),
            ],
        );
        let go = run_wide(&[ok(lower(&i))], dst & 3 == 3);
        let (signed, size) = (dst & 4 != 0, [8u32, 16, 32, 64][dst as usize & 3]);
        let (lo, hi) = if signed {
            (-(1i128 << (size - 1)), (1i128 << (size - 1)) - 1)
        } else {
            (0, (1i128 << size) - 1)
        };
        for r in cvt_rows() {
            let x = cvt_source(64, r, 0, neg != 0, false, false);
            let v = f64::from_bits(rint_bits(x, mode as u32));
            let want = if v.is_nan() {
                0
            } else if v.is_infinite() {
                if v > 0.0 { hi } else { lo }
            } else {
                (v as i128).clamp(lo, hi)
            };
            let mask = if size == 64 {
                u64::MAX
            } else {
                u64::from(u32::MAX)
            };
            let want = (want as u64) & mask;
            assert_eq!(go(r), want, "F2I {dst} mode {mode} on {x:016x}");
        }
    }
}

/// F2I.F16.FTZ: a subnormal half reads as the signed zero, so floor and ceiling of it give 0.
#[test]
fn maxwell_f2i_flushes_a_subnormal_half() {
    for (dst, mode, sh) in [(1u64, 2u64, 0u64), (6, 1, 1), (5, 0, 0)] {
        let i = maxwell(
            Op::F2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("SrcFmt", 1),
                ("IDstFmt", dst),
                ("RoundMode", mode),
                ("Sh", sh),
                ("Ftz", 1),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let (signed, size) = (dst & 4 != 0, [8u32, 16, 32, 64][dst as usize & 3]);
        let (lo, hi) = if signed {
            (
                -(2f64.powi(size as i32 - 1)),
                2f64.powi(size as i32 - 1) - 1.0,
            )
        } else {
            (0.0, 2f64.powi(size as i32) - 1.0)
        };
        for r in conversion_rows() {
            let x = f64::from_bits(cvt_source(16, r, sh, false, false, true));
            let y = match mode {
                0 => x.round_ties_even(),
                1 => x.floor(),
                2 => x.ceil(),
                _ => x.trunc(),
            };
            let want = if x.is_nan() {
                0
            } else {
                y.clamp(lo, hi) as i64 as u32
            };
            assert_eq!(
                run(&m, r),
                want,
                "F2I.FTZ {dst} mode {mode} on {:08x}",
                r[1]
            );
        }
    }
}

/// `SR_THREAD_KILL` outside a fragment program is zero (Ryujinx's `ThreadKill`); a compute invocation is never a
/// helper.
#[test]
fn maxwell_thread_kill_is_zero_outside_a_fragment_program() {
    let i = maxwell(Op::S2r, Src::None, &[("Dest", 12), ("SReg", 19)]);
    let m = module(&[ok(lower(&i))]);
    for r in int_rows().into_iter().take(8) {
        assert_eq!(run(&m, r), 0);
    }
}

/// IPA.IDX over inputs of three modes reads each with its own: input 0 perspective (times FragCoord.w), input 1
/// linear and input 2 flat (as read), as a direct IPA of each does.
#[test]
fn maxwell_indexed_ipa_reads_each_input_with_its_own_mode() {
    let mov = |d: u64, v: u32| {
        maxwell(
            Op::Mov,
            Src::Imm32,
            &[("Dest", d), ("Imm32", u64::from(v)), ("QuadMask", 0xf)],
        )
        .word
    };
    let ipa = |d: u64, a: u64| {
        maxwell(
            Op::Ipa,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", a),
                ("SrcB", 255),
                ("SrcC", 255),
                ("Idx", 1),
                ("Imm10", 0x80),
                ("SrcPred", 7),
            ],
        )
        .word
    };
    let inputs = |loc: u32, c: u32| 0.125 * (1 + 4 * loc + c) as f32;
    let frag = [0.5, 1.5, 0.25, 4.0];
    let code = [
        mov(4, 0x84),
        mov(5, 0x98),
        mov(6, 0xa8),
        ipa(0, 4),
        ipa(1, 5),
        ipa(2, 6),
    ];
    let got = fragment_run(&code, 0x0055_ffaa, inputs, frag);
    assert_eq!(
        got,
        [
            (inputs(0, 1) * 4.0).to_bits(),
            inputs(1, 2).to_bits(),
            inputs(2, 2).to_bits(),
        ]
    );
}

/// A video operand extended from its select (Ryujinx's `Extend`) as a 64-bit value.
fn video_ext(v: u32, sel: u64) -> i64 {
    let (at, w) = match sel & 7 {
        s @ 0..=3 => (8 * s as u32, 8),
        s @ 4..=5 => (16 * (s as u32 - 4), 16),
        _ => (0, 32),
    };
    let x = if w == 32 {
        v
    } else {
        (v >> at) & ((1 << w) - 1)
    };
    if sel & 8 != 0 {
        i64::from(sx(x, w) as i32)
    } else {
        i64::from(x)
    }
}

/// Ryujinx's `Vmad`: the extended parts multiplied to 64 bits, the product (AvgMode 2) or C (1) negated, C added
/// as an unsigned word, one added (3), shifted right by 7 or 15 and saturated, signed where a select is the signed
/// word or a negation applies.
fn vmad_ref(
    [a, b, c]: [u32; 3],
    (asel, bsel, raw_bsel): (u64, u64, u64),
    avg: u64,
    scale: u64,
    sat: bool,
) -> u32 {
    let mut p = (i128::from(video_ext(a, asel)) * i128::from(video_ext(b, bsel))) as u64;
    if avg == 2 {
        p = p.wrapping_neg();
    }
    let c = if avg == 1 { c.wrapping_neg() } else { c };
    let mut sum = p.wrapping_add(u64::from(c));
    if avg == 3 {
        sum = sum.wrapping_add(1);
    }
    let signed = asel == 14 || raw_bsel == 14 || avg == 1 || avg == 2;
    let s = [0, 7, 15][scale as usize];
    let lo = (sum >> s) as u32;
    let hi = if signed {
        ((sum >> 32) as u32 as i32 >> s) as u32
    } else {
        (sum >> 32) as u32 >> s
    };
    if !sat {
        return lo;
    }
    let negative = (hi as i32) < 0;
    if signed {
        if hi != ((lo as i32) >> 31) as u32 {
            return if negative { 0x8000_0000 } else { 0x7fff_ffff };
        }
    } else if hi != 0 {
        return if negative { 0 } else { u32::MAX };
    }
    lo
}

#[test]
fn maxwell_vmad_selects_signs_negates_scales_and_saturates() {
    let rows = int_rows();
    let check = |asel: u64, bsel: u64, avg: u64, scale: u64, sat: u64| {
        let i = maxwell(
            Op::Vmad,
            Src::None,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 5),
                ("SrcC", 6),
                ("ASelect", asel),
                ("BSelect", bsel),
                ("AvgMode", avg),
                ("VideoScale", scale),
                ("Sat", sat),
                ("BVideo", 1),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            let want = vmad_ref([r[0], r[1], r[2]], (asel, bsel, bsel), avg, scale, sat == 1);
            assert_eq!(
                run(&m, *r),
                want,
                "VMAD {asel} {bsel} avg {avg} scale {scale} sat {sat} on {r:08x?}"
            );
        }
    };
    let sels = [0u64, 3, 5, 6, 8, 12, 14];
    for &asel in &sels {
        for &bsel in &sels {
            check(asel, bsel, 0, 0, 0);
        }
    }
    for (asel, bsel) in [(0, 2), (14, 14), (8, 12), (6, 13)] {
        for avg in 0..4 {
            for scale in 0..3 {
                for sat in 0..2 {
                    check(asel, bsel, avg, scale, sat);
                }
            }
        }
    }
    for (bsign, imm) in [
        (0u64, 0x8001u64),
        (8, 0x8001),
        (8, 0x7fff),
        (0, 0x201),
        (8, 0x0601),
        (0, 0x0601),
    ] {
        let raw_bsel = bsign | ((imm >> 8) & 7);
        for (avg, scale, sat) in [
            (0u64, 0u64, 0u64),
            (1, 0, 0),
            (2, 0, 0),
            (3, 0, 0),
            (0, 1, 1),
            (2, 2, 1),
            (0, 2, 0),
            (3, 1, 1),
        ] {
            let i = maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 12),
                    ("SrcA", 4),
                    ("BSelect", bsign),
                    ("Imm16", imm),
                    ("SrcC", 6),
                    ("ASelect", 1),
                    ("AvgMode", avg),
                    ("VideoScale", scale),
                    ("Sat", sat),
                ],
            );
            let m = module(&[ok(lower(&i))]);
            let b = if bsign != 0 {
                sx(imm as u32, 16)
            } else {
                imm as u32
            };
            for r in &rows {
                let want = vmad_ref(
                    [r[0], b, r[2]],
                    (1, 6 | bsign, raw_bsel),
                    avg,
                    scale,
                    sat == 1,
                );
                assert_eq!(
                    run(&m, *r),
                    want,
                    "VMAD imm {imm:#x} sign {bsign} avg {avg} scale {scale} sat {sat} on {r:08x?}"
                );
            }
        }
    }
}

/// Ryujinx's `Vsetp`: the extended parts compared (signed where either is), each of the result and its negation
/// combined with the source predicate. A signed and an unsigned operand where one is a word compare as PTX's video
/// instructions extend them, to 33 bits (here 64), which Ryujinx leaves as a TODO.
fn vsetp_ref(a: u32, b: u32, (asel, bsel): (u64, u64), cmp: u64) -> bool {
    let (x, y) = (video_ext(a, asel), video_ext(b, bsel));
    let (x, y) = if (asel | bsel) & 8 != 0 {
        (x, y)
    } else {
        (i64::from(x as u32), i64::from(y as u32))
    };
    match cmp {
        0 => false,
        1 => x < y,
        2 => x == y,
        3 => x <= y,
        4 => x > y,
        5 => x != y,
        6 => x >= y,
        _ => true,
    }
}

#[test]
fn maxwell_vsetp_compares_selected_parts() {
    let rows = int_rows();
    let read = || {
        vec![
            ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 13), ("SrcA", 255), ("Imm20", 2), ("SrcPred", 1)],
            ))),
            ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 14), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
            ))),
            ok(lower(&maxwell(
                Op::Iadd,
                Src::Reg,
                &[("Dest", 12), ("SrcA", 13), ("SrcB", 14)],
            ))),
        ]
    };
    let combine = |r: bool, bop: u64, pc: bool| match bop {
        0 => r && pc,
        1 => r || pc,
        _ => r ^ pc,
    };
    let pairs = [
        (2u64, 6u64),
        (2, 0),
        (0, 3),
        (9, 2),
        (12, 5),
        (13, 14),
        (10, 10),
        (4, 8),
    ];
    for (n, &(asel, bsel)) in pairs.iter().enumerate() {
        for cmp in 0..8u64 {
            let bops: &[(u64, u64)] = if n == 0 {
                &[(0, 0), (0, 1), (1, 0), (1, 1), (2, 0), (2, 1)]
            } else {
                &[(0, 0)]
            };
            for &(bop, pinv) in bops {
                let mut seq = vec![ok(lower(&maxwell(
                    Op::Vsetp,
                    Src::None,
                    &[
                        ("SrcA", 4),
                        ("SrcB", 5),
                        ("ASelect", asel),
                        ("BSelect", bsel),
                        ("VComp", cmp),
                        ("BoolOp", bop),
                        ("SrcPred", 7),
                        ("SrcPredInv", pinv),
                        ("DestPred", 0),
                        ("DestPredInv", 1),
                        ("BVideo", 1),
                    ],
                )))];
                seq.extend(read());
                let m = module(&seq);
                for r in &rows {
                    let t = vsetp_ref(r[0], r[1], (asel, bsel), cmp);
                    let pc = pinv == 0;
                    let want =
                        u32::from(!combine(t, bop, pc)) | (u32::from(!combine(!t, bop, pc)) << 1);
                    assert_eq!(
                        run(&m, *r),
                        want,
                        "VSETP {asel} {bsel} cmp {cmp} bop {bop} inv {pinv} on {r:08x?}"
                    );
                }
            }
        }
    }
    for (bsign, imm) in [(0u64, 0x6ffu64), (0, 0x1), (8, 0xfffe), (0, 0xfffe)] {
        let mut seq = vec![ok(lower(&maxwell(
            Op::Vsetp,
            Src::None,
            &[
                ("SrcA", 4),
                ("BSelect", bsign),
                ("Imm16", imm),
                ("ASelect", 2 | bsign),
                ("VComp", 3),
                ("SrcPred", 7),
                ("DestPred", 0),
                ("DestPredInv", 1),
            ],
        )))];
        seq.extend(read());
        let m = module(&seq);
        let b = if bsign != 0 {
            sx(imm as u32, 16)
        } else {
            imm as u32
        };
        for r in &rows {
            let t = vsetp_ref(r[0], b, (2 | bsign, 6 | bsign), 3);
            let want = u32::from(!t) | (u32::from(t) << 1);
            assert_eq!(
                run(&m, *r),
                want,
                "VSETP imm {imm:#x} sign {bsign} on {r:08x?}"
            );
        }
    }
}

/// Ryujinx's `GetIntComparisonExtended`: the high words compared, ties broken by the low words' flags.
fn isetp_x_ref(a: u32, b: u32, cmp: u64, signed: bool, z: bool, c: bool) -> bool {
    let (lt, gt) = if signed {
        ((a as i32) < (b as i32), (a as i32) > (b as i32))
    } else {
        (a < b, a > b)
    };
    let eq = a == b;
    match cmp {
        0 => false,
        1 => lt || (eq && !c),
        2 => eq && z,
        3 => lt || (eq && (z || !c)),
        4 => gt || (eq && !z && c),
        5 => !eq || !z,
        6 => gt || (eq && c),
        _ => true,
    }
}

#[test]
fn maxwell_isetp_x_continues_the_low_words_flags() {
    let rows = int_rows();
    let fl = |znv: bool| Flow {
        cc: Some(CC_C),
        cc_znv: znv,
        ..Flow::default()
    };
    let iadd = |avg: u64, f: &Flow| {
        ok(lower_with(
            &maxwell(
                Op::Iadd,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("WriteCC", 1),
                    ("AvgMode", avg),
                ],
            ),
            f,
        ))
    };
    let seq = |avg: u64, cmp: u64, signed: u64| {
        let f = fl(true);
        vec![
            iadd(avg, &f),
            ok(lower_with(
                &maxwell(
                    Op::Isetp,
                    Src::Reg,
                    &[
                        ("SrcA", 6),
                        ("SrcB", 7),
                        ("IComp", cmp),
                        ("Signed", signed),
                        ("X", 1),
                        ("SrcPred", 7),
                        ("DestPred", 0),
                        ("DestPredInv", 7),
                    ],
                ),
                &f,
            )),
            ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
            ))),
        ]
    };
    let terms = |r: &[u32; 4], avg: u64| match avg {
        1 => (r[0], r[1].wrapping_neg()),
        2 => (r[0].wrapping_neg(), r[1]),
        _ => (r[0], r[1]),
    };
    for avg in 0..3u64 {
        for cmp in 0..8u64 {
            for signed in 0..2u64 {
                let m = module(&seq(avg, cmp, signed));
                for r in &rows {
                    let (a, b) = terms(r, avg);
                    let (_, [z, _, c, _]) = iadd_flags(a, b, false, false, false);
                    let want = !isetp_x_ref(r[2], r[3], cmp, signed == 1, z, c);
                    assert_eq!(
                        run(&m, *r),
                        u32::from(want),
                        "IADD.CC neg {avg} then ISETP.X {cmp} signed {signed} on {r:08x?}"
                    );
                }
            }
        }
    }
    for avg in [1u64, 2] {
        let f = fl(false);
        let m = module(&[
            iadd(avg, &f),
            ok(lower_with(
                &maxwell(
                    Op::Iadd,
                    Src::Reg,
                    &[("Dest", 12), ("SrcA", 6), ("SrcB", 7), ("X", 1)],
                ),
                &f,
            )),
        ]);
        for r in &rows {
            let (a, b) = terms(r, avg);
            let (_, [_, _, c, _]) = iadd_flags(a, b, false, false, false);
            let want = r[2].wrapping_add(r[3]).wrapping_add(u32::from(c));
            assert_eq!(
                run(&m, *r),
                want,
                "IADD.CC neg {avg} then IADD.X on {r:08x?}"
            );
        }
    }
}
