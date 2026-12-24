//! Maxwell global accesses through a driver storage buffer slot's base:
//! the address pair made with IADD.CC and IADD.X (or ISCADD.CC) from the
//! slot's c[0] words lowers to the SM86 carry forms, and the translator
//! then reaches the slot through its descriptor, not a buffer device
//! address.

use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::program::{CODE_HEADER_LEN, CODE_MAGIC, SPH_LEN};
use relift_gpu_sm53::{Op, Program, Src};

const EXIT: u64 = 0xe300_0000_0007_000f;
const NOP: u64 = 0x50b0_0000_0007_0f00;
const CONVERT_U_TO_PTR: u32 = 120;

/// The word of the encoding `op`/`src` with `fields` set (Ryujinx's names)
/// and the guard PT.
fn word(op: Op, src: Src, fields: &[(&str, u64)]) -> u64 {
    let e = ENCODINGS
        .iter()
        .find(|e| (e.op, e.src) == (op, src))
        .expect("an encoding");
    let mut w = e.bits;
    for &(name, v) in fields.iter().chain(&[("Pred", 7)]) {
        let f = e.form.field(name).expect("a field");
        for &(shift, mask) in f.parts {
            let v = if f.kind == Kind::Bool && v != 0 {
                mask
            } else {
                v & mask
            };
            w = (w & !(mask << shift)) | (v << shift);
        }
    }
    w
}

/// A program with an SPH of stage `stage` (1 vertex, 5 pixel) and `code`
/// three instructions to a bundle, then EXIT.
fn program(stage: u32, code: &[u64]) -> Program {
    let mut b = CODE_MAGIC.to_le_bytes().to_vec();
    b.resize(CODE_HEADER_LEN, 0);
    let kind = if stage == 5 { 2u32 } else { 1 };
    b.extend((kind | 3 << 5 | stage << 10).to_le_bytes());
    b.resize(CODE_HEADER_LEN + SPH_LEN, 0);
    let mut all = code.to_vec();
    all.push(EXIT);
    while !all.len().is_multiple_of(3) {
        all.push(NOP);
    }
    for c in all.chunks(3) {
        b.extend(0u64.to_le_bytes());
        for w in c {
            b.extend(w.to_le_bytes());
        }
    }
    Program::parse(&b).expect("parses")
}

fn translated(p: &Program) -> relift_gpu_nv::translate::Shader {
    let l = relift_gpu_sm53::lower::program(p).unwrap_or_else(|e| panic!("stops: {e:?}"));
    relift_gpu_nv::translate::translate(&l).unwrap_or_else(|e| panic!("translate: {e:?}"))
}

fn ops(words: &[u32]) -> Vec<u32> {
    let mut v = Vec::new();
    let mut k = 5;
    while k < words.len() {
        v.push(words[k] & 0xffff);
        k += ((words[k] >> 16) as usize).max(1);
    }
    v
}

#[test]
fn generic_memory_uses_three_distinct_spaces() {
    let mut b = CODE_MAGIC.to_le_bytes().to_vec();
    b.resize(CODE_HEADER_LEN, 0);
    let access = |op, d| {
        word(
            op,
            Src::None,
            &[
                ("SrcPred", 7),
                ("Dest", d),
                ("SrcA", 2),
                ("E", 1),
                ("LsSize", 4),
                ("Imm32", 0xffff_fffc),
            ],
        )
    };
    for w in [0, access(Op::Ld, 4), access(Op::St, 4), EXIT] {
        b.extend(w.to_le_bytes());
    }
    let p = Program::parse(&b).expect("compute");
    let l = relift_gpu_sm53::lower::program(&p).expect("generic lowering");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "LD.MAXWELL.E R4, [R2.64-0x4]"
    );
    assert_eq!(
        l.code[1].as_ref().unwrap().to_string(),
        "ST.MAXWELL.E [R2.64-0x4], R4"
    );
    let s = translated(&p);
    assert!(s.interface.host.inexact.is_empty());
    let ops = ops(&s.spirv);
    assert!(ops.contains(&CONVERT_U_TO_PTR));
    assert!(ops.iter().filter(|&&o| o == 250).count() >= 4);
    for tag in [0xff00_0000, 0xfe00_0000] {
        assert!(s.spirv.contains(&tag));
    }
}

