//! A fragment program that takes and gives back a Maxwell ordered pixel
//! lock (an `SR_ORDERING_TICKET` spin lock on a per-pixel slot), which
//! lowers to an ordered pixel interlock; before that lowering both special
//! register reads stopped.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

pub fn cases() -> Vec<Case> {
    let code = lock_program();
    vec![Case {
        name: "SR_ORDERING_TICKET ordered pixel lock".into(),
        stage: Stage::Fragment,
        code: code
            .iter()
            .enumerate()
            .map(|(k, x)| lk_word(k, x))
            .collect(),
    }]
}

struct Lk {
    op: Op,
    src: Src,
    fields: Vec<(&'static str, u64)>,
    to: Option<usize>,
}

fn lk(op: Op, src: Src, fields: &[(&'static str, u64)]) -> Lk {
    Lk {
        op,
        src,
        fields: fields.to_vec(),
        to: None,
    }
}

fn lk_to(op: Op, to: usize, fields: &[(&'static str, u64)]) -> Lk {
    Lk {
        to: Some(to),
        ..lk(op, Src::None, fields)
    }
}

fn lk_word(k: usize, x: &Lk) -> u64 {
    let offset = relift_gpu_sm53::lower::flow::offset;
    let mut fields = x.fields.clone();
    if let Some(t) = x.to {
        let off = offset(t) as i64 - (offset(k) as i64 + 8);
        fields.push(("Imm24", (off as u64) & 0xff_ffff));
    }
    maxwell(x.op, x.src, &fields)
}

const LK_SETUP: usize = 9;
const LK_ELECT: usize = 19;
const LK_WAIT: usize = 27;
const LK_RELEASE: usize = 38;

fn lk_ret(guard: Option<(u64, bool)>) -> Lk {
    let mut f = vec![("Ccc", 15)];
    if let Some((p, inv)) = guard {
        f.extend([("Pred", p), ("PredInv", u64::from(inv))]);
    }
    lk(Op::Ret, Src::None, &f)
}

fn lk_mov(d: u64, v: u64) -> Lk {
    lk(
        Op::Mov,
        Src::Imm32,
        &[("Dest", d), ("Imm32", v), ("QuadMask", 0xf)],
    )
}

fn lk_s2r(d: u64, sr: u64) -> Lk {
    lk(Op::S2r, Src::None, &[("Dest", d), ("SReg", sr)])
}

fn lk_isetp(p: u64, a: u64, b: u64, cmp: u64) -> Lk {
    lk(
        Op::Isetp,
        Src::Reg,
        &[
            ("SrcA", a),
            ("SrcB", b),
            ("IComp", cmp),
            ("SrcPred", 7),
            ("DestPred", p),
            ("DestPredInv", 7),
        ],
    )
}

fn lk_load(d: u64, a: u64) -> Lk {
    lk(
        Op::Ldg,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("LsSize", 4),
            ("CacheOp", 1),
            ("E", 1),
        ],
    )
}

fn lk_shr16(d: u64, a: u64) -> Lk {
    lk(
        Op::Shr,
        Src::Imm,
        &[("Dest", d), ("SrcA", a), ("Imm20", 0x10), ("M", 1)],
    )
}

fn lock_program() -> Vec<Lk> {
    vec![
        lk_to(Op::Cal, LK_SETUP, &[("Inc", 1)]),
        lk_to(Op::Cal, LK_WAIT, &[("Inc", 1)]),
        lk_mov(9, 0x3f80_0000),
        lk_to(Op::Cal, LK_RELEASE, &[("Inc", 1)]),
        lk_mov(0, 0),
        lk_mov(1, 0),
        lk_mov(2, 0x3e80_0000),
        lk_mov(3, 0x3f80_0000),
        lk(Op::Exit, Src::None, &[("Ccc", 15)]),
        lk_s2r(1, 15),
        lk_s2r(2, 28),
        lk(
            Op::Lop,
            Src::Imm32,
            &[("Dest", 0), ("SrcA", 1), ("Imm32", 0xff)],
        ),
        lk(
            Op::Lop,
            Src::Imm32,
            &[("Dest", 10), ("SrcA", 1), ("Imm32", 0xfe00)],
        ),
        lk(
            Op::Bfi,
            Src::Imm,
            &[("Dest", 0), ("SrcA", 2), ("Imm20", 0x808), ("SrcC", 0)],
        ),
        lk(
            Op::Iadd,
            Src::Imm32,
            &[("Dest", 10), ("SrcA", 10), ("Imm32", 0x200)],
        ),
        lk(
            Op::Iscadd,
            Src::CBuf,
            &[
                ("Dest", 6),
                ("SrcA", 0),
                ("CbufOffset", 0x194),
                ("WriteCC", 1),
                ("Imm5", 2),
            ],
        ),
        lk_shr16(0, 1),
        lk(
            Op::Iadd,
            Src::CBuf,
            &[("Dest", 7), ("SrcA", 0xff), ("CbufOffset", 0x195), ("X", 1)],
        ),
        lk_ret(None),
        lk_s2r(2, 19),
        lk_s2r(3, 0),
        lk(
            Op::Lop,
            Src::Reg,
            &[
                ("Dest", 2),
                ("SrcA", 0xff),
                ("SrcB", 2),
                ("DestPred", 7),
                ("Lop", 3),
                ("NegB", 1),
            ],
        ),
        lk_isetp(1, 2, 0xff, 5),
        lk(
            Op::Vote,
            Src::None,
            &[("Dest", 2), ("SrcPred", 1), ("VoteMode", 1), ("VpDest", 7)],
        ),
        lk(Op::Flo, Src::Reg, &[("Dest", 2), ("SrcB", 2)]),
        lk_isetp(1, 2, 3, 2),
        lk_ret(None),
        lk_to(Op::Cal, LK_ELECT, &[("Inc", 1)]),
        lk_ret(Some((1, true))),
        lk_load(2, 6),
        lk_shr16(2, 2),
        lk_isetp(1, 2, 0, 2),
        lk_ret(Some((1, false))),
        lk_load(2, 6),
        lk_shr16(2, 2),
        lk_isetp(1, 2, 0, 2),
        lk_to(Op::Bra, 33, &[("Ccc", 15), ("Pred", 1), ("PredInv", 1)]),
        lk_ret(None),
        lk_to(Op::Cal, LK_ELECT, &[("Inc", 1)]),
        lk_ret(Some((1, true))),
        lk_s2r(0, 19),
        lk_isetp(0, 0, 0xff, 5),
        lk(Op::Membar, Src::None, &[("Membar", 3)]),
        lk_ret(Some((0, false))),
        lk(
            Op::Vote,
            Src::None,
            &[("Dest", 0), ("SrcPred", 7), ("VpDest", 7)],
        ),
        lk_s2r(3, 0),
        lk(Op::Flo, Src::Reg, &[("Dest", 2), ("SrcB", 0)]),
        lk(Op::Popc, Src::Reg, &[("Dest", 1), ("SrcB", 0)]),
        lk_isetp(0, 2, 3, 2),
        lk(
            Op::Xmad,
            Src::Reg,
            &[("Dest", 3), ("SrcA", 10), ("SrcB", 1), ("SrcC", 0xff)],
        ),
        lk(
            Op::Xmad,
            Src::Reg,
            &[
                ("Dest", 1),
                ("SrcA", 10),
                ("SrcB", 1),
                ("SrcC", 0xff),
                ("Mrg", 1),
                ("HiloB", 1),
            ],
        ),
        lk(
            Op::Xmad,
            Src::Reg,
            &[
                ("Dest", 1),
                ("SrcA", 10),
                ("SrcB", 1),
                ("SrcC", 3),
                ("HiloA", 1),
                ("XmadCop", 4),
                ("Psl", 1),
                ("HiloB", 1),
            ],
        ),
        lk(
            Op::Red,
            Src::None,
            &[("SrcA", 6), ("SrcB", 1), ("E", 1), ("Pred", 0)],
        ),
        lk_ret(None),
    ]
}
