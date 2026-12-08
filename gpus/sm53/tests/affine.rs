//! Global stores whose address is a c[0] base plus an offset affine in the
//! workgroup and thread ids record that shape (`Interface::store_affine`),
//! so a runtime knows the bytes a dispatch writes from its workgroup counts.
//! The programs carry the carry pair as Maxwell's `IADD.CC` and `IADD.X` in a
//! program that also reads the zero flag, which lowers the pair to
//! `IADD3.CCF` (the form Pokemon Scarlet's compute programs take).

use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::lower::flow::offset;
use relift_gpu_sm53::{Op, Program, Src};

struct I {
    op: Op,
    src: Src,
    fields: Vec<(&'static str, u64)>,
    to: Option<usize>,
}

fn i(op: Op, src: Src, fields: &[(&'static str, u64)]) -> I {
    I {
        op,
        src,
        fields: fields.to_vec(),
        to: None,
    }
}

fn word(k: usize, x: &I) -> u64 {
    let e = ENCODINGS
        .iter()
        .find(|e| (e.op, e.src) == (x.op, x.src))
        .expect("an encoding");
    let mut fields = vec![("Pred", 7)];
    fields.extend(x.fields.iter().copied());
    if let Some(t) = x.to {
        let off = offset(t) as i64 - (offset(k) as i64 + 8);
        fields.push(("Imm24", (off as u64) & 0xff_ffff));
    }
    let mut w = e.bits;
    for (name, v) in fields {
        let f = e.form.field(name).unwrap_or_else(|| panic!("{name}"));
        let mut parts = f.parts.to_vec();
        parts.sort_by_key(|p| p.0);
        let mut rest = v;
        for (shift, mask) in parts {
            let bits = mask.count_ones();
            let part = if f.kind == Kind::Bool && v != 0 {
                mask
            } else {
                let x = rest & ((1u64 << bits) - 1);
                rest >>= bits;
                x & mask
            };
            w = (w & !(mask << shift)) | (part << shift);
        }
    }
    w
}

const TID_X: u64 = 0x21;
const TID_Y: u64 = 0x22;
const TID_Z: u64 = 0x23;
const CTAID_X: u64 = 0x25;
const CTAID_Y: u64 = 0x26;
const CTAID_Z: u64 = 0x27;

fn s2r(d: u64, sr: u64) -> I {
    i(Op::S2r, Src::None, &[("Dest", d), ("SReg", sr)])
}

/// `ISCADD Rd, Ra, Rb, s`: `(Ra << s) + Rb`.
fn iscadd(d: u64, a: u64, b: u64, s: u64) -> I {
    i(
        Op::Iscadd,
        Src::Reg,
        &[("Dest", d), ("SrcA", a), ("SrcB", b), ("Imm5", s)],
    )
}

fn shl(d: u64, a: u64, s: u64) -> I {
    i(Op::Shl, Src::Imm, &[("Dest", d), ("SrcA", a), ("Imm20", s)])
}

fn iadd(d: u64, a: u64, b: u64) -> I {
    i(Op::Iadd, Src::Reg, &[("Dest", d), ("SrcA", a), ("SrcB", b)])
}

fn iadd32i(d: u64, a: u64, v: u64) -> I {
    i(
        Op::Iadd,
        Src::Imm32,
        &[("Dest", d), ("SrcA", a), ("Imm32", v)],
    )
}

/// `SHL Rd, Ra, Rb`: a shift by a register, a multiply by `2^Rb`.
fn shl_r(d: u64, a: u64, b: u64) -> I {
    i(Op::Shl, Src::Reg, &[("Dest", d), ("SrcA", a), ("SrcB", b)])
}

/// `IADD.CC Rd, Ra, c[0][off]` then `IADD.X Rd+1, RZ, c[0][off+4]`.
fn base_pair(d: u64, a: u64, off: u64) -> [I; 2] {
    [
        i(
            Op::Iadd,
            Src::CBuf,
            &[
                ("Dest", d),
                ("SrcA", a),
                ("CbufSlot", 0),
                ("CbufOffset", off / 4),
                ("WriteCC", 1),
            ],
        ),
        i(
            Op::Iadd,
            Src::CBuf,
            &[
                ("Dest", d + 1),
                ("SrcA", 255),
                ("CbufSlot", 0),
                ("CbufOffset", (off + 4) / 4),
                ("X", 1),
            ],
        ),
    ]
}

/// `STG.E` of `size` (`LsSize`: 4 a word, 5 a doubleword) at `[Ra + off]`.
fn stg(v: u64, a: u64, size: u64, off: u64) -> I {
    i(
        Op::Stg,
        Src::None,
        &[
            ("Dest", v),
            ("SrcA", a),
            ("E", 1),
            ("LsSize", size),
            ("Imm24", off),
        ],
    )
}

fn ldg(d: u64, a: u64) -> I {
    i(
        Op::Ldg,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("E", 1),
            ("LsSize", 4),
            ("Imm24", 0),
        ],
    )
}

/// A compute program of `code`, then a branch on the zero flag (`BRA.NEU`,
/// so every `.CC` lowers to the flag-writing `IADD3.CCF`) to the `EXIT`
/// after it.
fn compute(code: Vec<I>) -> Program {
    let mut code = code;
    let k = code.len();
    code.push(I {
        to: Some(k + 1),
        ..i(Op::Bra, Src::None, &[("Ccc", 13)])
    });
    code.push(i(Op::Exit, Src::None, &[("Ccc", 15)]));
    let mut b = 0x1234_5678u32.to_le_bytes().to_vec();
    b.resize(0x30, 0);
    let mut words: Vec<u64> = code.iter().enumerate().map(|(k, x)| word(k, x)).collect();
    while !words.len().is_multiple_of(3) {
        words.push(word(0, &i(Op::Nop, Src::None, &[])));
    }
    for c in words.chunks(3) {
        b.extend(0u64.to_le_bytes());
        for w in c {
            b.extend(w.to_le_bytes());
        }
    }
    let p = Program::parse(&b).expect("parses");
    assert!(p.sph.is_none(), "a compute program");
    p
}

fn interface(p: &Program) -> relift_gpu_nv::translate::Interface {
    let l = relift_gpu_sm53::lower::program(p).unwrap_or_else(|e| panic!("stops: {e:?}"));
    let text: Vec<String> = l
        .code
        .iter()
        .map(|i| i.as_ref().map(ToString::to_string).unwrap_or_default())
        .collect();
    assert!(
        text.iter().any(|t| t.starts_with("IADD3.CCF")),
        "the pair lowers to IADD3.CCF: {text:#?}"
    );
    relift_gpu_nv::translate::translate(&l)
        .unwrap_or_else(|e| panic!("translate: {e:?}"))
        .interface
}

/// `(c0, strides, (k_lo, k_hi, lo, hi))` of an affine store entry.
type Entry = (u32, [i32; 6], (i32, i32, i32, i32));

fn affine(i: &relift_gpu_nv::translate::Interface) -> Vec<Entry> {
    i.store_affine
        .iter()
        .map(|(s, a)| (s.c0, s.ids, (a.k_lo, a.k_hi, a.lo, a.hi)))
        .collect()
}

/// Scarlet's shape: `g = ctaid.x * 32 + tid.x`, then a doubleword at
/// `c[0][0x310] + g * 16` and a word at `+ 0xc`.
fn scarlet(first: Vec<I>) -> Program {
    let mut c = first;
    c.extend([iscadd(38, 38, 1, 5), shl(38, 38, 4)]);
    c.extend(base_pair(32, 38, 0x310));
    c.push(stg(2, 32, 5, 0));
    c.push(iadd32i(4, 38, 0xc));
    c.extend(base_pair(4, 4, 0x310));
    c.push(stg(3, 4, 4, 0));
    compute(c)
}

fn ids() -> Vec<I> {
    vec![s2r(38, CTAID_X), s2r(1, TID_X)]
}

#[test]
fn a_store_at_a_base_plus_strided_ids_records_its_exact_bytes() {
    let i = interface(&scarlet(ids()));
    assert!(i.global_store);
    assert!(!i.unranged_stores, "{:?}", i.store_affine);
    // ctaid.x * 512 + tid.x * 16; the doubleword at k 0 reaches bytes 0..=7,
    // the word at k 0xc bytes 0xc..=0xf
    assert_eq!(
        affine(&i),
        vec![(0x310, [512, 0, 0, 16, 0, 0], (0, 0xc, 0, 0xf))]
    );
}

#[test]
fn y_and_z_ids_are_strided_too() {
    let mut c = vec![
        s2r(10, CTAID_Y),
        s2r(11, CTAID_Z),
        s2r(12, TID_Y),
        s2r(13, TID_Z),
        iscadd(20, 10, 12, 3),
        shl(21, 13, 7),
        iadd(20, 20, 21),
        iscadd(20, 11, 20, 10),
        shl(20, 20, 2),
    ];
    c.extend(base_pair(22, 20, 0x320));
    c.push(stg(5, 22, 4, 0x10));
    let i = interface(&compute(c));
    assert!(!i.unranged_stores, "{:?}", i.store_affine);
    // (ctaid.y * 8 + tid.y + tid.z * 128 + ctaid.z * 1024) * 4, a word at +0x10
    assert_eq!(
        affine(&i),
        vec![(0x320, [0, 32, 4096, 0, 4, 512], (0, 0, 0x10, 0x13))]
    );
}

/// Each near miss keeps the program unranged, beside its twin that is
/// ranged (so the test fails where the analysis is missing or too lax).
#[test]
fn near_misses_keep_the_program_unranged() {
    let ranged = |p: &Program| {
        let i = interface(p);
        !i.unranged_stores && !i.store_affine.is_empty()
    };
    assert!(ranged(&scarlet(ids())), "the twin");
    // tid.x replaced by a value loaded from memory
    assert!(
        !ranged(&scarlet(vec![s2r(38, CTAID_X), ldg(1, 40)])),
        "a loaded value"
    );
    // R1 never written: unbounded
    assert!(
        !ranged(&scarlet(vec![s2r(38, CTAID_X)])),
        "an unwritten register"
    );
    // R1 written on one path only (a guarded S2R)
    let guarded = I {
        fields: vec![("Dest", 1), ("SReg", TID_X), ("Pred", 0)],
        ..s2r(1, TID_X)
    };
    assert!(
        !ranged(&scarlet(vec![s2r(38, CTAID_X), guarded])),
        "a guarded write"
    );
    // g << tid.y: a multiplier that is not a constant (the twin shifts by 4)
    let mut c = ids();
    c.extend([s2r(2, TID_Y), iscadd(38, 38, 1, 5), shl_r(38, 38, 2)]);
    c.extend(base_pair(32, 38, 0x310));
    c.push(stg(2, 32, 5, 0));
    assert!(!ranged(&compute(c)), "a multiplier that is an id");
}

/// `MOV Rd, c[0][off]`.
fn mov_c0(d: u64, off: u64) -> I {
    i(
        Op::Mov,
        Src::CBuf,
        &[
            ("Dest", d),
            ("CbufSlot", 0),
            ("CbufOffset", off / 4),
            ("QuadMask", 0xf),
        ],
    )
}

/// `LDG.E` of `size` (`LsSize`: 4 a word, 6 16 bytes) at `[Ra + off]`.
fn ldg_at(d: u64, a: u64, size: u64, off: u64) -> I {
    i(
        Op::Ldg,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("E", 1),
            ("LsSize", size),
            ("Imm24", off),
        ],
    )
}

fn guarded(x: I) -> I {
    let mut f = x.fields.clone();
    f.push(("Pred", 0));
    I { fields: f, ..x }
}

/// Pokemon Scarlet's e446ca06 loads: a word at `c[0][0x280] + 0x24` (compute
/// uniform buffer slot 7 of the Switch 1 table), 16 bytes at `+ 0x40`, and
/// 16 bytes at `c[0][0x310] + (ctaid.x * 32 + tid.x) * 16`: each recorded
/// with its exact bytes, and the program's loads all ranged.
#[test]
fn loads_from_a_c0_pair_or_affine_ids_record_their_bytes() {
    let mut c = ids();
    c.extend([mov_c0(44, 0x280), mov_c0(45, 0x284)]);
    c.push(ldg_at(0, 44, 4, 0x24));
    c.push(ldg_at(4, 44, 6, 0x40));
    c.extend([iscadd(38, 38, 1, 5), shl(38, 38, 4)]);
    c.extend(base_pair(32, 38, 0x310));
    c.push(ldg_at(8, 32, 6, 0));
    let i = interface(&compute(c));
    assert!(i.global_memory);
    assert!(!i.unranged_loads);
    assert_eq!(
        i.load_ranges
            .iter()
            .map(|(&k, &v)| (k, v))
            .collect::<Vec<_>>(),
        vec![(0x280, (0x24, 0x4f))]
    );
    let a: Vec<Entry> = i
        .load_affine
        .iter()
        .map(|(s, a)| (s.c0, s.ids, (a.k_lo, a.k_hi, a.lo, a.hi)))
        .collect();
    assert_eq!(a, vec![(0x310, [512, 0, 0, 16, 0, 0], (0, 0, 0, 0xf))]);
}

/// A load whose base came from memory, a pair under a guard the load does
/// not share, or a pair of words not next to each other reads anywhere,
/// beside its twin that is ranged.
#[test]
fn load_near_misses_keep_the_loads_unranged() {
    let unranged = |c: Vec<I>| {
        let l = relift_gpu_sm53::lower::program(&compute(c)).expect("lowers");
        relift_gpu_nv::translate::translate(&l)
            .expect("translates")
            .interface
            .unranged_loads
    };
    let pair = || vec![mov_c0(44, 0x280), mov_c0(45, 0x284)];
    let mut twin = pair();
    twin.push(ldg_at(0, 44, 4, 0x24));
    assert!(!unranged(twin), "the twin");
    // the base loaded from memory (dbbf1482's shape)
    let mut c = pair();
    c.push(ldg_at(2, 44, 5, 0));
    c.push(ldg_at(0, 2, 4, 0));
    assert!(unranged(c), "a base loaded from memory");
    // a guarded pair read by an unguarded load
    let mut c = vec![guarded(mov_c0(44, 0x280)), guarded(mov_c0(45, 0x284))];
    c.push(ldg_at(0, 44, 4, 0x24));
    assert!(unranged(c), "a guarded pair");
    // the same guard on the pair and the load (e446ca06's @P0 MOV, @P0 LDG)
    let mut c = vec![guarded(mov_c0(4, 0x340)), guarded(mov_c0(5, 0x344))];
    c.push(guarded(ldg_at(0, 4, 4, 0)));
    assert!(!unranged(c), "one guard");
    // words that are not a doubleword
    let mut c = vec![mov_c0(44, 0x280), mov_c0(45, 0x28c)];
    c.push(ldg_at(0, 44, 4, 0x24));
    assert!(unranged(c), "a split pair");
}