#[test]
fn data_cache_invalidate_uses_coherent_accesses() {
    let mut b = CODE_MAGIC.to_le_bytes().to_vec();
    b.resize(CODE_HEADER_LEN, 0);
    let iv = word(
        Op::Cctl,
        Src::None,
        &[("SrcA", 255), ("Cache", 0), ("CctlOp", 6), ("E", 1)],
    );
    for w in [0, iv, ldg(4, 2, 4), stg(4, 2, 4), 0, EXIT, NOP, NOP] {
        b.extend(w.to_le_bytes());
    }
    let p = Program::parse(&b).expect("compute");
    let s = translated(&p);
    let ops = ops(&s.spirv);
    assert!(ops.contains(&225));
    assert!(ops.contains(&227));
    assert!(ops.contains(&228));
    assert!(s.interface.host.inexact.is_empty());
}

#[test]
fn local_invalidate_prevents_reusing_a_local_load() {
    let mut b = CODE_MAGIC.to_le_bytes().to_vec();
    b.resize(CODE_HEADER_LEN, 0);
    let iv = word(Op::Cctll, Src::None, &[("SrcA", 255), ("CctlOp", 6)]);
    let access = |op, d| word(op, Src::None, &[("Dest", d), ("SrcA", 255), ("LsSize", 4)]);
    for w in [
        0,
        access(Op::Stl, 3),
        iv,
        access(Op::Ldl, 4),
        0,
        stg(4, 2, 4),
        EXIT,
        NOP,
    ] {
        b.extend(w.to_le_bytes());
    }
    let s = translated(&Program::parse(&b).expect("compute"));
    let mut at = 5;
    let mut volatile = Vec::new();
    while at < s.spirv.len() {
        let len = (s.spirv[at] >> 16) as usize;
        let opcode = s.spirv[at] & 0xffff;
        if matches!((opcode, len), (61, 5) | (62, 4)) && s.spirv[at + len - 1] == 1 {
            volatile.push(opcode);
        }
        at += len;
    }
    assert_eq!(volatile, [62, 61]);
    assert!(!ops(&s.spirv).contains(&225));
}

#[test]
fn unsupported_cache_operations_and_address_predicates_do_not_fall_through() {
    use relift_gpu_sm53::Inst;
    use relift_gpu_sm53::lower::{Lowered, lower};
    for (op, fields) in [
        (Op::Cctl, &[("SrcA", 2), ("CctlOp", 0)][..]),
        (Op::Cctl, &[("SrcA", 255), ("CctlOp", 6), ("Cache", 1)]),
        (Op::Cctll, &[("SrcA", 2), ("CctlOp", 3)]),
        (Op::Cctlt, &[("CctltOp", 2)]),
        (Op::Cctlt, &[("CctltOp", 3)]),
        (Op::Ld, &[("SrcPred", 1), ("LsSize", 4)]),
        (Op::St, &[("SrcPred", 2), ("LsSize", 4)]),
    ] {
        let i = Inst::decode(word(op, Src::None, fields), 8).unwrap();
        assert_eq!(i.op(), op);
        assert!(matches!(lower(&i), Lowered::Stop(_)));
    }
}

#[test]
fn texture_invalidation_reloads_the_descriptor_not_just_image_data() {
    let query = word(
        Op::Txq,
        Src::None,
        &[
            ("Dest", 4),
            ("SrcA", 2),
            ("TidB", 8),
            ("TexQuery", 1),
            ("WMask", 3),
        ],
    );
    let reads = |s: &relift_gpu_nv::translate::Shader| {
        let mut at = 5;
        let mut images = Vec::new();
        let mut loads = 0;
        while at < s.spirv.len() {
            let w = &s.spirv[at..];
            match w[0] & 0xffff {
                25 => images.push(w[1]),
                61 if images.contains(&w[1]) && w[0] >> 16 == 5 && w[4] == 1 => loads += 1,
                _ => {}
            }
            at += (w[0] >> 16) as usize;
        }
        loads
    };
    let control = translated(&program(5, &[query, NOP, query]));
    assert_eq!(reads(&control), 0);
    let register = ENCODINGS
        .iter()
        .find(|e| e.op == Op::Cctlt && e.form.field("SrcC").is_some())
        .unwrap()
        .bits;
    for iv in [
        word(Op::Cctlt, Src::None, &[("CctltOp", 0)]),
        word(Op::Cctlt, Src::None, &[("CctltOp", 1), ("TsIdx13", 0)]),
        register | (2 << 39) | (7 << 16) | 1,
    ] {
        let s = translated(&program(5, &[query, iv, query]));
        assert!(reads(&s) >= 2);
        assert!(s.interface.host.inexact.iter().any(|r| r.contains("CCTLT")));
        assert!(!ops(&s.spirv).contains(&225));
    }
    assert!(relift_gpu_sm53::lower::program(&program(5, &[register])).is_err());
}

#[test]
fn opaque_local_base_roundtrip_requires_initialization_and_no_local_users() {
    let base = |op| ENCODINGS.iter().find(|e| e.op == op).unwrap().bits;
    let set = base(Op::Setlmembase) | 2 << 8;
    let get = base(Op::Getlmembase) | 4;
    let mov = word(
        Op::Mov,
        Src::Imm32,
        &[("Dest", 2), ("QuadMask", 15), ("Imm32", 0x100)],
    );
    let p = program(5, &[mov, set, mov, get, stg(4, 8, 0)]);
    let lowered = relift_gpu_sm53::lower::program(&p).expect("isolated token transfer");
    assert_eq!(
        lowered.code[1].as_ref().unwrap().to_string(),
        "MOV.LMEMBASE R16, R2"
    );
    assert_eq!(
        lowered.code[3].as_ref().unwrap().to_string(),
        "MOV.LMEMBASE R4, R16"
    );
    let s = translated(&p);
    assert!(s.interface.global_store);
    assert!(
        s.interface
            .host
            .inexact
            .iter()
            .any(|x| x.contains("LMEMBASE"))
    );
    let local = word(
        Op::Ldl,
        Src::None,
        &[("Dest", 4), ("SrcA", 255), ("LsSize", 4)],
    );
    for code in [&[get, set][..], &[set, local, get]] {
        assert!(relift_gpu_sm53::lower::program(&program(5, code)).is_err());
    }
}

/// `IADD.CC Rd, Ra, c[0][off]`.
fn iadd_cc(d: u64, a: u64, off: u64) -> u64 {
    word(
        Op::Iadd,
        Src::CBuf,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("CbufSlot", 0),
            ("CbufOffset", off / 4),
            ("WriteCC", 1),
        ],
    )
}

/// `IADD.X Rd, RZ, c[0][off]`.
fn iadd_x(d: u64, off: u64) -> u64 {
    word(
        Op::Iadd,
        Src::CBuf,
        &[
            ("Dest", d),
            ("SrcA", 255),
            ("CbufSlot", 0),
            ("CbufOffset", off / 4),
            ("X", 1),
        ],
    )
}

fn ldg(d: u64, a: u64, size: u64) -> u64 {
    word(
        Op::Ldg,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("E", 1),
            ("LsSize", size),
            ("Imm24", 0),
        ],
    )
}

fn stg(d: u64, a: u64, off: u64) -> u64 {
    word(
        Op::Stg,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("E", 1),
            ("LsSize", 4),
            ("Imm24", off),
        ],
    )
}

#[test]
fn maxwell_cas_emits_compare_exchange() {
    let args = (8 << 20) | (7 << 16) | (2 << 8) | 4;
    let mov = |d, x| {
        word(
            Op::Mov,
            Src::Imm32,
            &[("Dest", d), ("QuadMask", 15), ("Imm32", x)],
        )
    };
    for (top, extra) in [
        (0xeef1_u64, 0),
        (0xee40, 0),
        (0xea80, (8 << 36) | (3 << 33)),
        (0xead0, (6 << 39) | (3 << 33)),
    ] {
        let mut p = program(
            5,
            &[
                mov(8, 17),
                mov(9, 39),
                top << 48 | args | extra,
                stg(4, 2, 4),
            ],
        );
        if top == 0xee40 {
            p.sph = None;
        }
        let s = translated(&p);
        let mut constants = std::collections::HashMap::new();
        let mut old = Vec::new();
        let mut stored = false;
        let mut words = &s.spirv[5..];
        while !words.is_empty() {
            let (i, rest) = words.split_at((words[0] >> 16) as usize);
            words = rest;
            match i[0] & 0xffff {
                43 if i.len() == 4 => {
                    constants.insert(i[2], i[3]);
                }
                230 => {
                    assert_eq!(constants[&i[4]], if top == 0xee40 { 2 } else { 1 });
                    assert_eq!((constants[&i[7]], constants[&i[8]]), (39, 17));
                    old.push(i[2]);
                }
                234 => panic!("{top:x}: unexpected OpAtomicIAdd"),
                245 if i[3..].iter().step_by(2).all(|id| old.contains(id)) => old.push(i[2]),
                62 if old.contains(&i[2]) => stored = true,
                _ => {}
            }
        }
        assert!(stored, "{top:x}: missing compare-exchange result");
    }
}

/// A fragment load from fragment slot 0 (c[0] 0x510): the carry pair
/// lowers to IADD3 with a carry predicate the program does not name and
/// IADD3.X, and the load reads the slot's descriptor.
#[test]
fn a_fragment_load_through_a_carried_slot_pair_reads_the_slot() {
    let p = program(5, &[iadd_cc(2, 8, 0x510), iadd_x(3, 0x514), ldg(4, 2, 6)]);
    let l = relift_gpu_sm53::lower::program(&p).expect("lowers");
    let t: Vec<String> = l
        .code
        .iter()
        .take(3)
        .map(|i| i.as_ref().unwrap().to_string())
        .collect();
    assert_eq!(t[0], "IADD3 R2, P10, R8, c[0x0][0x510], RZ");
    assert_eq!(t[1], "IADD3.X R3, RZ, c[0x0][0x514], RZ, P10, !PT");
    assert_eq!(t[2], "LDG.E.128 R4, [R2.64]");
    let s = translated(&p);
    assert_eq!(
        s.interface
            .storage_slots
            .iter()
            .copied()
            .collect::<Vec<_>>(),
        vec![0]
    );
    assert!(!ops(&s.spirv).contains(&CONVERT_U_TO_PTR));
}

/// A store through the vertex slot 2 pair made by ISCADD.CC writes the
/// slot's descriptor.
#[test]
fn a_vertex_store_through_an_iscadd_pair_writes_the_slot() {
    let iscadd = word(
        Op::Iscadd,
        Src::CBuf,
        &[
            ("Dest", 2),
            ("SrcA", 9),
            ("CbufSlot", 0),
            ("CbufOffset", 0x130 / 4),
            ("Imm5", 2),
            ("WriteCC", 1),
        ],
    );
    let p = program(1, &[iscadd, iadd_x(3, 0x134), stg(5, 2, 4)]);
    let l = relift_gpu_sm53::lower::program(&p).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "LEA R2, P10, R9, c[0x0][0x130], 0x2"
    );
    assert_eq!(
        l.code[2].as_ref().unwrap().to_string(),
        "STG.E [R2.64+0x4], R5"
    );
    let s = translated(&p);
    assert_eq!(
        s.interface
            .storage_slots
            .iter()
            .copied()
            .collect::<Vec<_>>(),
        vec![2]
    );
    assert!(!s.interface.global_store);
}

/// The carry flag is its own predicate past PT (`pseudo::CC_C`), so a
/// program that guards with P6 keeps it.
#[test]
fn the_carry_predicate_is_not_one_of_the_programs() {
    let guarded = (ldg(4, 2, 4) & !(0xf << 16)) | (6 << 16);
    let p = program(5, &[iadd_cc(2, 8, 0x510), iadd_x(3, 0x514), guarded]);
    let l = relift_gpu_sm53::lower::program(&p).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "IADD3 R2, P10, R8, c[0x0][0x510], RZ"
    );
}

/// An address outside the slots still lowers and translates (the pool
/// index finds it at run time, no slot is scanned); a 32-bit address
/// stops.
#[test]
fn other_addresses_search_and_a_32_bit_one_stops() {
    let add = word(
        Op::Iadd,
        Src::Reg,
        &[("Dest", 2), ("SrcA", 8), ("SrcB", 10), ("WriteCC", 1)],
    );
    let addx = word(
        Op::Iadd,
        Src::Reg,
        &[("Dest", 3), ("SrcA", 9), ("SrcB", 11), ("X", 1)],
    );
    let s = translated(&program(5, &[add, addx, ldg(4, 2, 4)]));
    assert!(s.interface.storage_slots.is_empty());
    assert!(s.interface.pools);
    let short = word(
        Op::Ldg,
        Src::None,
        &[("Dest", 4), ("SrcA", 2), ("E", 0), ("LsSize", 4)],
    );
    let stops = relift_gpu_sm53::lower::stops(&program(5, &[short]));
    assert_eq!(stops[0].reason, "global access through a 32-bit address");
}

/// A negated operand without a carry is IADD3's negated operand; with one
/// it stops.
#[test]
fn a_negated_iadd_operand_lowers_without_a_carry() {
    let sub = word(
        Op::Iadd,
        Src::Reg,
        &[("Dest", 2), ("SrcA", 8), ("SrcB", 10), ("AvgMode", 1)],
    );
    let l = relift_gpu_sm53::lower::program(&program(5, &[sub])).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "IADD3 R2, R8, -R10, RZ"
    );
    let neg_imm = word(
        Op::Iadd,
        Src::Imm,
        &[("Dest", 2), ("SrcA", 8), ("Imm20", 4), ("AvgMode", 1)],
    );
    let l = relift_gpu_sm53::lower::program(&program(5, &[neg_imm])).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "IADD3 R2, R8, 0xfffffffc, RZ"
    );
    let carried = word(
        Op::Iadd,
        Src::Reg,
        &[
            ("Dest", 2),
            ("SrcA", 8),
            ("SrcB", 10),
            ("AvgMode", 2),
            ("WriteCC", 1),
        ],
    );
    let stops = relift_gpu_sm53::lower::stops(&program(5, &[carried]));
    assert_eq!(
        stops[0].reason,
        "IADD with a negated operand and a condition code carry"
    );
    let compare = |cmp: u64| {
        word(
            Op::Isetp,
            Src::Reg,
            &[
                ("SrcA", 9),
                ("SrcB", 11),
                ("IComp", cmp),
                ("X", 1),
                ("SrcPred", 7),
                ("DestPred", 0),
                ("DestPredInv", 7),
            ],
        )
    };
    for cmp in [2, 5] {
        let p = program(5, &[carried, compare(cmp)]);
        let l = relift_gpu_sm53::lower::program(&p).expect("only the zero flag is read");
        assert!(
            l.code[0]
                .as_ref()
                .unwrap()
                .to_string()
                .starts_with("IADD3.CCF"),
            "{:?}",
            l.code[0]
        );
        translated(&p);
    }
    let add = |x: u64| {
        word(
            Op::Iadd,
            Src::Reg,
            &[
                ("Dest", 4),
                ("SrcA", 4),
                ("SrcB", 6),
                ("WriteCC", 1 - x),
                ("X", x),
            ],
        )
    };
    let later = program(5, &[carried, compare(2), add(0), add(1)]);
    assert!(relift_gpu_sm53::lower::stops(&later).is_empty());
    translated(&later);
    let read = relift_gpu_sm53::lower::stops(&program(5, &[carried, compare(2), add(1)]));
    assert_eq!(
        read[0].reason,
        "IADD with a negated operand and a condition code carry"
    );
    for cmp in [1, 3, 4, 6] {
        let stops = relift_gpu_sm53::lower::stops(&program(5, &[carried, compare(cmp)]));
        assert_eq!(
            stops[0].reason, "IADD with a negated operand and a condition code carry",
            "ISETP.X {cmp} reads the carry"
        );
    }
}

/// XMAD lowers to the translator's pseudo-instruction with its halves,
/// signs, shift, merge and C mode, which its known answers check
/// (`gpus/sm86/tests/kat.rs`); `.CC` stops.
#[test]
fn xmad_lowers_to_its_pseudo_instruction() {
    let x = word(
        Op::Xmad,
        Src::Reg,
        &[
            ("Dest", 2),
            ("SrcA", 8),
            ("SrcB", 9),
            ("SrcC", 10),
            ("HiloA", 1),
            ("Psl", 1),
            ("XmadCop", 4),
        ],
    );
    let l = relift_gpu_sm53::lower::program(&program(5, &[x])).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "XMAD.H1A.PSL.CBCC R2, R8, R9, R10"
    );
    let rc = word(
        Op::Xmad,
        Src::RegCBuf,
        &[
            ("Dest", 2),
            ("SrcA", 8),
            ("SrcC", 9),
            ("CbufSlot", 0),
            ("CbufOffset", 0x40),
            ("ASigned", 1),
        ],
    );
    let l = relift_gpu_sm53::lower::program(&program(5, &[rc])).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "XMAD.ASIGNED R2, R8, R9, c[0x0][0x100]"
    );
    let cc = word(
        Op::Xmad,
        Src::Reg,
        &[
            ("Dest", 2),
            ("SrcA", 8),
            ("SrcB", 9),
            ("SrcC", 10),
            ("WriteCC", 1),
        ],
    );
    assert_eq!(
        relift_gpu_sm53::lower::stops(&program(5, &[cc]))[0].reason,
        "XMAD with a condition code carry"
    );
}

/// LEA and LEA.HI lower to the SM86 forms of the same operands; with a
/// carry they stop.
#[test]
fn lea_lowers_to_the_sm86_lea() {
    let lea = word(
        Op::Lea,
        Src::Reg,
        &[
            ("Dest", 2),
            ("SrcA", 8),
            ("SrcB", 9),
            ("ImmU5", 3),
            ("DestPred", 7),
        ],
    );
    let hi = word(
        Op::LeaHi,
        Src::CBuf,
        &[
            ("Dest", 3),
            ("SrcA", 8),
            ("SrcC", 10),
            ("CbufSlot", 0),
            ("CbufOffset", 0x154 / 4),
            ("ImmU5", 3),
            ("DestPred", 7),
        ],
    );
    let p = program(5, &[lea, hi]);
    let l = relift_gpu_sm53::lower::program(&p).expect("lowers");
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "LEA R2, R8, R9, 0x3"
    );
    assert_eq!(
        l.code[1].as_ref().unwrap().to_string(),
        "LEA.HI R3, R8, c[0x0][0x154], R10, 0x3"
    );
    translated(&p);
    let cc = word(
        Op::Lea,
        Src::Reg,
        &[
            ("Dest", 2),
            ("SrcA", 8),
            ("SrcB", 9),
            ("WriteCC", 1),
            ("DestPred", 7),
        ],
    );
    assert_eq!(
        relift_gpu_sm53::lower::stops(&program(5, &[cc]))[0].reason,
        "LEA with a condition code carry"
    );
}
