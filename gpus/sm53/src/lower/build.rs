//! The lowering of each Maxwell form the table does not stop: the
//! instruction of the SM86 form of an exact row, the pseudo-instruction of
//! a pseudo row, or the named stop of a case the evidence does not cover.
//!
//! Each instruction is built as `relift-gpu-sm86`'s decoder gives that SM86
//! form: the same mnemonic, modifiers in nvdisasm's order, operands and
//! named fields, so the translator runs it as it runs the SM86 form.

use relift_gpu_nv::fields::{Cbuf, CbufIndex, Fields, Handle, Tex};
use relift_gpu_nv::translate::pseudo::{
    CC_ZERO, FCMP as FCMP_OP, FRND_SAT, HADD2_MRG_H0, HADD2_MRG_H1, HALF_CBUF_F32, HALF_FMZ,
    HALF_IN_FTZ, I2F_IABS, I2F_INEG, I2I_MAXWELL, IADD_FLAGS, ICMP as ICMP_OP, IPA_MUL, IPA_SAT,
    ISETP_CC, MUFU_SAT, MXF2F, RRO_EX2, RRO_SINCOS, VIDEO_SEL, VMNMX, VSETP, XMAD, cc_test_pred,
};
use relift_gpu_nv::{CBank, Inst as Inst86, Operand, RegMods};

use super::flow::{self, Flow};
use crate::form::{Op, Src};
use crate::inst::Inst;

/// What one Maxwell instruction becomes.
#[derive(Clone, Debug, PartialEq)]
pub enum Lowered {
    /// An instruction of the SM86 form that behaves the same.
    Exact(Inst86),
    /// A pseudo-instruction for the translator (see
    /// `relift_gpu_nv::translate::pseudo`).
    Pseudo(Inst86),
    /// Not translated, and why.
    Stop(&'static str),
}

const RZ: u64 = 255;
const PT: u64 = 7;

/// The stop of a constant offset the SM86 field cannot hold.
const HIGH_OFFSET: &str = "constant offset at or above 0x8000 (SM86 reads it as negative)";

fn f(i: &Inst, name: &str) -> u64 {
    i.get(name).unwrap_or(0)
}

/// An instruction `name` under the guard of `i`.
fn inst(i: &Inst, name: &'static str) -> Inst86 {
    let mut p = Inst86::new(name);
    p.guard = match i.guard() {
        Some((7, false)) | None => None,
        Some((n, not)) => Some(Operand::Pred(n, not)),
    };
    p
}

/// `p` with each of `mods` that is not empty.
fn with(mut p: Inst86, mods: &[&'static str]) -> Inst86 {
    p.mods.extend(mods.iter().filter(|m| !m.is_empty()));
    p
}

fn reg(n: u64) -> Operand {
    Operand::Reg(n as u8, RegMods::default())
}

fn reg_m(n: u64, neg: bool, abs: bool) -> Operand {
    Operand::Reg(
        n as u8,
        RegMods {
            neg,
            abs,
            ..RegMods::default()
        },
    )
}

fn pred(n: u64, not: bool) -> Operand {
    Operand::Pred(n as u8, not)
}

/// `c[bank][offset]` with an offset in bytes below 0x8000.
fn cbuf(bank: u64, offset: u64, neg: bool, abs: bool) -> Operand {
    Operand::CBuf {
        bank: CBank::Imm(bank as u32),
        index: None,
        offset: offset as i64,
        mods: RegMods {
            neg,
            abs,
            ..RegMods::default()
        },
        space: false,
    }
}

/// The constant of a Maxwell constant source: bank and byte offset.
fn cbuf_of(i: &Inst, neg: bool, abs: bool) -> Result<Operand, &'static str> {
    let off = f(i, "CbufOffset") << 2;
    if off >= 0x8000 {
        return Err(HIGH_OFFSET);
    }
    Ok(cbuf(f(i, "CbufSlot"), off, neg, abs))
}

/// The byte offset of instruction index `t` as a branch target.
fn target(t: usize) -> Operand {
    Operand::Target(16 * t as i64)
}

/// The float second source of an ALU form: a register (`SrcB`), the 32-bit
/// immediate (Maxwell's 20 bits are the top of the float) with the
/// negation and absolute value folded into its bits, or a constant, each
/// with `neg` and `abs`.
fn src_b(i: &Inst, neg: bool, abs: bool) -> Result<Operand, &'static str> {
    Ok(match i.enc.src {
        Src::Reg => reg_m(f(i, "SrcB"), neg, abs),
        Src::Imm | Src::Imm32 => {
            let mut bits = if i.enc.src == Src::Imm {
                f(i, "Imm20") << 12
            } else {
                f(i, "Imm32")
            };
            if abs {
                bits &= 0x7fff_ffff;
            }
            if neg {
                bits ^= 0x8000_0000;
            }
            Operand::F32(bits as u32, false)
        }
        Src::CBuf => cbuf_of(i, neg, abs)?,
        _ => return Err("no SM86 operand form"),
    })
}

/// The lowering of `i`, if its form has one; `None` for a form the table
/// stops. The control forms need the program's control-flow pass `f`.
pub fn lower(i: &Inst, f: Option<&Flow>) -> Option<Lowered> {
    if let Some(fl) = f.filter(|fl| fl.dispatch) {
        if matches!(i.op(), Op::Getcrsptr | Op::Setcrsptr) {
            let (op, r) = if i.op() == Op::Getcrsptr {
                ("MXGETCRS", "Dest")
            } else {
                ("MXSETCRS", "SrcA")
            };
            let mut p = inst(i, op);
            p.mods.push(relift_gpu_nv::translate::pseudo::MX_DISPATCH);
            p.ops.extend([reg(i.get(r)?), Operand::Hex(i.word)]);
            return Some(Lowered::Pseudo(p));
        }
        let token = match i.op() {
            Op::Ssy | Op::Sync => Some(0),
            Op::Pbk | Op::Brk => Some(1),
            Op::Pcnt | Op::Cont => Some(2),
            Op::Pret | Op::Cal | Op::Jcal | Op::Ret => Some(3),
            Op::Plongjmp | Op::Longjmp => Some(4),
            Op::Pexit => Some(5),
            _ => None,
        };
        if let Some(kind) = token {
            return Some(runtime_stack(i, fl, kind).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
    }
    if matches!(i.op(), Op::Bpt | Op::Ide | Op::Idp | Op::Rtt | Op::Stp) {
        if i.op() == Op::Bpt && i.get("Bpt") == Some(5) {
            return Some(Lowered::Pseudo(with(inst(i, "MEMBAR"), &["GPU"])));
        }
        let mut p = with(
            inst(i, "BPT"),
            &["TRAP", relift_gpu_nv::translate::pseudo::MXFAULT],
        );
        p.ops.extend([Operand::Hex(i.at), Operand::Hex(i.word)]);
        return Some(Lowered::Pseudo(p));
    }
    let r = match (i.op(), i.enc.src) {
        (Op::Nop | Op::Depbar, _) => Ok(inst(i, "NOP")),
        (Op::Getcrsptr | Op::Setcrsptr | Op::Pexit, _) => {
            Err("control stack operation outside the dispatch pass")
        }
        (Op::Jmx, _) if i.get("SrcA") == Some(RZ) => bra(i, f),
        (Op::Bra | Op::Jmp, _) => bra(i, f),
        (Op::Brx | Op::Jmx, _) => brx(i, f),
        (Op::Exit, _) => exit(i, f),
        (Op::Kil, _) => kil(i, f),
        (Op::Ssy | Op::Pbk | Op::Pcnt | Op::Pret | Op::Plongjmp, _) => push(i, f),
        (Op::Cal | Op::Jcal, _) => call(i, f),
        (Op::Lepc, _) => lepc(i, f),
        (Op::Sync | Op::Brk | Op::Cont | Op::Ret | Op::Longjmp, _) => pop(i, f),
        (Op::Fmul, _) => fmul(i),
        (Op::Fadd, _) => fadd(i),
        (Op::Ffma, _) => ffma(i),
        (Op::Mufu, _) => return Some(mufu(i)),
        (Op::Rro, _) => return Some(rro(i)),
        (Op::Imad | Op::Imul, _) => integer_product(i),
        (Op::ShfL | Op::ShfR, _) => funnel_shift(i),
        (Op::Prmt, _) => byte_permute(i),
        (Op::Dadd | Op::Dmul | Op::Dfma, _) => double_arithmetic(i),
        (Op::Dmnmx, _) => {
            return Some(double_minmax(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Dsetp, _) => double_predicates(i),
        (Op::Dset, _) => {
            return Some(double_predicates(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Hmul2 | Op::Hfma2, Src::CBuf | Src::RegCBuf) => {
            return Some(mixed_product(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Hset2, Src::CBuf) => {
            return Some(half_compare(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Hmul2 | Op::Hfma2, _) => return Some(half_product(i)),
        (Op::Hset2, _) => return Some(half_form(half_compare(i))),
        (Op::Al2p | Op::Isberd | Op::Out, _) => geometry_io(i, f),
        (Op::Pixld, _) => return Some(pixel_input(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Imadsp, _) => return Some(imadsp(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Vadd | Op::Vmad | Op::Vset | Op::Vabsdiff | Op::Vshl | Op::Vshr, _) => {
            return Some(video_word(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Vabsdiff4, _) => {
            return Some(video_sad(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Vsetp, _) => {
            return Some(match video_predicate(i) {
                Ok(p) if p.mnemonic == VSETP => Lowered::Pseudo(p),
                r => r.map_or_else(Lowered::Stop, Lowered::Exact),
            });
        }
        (Op::Txd | Op::TxdB, _) => txd(i),
        (Op::Mov, Src::Imm) => mov(i, "MOV with a lane mask other than 0xf", || int_b(i)),
        (Op::Mov, Src::Imm32) => mov32i(i),
        (Op::Mov, Src::CBuf) => mov_c(i),
        (Op::Mov, Src::Reg) => mov_r(i),
        (Op::Fmnmx, _) => fmnmx(i),
        (Op::Fsetp, _) => fsetp(i),
        (Op::Fchk, _) => return Some(fchk(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Fset, _) => fset(i, f),
        (Op::Iset, _) => return Some(iset(i, f).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Sel, _) => sel(i),
        (Op::Imnmx, _) => imnmx(i),
        (Op::Hadd2, _) => return Some(hadd2(i)),
        (Op::Tld4 | Op::Tld4B, _) => tld4(i),
        (Op::Lop3, _) => lop3(i),
        (Op::P2r, _) => return Some(p2r(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::R2p, _) => r2p(i),
        (Op::Shfl, _) => shfl(i),
        (Op::Fswzadd, _) => fswzadd(i),
        (Op::Hsetp2, _) => return Some(half_form(hsetp2(i))),
        (Op::Bfe, _) => return Some(bfe(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Bfi, _) => return Some(bfi(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Pset | Op::Psetp, _) => {
            return Some(pset(i, f).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Isetp, _) => {
            return Some(match isetp(i) {
                Ok(p) if p.has(ISETP_CC) => Lowered::Pseudo(p),
                r => r.map_or_else(Lowered::Stop, Lowered::Exact),
            });
        }
        (Op::Ldc, _) => ldc(i),
        (Op::Shl, _) => shl(i),
        (Op::Shr, _) => shr(i),
        (Op::Lop, _) => lop(i),
        (Op::S2r | Op::Cs2r, _) => {
            return Some(match s2r(i) {
                Ok(p) if p.has(relift_gpu_nv::translate::pseudo::Y_DIRECTION) => Lowered::Pseudo(p),
                r => r.map_or_else(Lowered::Stop, Lowered::Exact),
            });
        }
        (Op::Votevtg, _) => Ok(inst(i, "NOP")),
        (Op::I2f, _) => return Some(i2f(i)),
        (Op::F2i, _) => {
            return Some(match f2i(i) {
                Err(e) => Lowered::Stop(e),
                Ok(p) if p.has(HALF_IN_FTZ) => Lowered::Pseudo(p),
                Ok(p) => Lowered::Exact(p),
            });
        }
        (Op::F2f, _) => return Some(f2f(i)),
        (Op::Ast, _) => ast(i),
        (Op::Texs | Op::TexsF16, _) => texs(i),
        (Op::Tex, _) => tex(i, false),
        (Op::TexB, _) => tex(i, true),
        (Op::Tld4s | Op::Tld4sF16, _) => tld4s(i),
        (Op::Tlds | Op::TldsF16, _) => tlds(i),
        (Op::Tld | Op::TldB, _) => tld(i),
        (Op::Tmml, _) => tmml(i, false),
        (Op::TmmlB, _) => tmml(i, true),
        (Op::Txa, _) => return Some(txa(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Txq, _) => txq(i, false),
        (Op::TxqB, _) => txq(i, true),
        (Op::Ald, _) => ald(i),
        (Op::Ipa, _) => return Some(ipa(i, f)),
        (Op::Iadd | Op::Iscadd, _) => {
            let add = if i.op() == Op::Iadd { iadd } else { iscadd };
            return Some(match add(i, f) {
                Ok(p) if p.has(IADD_FLAGS) => Lowered::Pseudo(p),
                r => r.map_or_else(Lowered::Stop, Lowered::Exact),
            });
        }
        (Op::Fcmp, _) => return Some(fcmp(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Icmp, _) => return Some(icmp(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::I2i, _) => return Some(i2i(i, f).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        (Op::Iadd3, _) => return Some(iadd3(i)),
        (Op::Cset | Op::Csetp, _) => {
            return Some(cset(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Getlmembase | Op::Setlmembase, _) => {
            let Some(token) = f.and_then(|flow| flow.lmem_token) else {
                return Some(Lowered::Stop(
                    "LMEMBASE needs a straight-line initialized token without local address consumers",
                ));
            };
            let mut p = with(inst(i, "MOV"), &["LMEMBASE"]);
            let temp = reg(u64::from(token));
            p.ops = if i.op() == Op::Getlmembase {
                vec![reg(i.get("Dest")?), temp]
            } else {
                vec![temp, reg(i.get("SrcA")?)]
            };
            return Some(Lowered::Pseudo(p));
        }
        (Op::Ldl, _) => local(i, false),
        (Op::Stl, _) => local(i, true),
        (Op::Lea, _) => lea(i, false),
        (Op::LeaHi, _) => lea(i, true),
        (Op::Ld | Op::St, _) => {
            return Some(generic(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Ldg, _) => ldg(i),
        (Op::Xmad, _) => return Some(xmad(i)),
        (Op::Stg, _) => stg(i),
        (
            Op::SustD
            | Op::SustDB
            | Op::SuldD
            | Op::SuldDB
            | Op::SustB
            | Op::Sust
            | Op::SuldB
            | Op::Suld
            | Op::SuredB
            | Op::Sured
            | Op::Suatom
            | Op::SuatomCas
            | Op::SuatomCasB
            | Op::SuatomB
            | Op::SuatomB2,
            _,
        ) => surface(i),
        (Op::Vote, _) => vote(i),
        (Op::Flo, _) => flo(i),
        (Op::Popc, _) => popc(i),
        (Op::Lds, _) => shared(i, false),
        (Op::Sts, _) => shared(i, true),
        (Op::Atoms, _) => atoms(i),
        (Op::Atom, _) => atom(i),
        (Op::AtomCas | Op::AtomsCas, _) => cas(i),
        (Op::Red, _) => red(i),
        (Op::Bar, _) => bar(i),

        (Op::Cctlt, _) => {
            let mut p = inst(i, "CCTLT");
            match (i.get("CctltOp")?, i.get("TsIdx13")) {
                (0, Some(_)) => p.mods.extend(["MAXWELL", "IVALL"]),
                (1, idx) => {
                    p.mods.extend(["MAXWELL", "IVTH"]);
                    p.ops.push(match idx {
                        Some(n) => Operand::Hex(n),
                        None => reg(i.get("SrcC")?),
                    });
                }
                _ => return Some(Lowered::Stop("reserved CCTLT form")),
            }
            return Some(Lowered::Pseudo(p));
        }
        (Op::Cctl | Op::Cctll, _) => {
            let local = i.op() == Op::Cctll;
            return Some(
                if i.get("CctlOp") == Some(6)
                    && i.get("Cache") == Some(0)
                    && i.get("SrcA") == Some(RZ)
                    && i.get(if local { "Imm22" } else { "Imm30" }) == Some(0)
                {
                    Lowered::Pseudo(with(inst(i, i.op().name()), &["MAXWELL", "IVALL"]))
                } else if local {
                    Lowered::Stop("CCTLL other than local IVALL")
                } else {
                    Lowered::Stop("CCTL other than data-cache IVALL")
                },
            );
        }
        (Op::B2r, _) if i.get("Mode") == Some(1) => b2r(i),
        (Op::B2r | Op::R2b, _) => {
            return Some(bar_state(i).map_or_else(Lowered::Stop, Lowered::Pseudo));
        }
        (Op::Sam, _) => return Some(Lowered::Pseudo(inst(i, "MXSAM"))),
        (Op::Ram, _) => return Some(Lowered::Pseudo(inst(i, "MXRAM"))),
        (Op::Membar, _) => membar(i),
        (Op::Vmnmx, _) => return Some(vmnmx(i).map_or_else(Lowered::Stop, Lowered::Pseudo)),
        _ => return None,
    };
    Some(r.map_or_else(Lowered::Stop, Lowered::Exact))
}

type Res = Result<Inst86, &'static str>;

/// The second source of an integer form: a register, the immediate
/// (Imm20 sign-extended from 20 bits, or Imm32), or a constant.
fn int_b(i: &Inst) -> Result<Operand, &'static str> {
    Ok(match i.enc.src {
        Src::Reg => reg(f(i, "SrcB")),
        Src::Imm => {
            let v = f(i, "Imm20");
            let v = if v & 0x8_0000 != 0 {
                v | 0xfff0_0000
            } else {
                v
            };
            Operand::Hex(v & 0xffff_ffff)
        }
        Src::Imm32 => Operand::Hex(f(i, "Imm32")),
        Src::CBuf => cbuf_of(i, false, false)?,
        _ => return Err("no SM86 operand form"),
    })
}

/// `o` negated when `neg`: a register or constant with its negation
/// modifier, an immediate as its two's complement.
fn negated(o: Operand, neg: bool) -> Operand {
    if !neg {
        return o;
    }
    match o {
        Operand::Reg(n, m) => Operand::Reg(n, RegMods { neg: true, ..m }),
        Operand::CBuf {
            bank,
            index,
            offset,
            mods,
            space,
        } => Operand::CBuf {
            bank,
            index,
            offset,
            mods: RegMods { neg: true, ..mods },
            space,
        },
        Operand::Hex(v) => Operand::Hex(v.wrapping_neg() & 0xffff_ffff),
        o => o,
    }
}

/// The carry predicate of a program's condition code (`pseudo::CC_C`), for a form that writes or reads it.
fn cc_pred(f: Option<&Flow>) -> Result<u8, &'static str> {
    match f {
        Some(Flow { cc: Some(p), .. }) => Ok(*p),
        Some(_) => Err("condition code carry without its predicate"),
        None => Err("condition code carry outside a program"),
    }
}

/// The predicate operand that holds the condition code test `Ccc` of `i`, `None` for `T` (see `flow::cc_read`);
/// `!PT` for `F`.
fn cc_cond(i: &Inst) -> Result<Option<Operand>, &'static str> {
    let t = f(i, "Ccc");
    match flow::cc_read(t) {
        Some(flow::CcRead::Const(true)) => Ok(None),
        Some(flow::CcRead::Const(false)) => Ok(Some(pred(PT, true))),
        Some(flow::CcRead::Pred(p, neg)) => Ok(Some(pred(u64::from(p), neg))),
        Some(flow::CcRead::Test(t)) => Ok(Some(pred(u64::from(cc_test_pred(t)), false))),
        None => Err("a clip state test of the condition code"),
    }
}

/// `p` with the guard `cond` where it has none; a guard and a test together stop.
fn guard_with(mut p: Inst86, cond: Option<Operand>) -> Res {
    if let Some(c) = cond {
        if p.guard.is_some() {
            return Err("a guard and a condition code test on one instruction");
        }
        p.guard = Some(c);
    }
    Ok(p)
}

/// `p` with the carry-out predicate fields of `IADD3`, `IMAD` and `LEA`:
/// `pd` the first (`PT` for none), the second none.
fn carry_out(mut p: Inst86, pd: u8) -> Inst86 {
    p.fields = Fields {
        pd,
        pd2: PT as u8,
        ..Fields::default()
    };
    p
}

/// `IADD Rd, Ra, B` with `.CC` and `.X`: SM86 `IADD3 Rd, Pcc, Ra, B, RZ`
/// (the carry out into the condition code's predicate where `.CC`), and
/// with `.X` `IADD3.X Rd, Pcc, Ra, B, RZ, Pcc, !PT` (the carry in from it).
/// Ryujinx's EmitIadd adds the carry flag for `.X` and sets it from the
/// unsigned wrap of the sum, which is IADD3's carry out of a two-term sum.
/// A negated operand (AvgMode NegA, NegB) is IADD3's negated operand.
/// With `.CC` it is the pseudo-instruction `IADD3.CCF` of the negated
/// operand, which computes Ryujinx's flags from the negated value (carry
/// `d < a'` with `a'` the negated or plain first term: the carry of
/// `a + -0` is 0, IADD3's of `a + ~0 + 1` would be 1). With `.X` alone the
/// sum `a' + b' + C` is IADD3.X's. `.PO` and `.SAT` stop.
fn iadd(i: &Inst, fl: Option<&Flow>) -> Res {
    let avg = f(i, "AvgMode");
    if avg == 3 {
        return Err("IADD.PO");
    }
    if f(i, "Sat") != 0 {
        return Err("IADD.SAT");
    }
    let (cc_out, x) = (f(i, "WriteCC") != 0, f(i, "X") != 0);
    let cc = if cc_out || x {
        Some(cc_pred(fl)?)
    } else {
        None
    };
    if cc_out && (avg != 0 || fl.is_some_and(|w| w.cc_znv)) {
        // Every flag: the pseudo-instruction `IADD3.CCF` (see `relift_gpu_nv::translate::pseudo::IADD_FLAGS`).
        let mut p = with(inst(i, "IADD3"), &[IADD_FLAGS, if x { "X" } else { "" }]);
        p.ops.push(reg(f(i, "Dest")));
        p.ops.push(reg_m(f(i, "SrcA"), avg == 2, false));
        p.ops.push(negated(int_b(i)?, avg == 1));
        p.ops
            .push(Operand::Hex(u64::from(fl.map_or(0, |w| w.cc_tests))));
        return Ok(p);
    }
    let mut p = if x {
        with(inst(i, "IADD3"), &["X"])
    } else {
        inst(i, "IADD3")
    };
    p.ops.push(reg(f(i, "Dest")));
    let out = if cc_out {
        cc.unwrap_or(PT as u8)
    } else {
        PT as u8
    };
    if cc_out {
        p.ops.push(pred(u64::from(out), false));
    }
    p.ops.push(reg_m(f(i, "SrcA"), avg == 2, false));
    p.ops.push(negated(int_b(i)?, avg == 1));
    p.ops.push(reg(RZ));
    if let (true, Some(c)) = (x, cc) {
        p.ops.push(pred(u64::from(c), false));
        p.ops.push(pred(PT, true));
    }
    Ok(carry_out(p, out))
}

/// `ISCADD Rd, Ra, B, s` with `.CC`: SM86 `LEA Rd, Pcc, Ra, B, s`, which
/// is `(Ra << s) + B` with the carry out of the add, as Ryujinx's
/// EmitIscadd computes and flags it. A negated A (bit 49, envydis's and
/// nouveau's `emitISCADD` neg of the first source) or B (bit 48) is LEA's
/// negated operand: `-(Ra << s)` equals `(-Ra) << s` modulo 2^32, and LEA
/// adds `~(Ra << s) + 1`. With a carry write a negated operand stops (the
/// carry of `~x + 1` at `x = 0` is 1, of Ryujinx's `-x + b` 0), as do both
/// bits together: Ryujinx reads them as `.PO`, envydis as two negations.
fn iscadd(i: &Inst, fl: Option<&Flow>) -> Res {
    let avg = f(i, "AvgMode");
    if avg == 3 {
        return Err("ISCADD.PO (Ryujinx) or both operands negated (envydis)");
    }
    let cc_out = f(i, "WriteCC") != 0;
    if avg != 0 && cc_out {
        return Err("ISCADD with a negated operand and a condition code carry");
    }
    if cc_out && let Some(flow) = fl.filter(|w| w.cc_znv) {
        let mut p = with(inst(i, "IADD3"), &[IADD_FLAGS, "ISCADD"]);
        p.ops.extend([
            reg(f(i, "Dest")),
            reg(f(i, "SrcA")),
            int_b(i)?,
            Operand::Hex(u64::from(flow.cc_tests)),
            Operand::Hex(f(i, "Imm5")),
        ]);
        return Ok(p);
    }
    let out = if cc_out { cc_pred(fl)? } else { PT as u8 };
    let mut p = inst(i, "LEA");
    p.ops.push(reg(f(i, "Dest")));
    if out != PT as u8 {
        p.ops.push(pred(u64::from(out), false));
    }
    p.ops.push(reg_m(f(i, "SrcA"), avg == 2, false));
    p.ops.push(negated(int_b(i)?, avg == 1));
    p.ops.push(Operand::Hex(f(i, "Imm5")));
    Ok(carry_out(p, out))
}

/// `XMAD Rd, A, B, C`: the translator's XMAD pseudo-instruction (see
/// `relift_gpu_nv::translate::pseudo`) with its halves, signs, shift,
/// merge and C mode as Ryujinx's XmadR, XmadI, XmadC and XmadRc read them
/// (XmadI's B is Imm16 and its low half, XmadRc's B the register SrcC and
/// C the constant, without PSL and MRG). `.X` and `.CC` stop.
fn xmad(i: &Inst) -> Lowered {
    if f(i, "X") != 0 || f(i, "WriteCC") != 0 {
        return Lowered::Stop("XMAD with a condition code carry");
    }
    let rc = i.enc.src == Src::RegCBuf;
    let (b, c) = match i.enc.src {
        Src::Reg => (reg(f(i, "SrcB")), reg(f(i, "SrcC"))),
        Src::Imm => (Operand::Hex(f(i, "Imm16")), reg(f(i, "SrcC"))),
        Src::CBuf => match cbuf_of(i, false, false) {
            Ok(b) => (b, reg(f(i, "SrcC"))),
            Err(e) => return Lowered::Stop(e),
        },
        Src::RegCBuf => match cbuf_of(i, false, false) {
            Ok(c) => (reg(f(i, "SrcC")), c),
            Err(e) => return Lowered::Stop(e),
        },
        _ => return Lowered::Stop("no SM86 operand form"),
    };
    let mode = match f(i, "XmadCop") {
        0 => "",
        1 => "CLO",
        2 => "CHI",
        3 => "CSFU",
        4 => "CBCC",
        _ => return Lowered::Stop("XMAD with an unknown C mode"),
    };
    let flag = |n: &str, m: &'static str| if f(i, n) != 0 { m } else { "" };
    let (psl, mrg) = if rc {
        ("", "")
    } else {
        (flag("Psl", "PSL"), flag("Mrg", "MRG"))
    };
    let hb = if i.enc.src == Src::Imm {
        ""
    } else {
        flag("HiloB", "H1B")
    };
    let mut p = with(
        inst(i, XMAD),
        &[
            flag("ASigned", "ASIGNED"),
            flag("BSigned", "BSIGNED"),
            flag("HiloA", "H1A"),
            hb,
            psl,
            mrg,
            mode,
        ],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(b);
    p.ops.push(c);
    Lowered::Pseudo(p)
}

/// `LEA Rd, Ra, B, s` and `LEA.HI Rd, Ra, B, Rc, s`: SM86 `LEA` and
/// `LEA.HI` of the same operands, `(Ra << s) + B` and the high word of
/// `(Rc:Ra) << s` plus B, as Ryujinx's EmitLea and EmitLeaHi compute them.
/// Ryujinx does not model `.CC`, `.X` or the predicate destination, so
/// those, and `.NEG` of A, stop.
fn lea(i: &Inst, hi: bool) -> Res {
    if f(i, "WriteCC") != 0 || f(i, "X") != 0 {
        return Err("LEA with a condition code carry");
    }
    if f(i, "NegA") != 0 {
        return Err("LEA with a negated A");
    }
    if f(i, "DestPred") != PT {
        return Err("LEA with a predicate destination");
    }
    let mut p = if hi {
        with(inst(i, "LEA"), &["HI"])
    } else {
        inst(i, "LEA")
    };
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    if hi {
        p.ops.push(reg(f(i, "SrcC")));
    }
    p.ops.push(Operand::Hex(f(i, "ImmU5")));
    Ok(carry_out(p, PT as u8))
}

/// The SM86 size modifier of a Maxwell global access size: U8, S8, U16,
/// S16, B32 (none), B64, B128.
fn ls_size(v: u64) -> Result<&'static str, &'static str> {
    Ok(match v {
        0 => "U8",
        1 => "S8",
        2 => "U16",
        3 => "S16",
        4 => "",
        5 => "64",
        6 => "128",
        _ => return Err("global access of size UB128"),
    })
}

/// Generic addresses use a signed 32-bit displacement, not LDG/STG's 24 bits.
/// The extra predicate after the address/data is not the instruction guard.
fn generic(i: &Inst) -> Res {
    if f(i, "SrcPred") != PT {
        return Err("generic access with a source predicate");
    }
    let load = i.op() == Op::Ld;
    let order = match (load, f(i, "CacheOp")) {
        (true, 3) => "MMIO.GPU",
        (false, 3) => "STRONG.GPU",
        _ => "",
    };
    let wide = f(i, "E") != 0;
    let size = ls_size(f(i, "LsSize"))?;
    let mut p = with(
        inst(i, if load { "LD" } else { "ST" }),
        &[
            relift_gpu_nv::translate::pseudo::MAXWELL_WINDOW,
            if wide { "E" } else { "" },
            size,
            order,
        ],
    );
    let ra = f(i, "SrcA");
    let base = if ra == RZ {
        "RZ".to_string()
    } else if wide {
        format!("R{ra}.64")
    } else {
        format!("R{ra}")
    };
    let offset = i64::from(f(i, "Imm32") as i32);
    let addr = Operand::Sym(match offset {
        0 => format!("[{base}]"),
        o if o < 0 => format!("[{base}-{:#x}]", -o),
        o => format!("[{base}+{o:#x}]"),
    });
    let data = reg(f(i, "Dest"));
    p.ops = if load {
        vec![data, addr]
    } else {
        vec![addr, data]
    };
    Ok(p)
}

/// The SM86 address `[Ra.64+offset]` of a Maxwell global access: a
/// register pair (`.E`) plus Imm24 sign-extended. A 32-bit address (no
/// `.E`) and an RZ base stop.
fn global_addr(i: &Inst) -> Result<Operand, &'static str> {
    if f(i, "E") == 0 {
        return Err("global access through a 32-bit address");
    }
    let ra = f(i, "SrcA");
    if ra == RZ {
        return Err("global access at an absolute address");
    }
    let v = f(i, "Imm24");
    let off = if v & 0x80_0000 != 0 {
        v as i64 - 0x100_0000
    } else {
        v as i64
    };
    let s = match off {
        0 => format!("[R{ra}.64]"),
        o if o < 0 => format!("[R{ra}.64-{:#x}]", -o),
        o => format!("[R{ra}.64+{o:#x}]"),
    };
    Ok(Operand::Sym(s))
}

/// `LDG.E Rd, [Ra+imm]`: SM86 `LDG.E Rd, [Ra.64+imm]` of the same size, a
/// weak load. Ryujinx's EmitLdg loads each word of the size at the address
/// and does not read the cache operation; `.CV` (volatile, fetched again
/// on every load) is an MMIO.GPU load, one device-scope access. Size 7
/// (envydis's `u b128`, Ryujinx's `UB128`) loads the same four words as
/// `B128` (Ryujinx's `GetVectorCount` gives both 4).
fn ldg(i: &Inst) -> Res {
    let size = match f(i, "LsSize") {
        7 => "128",
        s => ls_size(s)?,
    };
    let volatile = if f(i, "CacheOp") == 3 { "MMIO.GPU" } else { "" };
    let mut p = with(inst(i, "LDG"), &["E", size, volatile]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(global_addr(i)?);
    Ok(p)
}

/// `STG.E [Ra+imm], Rd`: SM86 `STG.E [Ra.64+imm], Rd` of the same size, a
/// weak store, as Ryujinx's EmitStg stores the data register's words; the
/// cache operation is not read there either.
fn stg(i: &Inst) -> Res {
    let mut p = with(inst(i, "STG"), &["E", ls_size(f(i, "LsSize"))?]);
    p.ops.push(global_addr(i)?);
    p.ops.push(reg(f(i, "Dest")));
    Ok(p)
}

/// SM86's names of the surface dimensions, by Maxwell's `SuDim` (the same order in both encodings).
const SURF_DIMS: [&str; 6] = ["1D", "1D_BUFFER", "1D_ARRAY", "2D", "2D_ARRAY", "3D"];

fn surface(i: &Inst) -> Res {
    let cas = matches!(i.op(), Op::SuatomCas | Op::SuatomCasB);
    if (matches!(i.op(), Op::Sured | Op::Suatom) && matches!(i.word >> 52, 0xeb4 | 0xea6))
        || (cas && i.word >> 52 == 0xeac)
    {
        return Err("formatted surface atomic without a raw integer type");
    }
    let load = matches!(i.op(), Op::Suld | Op::SuldB | Op::SuldD | Op::SuldDB);
    let store = matches!(i.op(), Op::Sust | Op::SustB | Op::SustD | Op::SustDB);
    let red = matches!(i.op(), Op::Sured | Op::SuredB);
    let name = if load {
        "SULD"
    } else if store {
        "SUST"
    } else if red {
        "SURED"
    } else {
        "SUATOM"
    };
    let dim = f(i, "Dim") as u8;
    let dim_name = SURF_DIMS
        .get(usize::from(dim))
        .ok_or("a surface dimension SM86 does not have")?;
    let formatted = i.get("Rgba").is_some();
    let mut p = with(
        inst(i, name),
        &[if formatted { "P" } else { "D" }, dim_name],
    );
    let ty = f(i, "Size") as u8;
    let atom = f(i, "Op") as u8;
    if f(i, "DestPred2") != 0 || f(i, "DestPred") != 0 {
        return Err("surface access with a sparse result");
    }
    let mut order = None;
    if load || store {
        order = match (store, f(i, "CacheOp")) {
            (_, 0) => None,
            (_, 1) | (true, 3) => Some("STRONG.GPU"),
            _ => Some("MMIO.GPU"),
        };
        if formatted {
            if f(i, "Rgba") != 15 {
                return Err(if store {
                    "SUST.P of fewer than four components"
                } else {
                    "SULD.P of fewer than four components"
                });
            }
        } else {
            if f(i, "Ba") != 0 {
                return Err("byte-addressed surface");
            }
            let size = ["U8", "S8", "U16", "S16", "", "64", "128"]
                .get(ty as usize)
                .ok_or("surface UB128")?;
            if !size.is_empty() {
                p.mods.push(size);
            }
        }
    } else {
        if ty > 1 {
            return Err(if red {
                "SURED of a type other than U32 or S32"
            } else {
                "SUATOM type"
            });
        }
        if f(i, "Ba") != 0 {
            return Err(if red {
                "SURED with .BA"
            } else {
                "SUATOM with .BA"
            });
        }
        p.mods.push(match atom {
            _ if cas && f(i, "SrcB") == RZ - 1 => return Err("SUATOM.CAS pair past R254"),
            _ if cas => "CAS",
            0 => "ADD",
            1 => "MIN",
            2 => "MAX",
            5 => "AND",
            6 => "OR",
            7 => "XOR",
            8 => "EXCH",
            3 | 4 if red => return Err("SURED .INC or .DEC"),
            _ => return Err("unsupported surface atomic operation"),
        });
        if ty == 1 {
            p.mods.push("S32");
        }
    }
    if let Some(o) = order {
        p.mods.push(o);
    }
    surface_clamp(i, &mut p)?;
    let ra = f(i, "SrcA");
    let data = if store || red {
        f(i, "Dest")
    } else {
        f(i, "SrcB")
    };
    let rd = if store || red { RZ } else { f(i, "Dest") };
    if !store && !red {
        p.ops.push(reg(rd));
    }
    p.ops.push(if ra == RZ {
        Operand::Sym("[???255]".to_string())
    } else {
        Operand::Mem {
            base: Some(Box::new(reg(ra))),
            ubase: None,
            offset: 0,
            stride: 0,
        }
    });
    if !load {
        p.ops.push(reg(data));
    }
    let h = f(i, "SrcC");
    let handle = if let Some(tid) = i.get("TidB") {
        p.ops
            .extend([Operand::Hex(u64::from(TEXTURE_BANK)), Operand::Hex(tid)]);
        Handle::Bound {
            bank: TEXTURE_BANK,
            offset: 4 * tid as u32,
        }
    } else {
        if h == RZ {
            return Err("a surface handle in RZ");
        }
        p.ops.push(reg(h));
        Handle::Reg
    };
    p.fields = Fields {
        ra: ra as u8,
        rb: data as u8,
        rc: h as u8,
        rd: rd as u8,
        mask: f(i, "Rgba") as u8,
        tex: Tex {
            handle,
            dim,
            atom,
            ty,
            fault: PT as u8,
            ..Tex::default()
        },
        ..Fields::default()
    };
    Ok(p)
}

/// The SM86 modifier of a surface clamp, after the dimension and type modifiers.
fn surface_clamp(i: &Inst, p: &mut Inst86) -> Result<(), &'static str> {
    match f(i, "Clamp") {
        0 => p.mods.push("IGN"),
        1 => {}
        _ => return Err("surface access with .TRAP"),
    }
    Ok(())
}

/// `BRA` on the condition code test T: SM86 `BRA` to the same instruction under the same guard, with the test's
/// predicate (see `flow::cc_read`) as the branch's own condition: it branches where the guard and the test hold,
/// as Ryujinx's `Bra` branches on `GetCondition`. The test `F` never branches (a `NOP`).
fn bra(i: &Inst, flow_info: Option<&Flow>) -> Res {
    let cond = cc_cond(i)?;
    if f(i, "Ca") != 0 || f(i, "Lmt") != 0 || f(i, "U") != 0 {
        return Err("BRA with .CA, .LMT or .U");
    }
    let t = if i.op() == Op::Bra {
        flow::branch_target(i.at, i.word).ok_or("branch target outside the code")?
    } else {
        flow::absolute(i, flow_info.and_then(|fl| fl.base))?
    };
    if cond == Some(pred(PT, true)) {
        return Ok(inst(i, "NOP"));
    }
    let mut p = inst(i, "BRA");
    if let Some(c) = cond {
        p.ops.push(c);
    }
    p.ops.push(target(t));
    Ok(p)
}

/// `BRX` Ra, offset: SM86 `BRX.MAXWELL` of the same register and offset. The jump goes to the address after the
/// `BRX` plus 8, plus the offset, plus the register, as Maxwell code addresses; the translator takes its cases the
/// way it does for an SM86 `BRX` (the instruction after it and the code nothing else reaches), which the
/// control-flow pass has already walked into, so the cases' own stacks of reconvergence points are known.
fn brx(i: &Inst, flow_info: Option<&Flow>) -> Res {
    let dispatch = flow_info.is_some_and(|w| w.dispatch);
    if !dispatch && flow_info.is_none_or(|w| !w.brx.contains_key(&flow::index(i.at))) {
        return Err("BRX outside the control-flow pass");
    }
    if f(i, "Ca") != 0 || f(i, "Lmt") != 0 || (!dispatch && f(i, "Ccc") != 15) {
        return Err("BRX with .CA, .LMT or a condition code test");
    }
    let mut p = with(
        inst(i, "BRX"),
        &[relift_gpu_nv::translate::pseudo::BRX_MAXWELL],
    );
    p.fields.ra = f(i, "SrcA") as u8;
    p.fields.offset = if i.op() == Op::Jmx {
        let base = flow_info
            .and_then(|fl| fl.base)
            .ok_or("JMX needs a guest code base")?;
        f(i, "Imm32") as i64 - i64::from(base) - i.at as i64 - 8
    } else {
        ((f(i, "Imm24") << 40) as i64) >> 40
    };
    p.ops.push(reg(f(i, "SrcA")));
    if dispatch {
        p.mods.push(relift_gpu_nv::translate::pseudo::MX_DISPATCH);
        p.ops.push(Operand::Hex(i.word));
        p.ops.extend(cc_cond(i)?);
    }
    Ok(p)
}

/// `EXIT`: SM86 `EXIT`, on a condition code test under the test's predicate as its guard (a guard and a test
/// together stop); with `FCSM_TR`, a `NOP`, as the draw never takes it.
fn exit(i: &Inst, fl: Option<&Flow>) -> Res {
    if f(i, "Ccc") == flow::CC_FCSM_TR {
        return Ok(inst(i, "NOP"));
    }
    if f(i, "KeepRefCnt") != 0 {
        return Err("EXIT.KEEPREFCOUNT");
    }
    let cond = cc_cond(i)?;
    if cond == Some(pred(PT, true)) {
        return Ok(inst(i, "NOP"));
    }
    let mut p = inst(i, "EXIT");
    if fl.is_some_and(|w| w.dispatch) {
        p.ops.extend(cond);
        return Ok(p);
    }
    if let (Some(c), Some(_), Some(t)) = (&cond, &p.guard, fl.and_then(|w| w.tail_exit)) {
        // Guard and test both: a branch on the test, under the guard, to the EXIT the lowering adds past the code.
        let mut b = inst(i, "BRA");
        b.ops.push(c.clone());
        b.ops.push(target(t));
        return Ok(b);
    }
    guard_with(p, cond)
}

/// `KIL`: SM86 `KILL`, on a condition code test under the test's predicate as its guard.
fn kil(i: &Inst, fl: Option<&Flow>) -> Res {
    let _ = fl;
    let cond = cc_cond(i)?;
    if cond == Some(pred(PT, true)) {
        return Ok(inst(i, "NOP"));
    }
    guard_with(inst(i, "KILL"), cond)
}

/// A dynamic stack operation carries the guest word for fault reporting,
/// the token kind, and (for pushes) the continuation and next PC.
fn runtime_stack(i: &Inst, fl: &Flow, kind: u64) -> Res {
    if matches!(
        i.op(),
        Op::Sync | Op::Brk | Op::Cont | Op::Ret | Op::Longjmp
    ) {
        let mut p = inst(i, "MXPOP");
        p.ops.extend([Operand::Hex(i.word), Operand::Hex(kind)]);
        p.ops.extend(cc_cond(i)?);
        return Ok(p);
    }
    if i.get("Ca") == Some(1) || i.get("Inc") == Some(0) {
        return Err("control push with .CA or .NOINC");
    }
    let t = if i.op() == Op::Jcal {
        flow::absolute(i, fl.base)?
    } else {
        flow::branch_target(i.at, i.word).ok_or("invalid control push target")?
    };
    let fall = flow::index(i.at) + 1;
    let (ret, next) = if matches!(i.op(), Op::Cal | Op::Jcal) {
        (fall, t)
    } else {
        (t, fall)
    };
    if ret >= fl.reached.len() || next >= fl.reached.len() {
        return Err("control push target outside the code");
    }
    let mut p = inst(i, "MXPUSH");
    p.mods.push(relift_gpu_nv::translate::pseudo::MX_DISPATCH);
    p.ops.extend([
        Operand::Hex(i.word),
        Operand::Hex(flow::offset(ret) | kind),
        Operand::Hex(flow::offset(next)),
    ]);
    Ok(p)
}

/// Provisional: needs SM53 hardware confirmation of both PC bias and
/// register width. Do not reuse SM86 LEPC, which writes two registers
/// and addresses the synthetic instruction stream rather than guest code.
fn lepc(i: &Inst, info: Option<&Flow>) -> Res {
    let base = info
        .and_then(|fl| fl.base)
        .ok_or("LEPC needs a guest code base")?;
    let mut p = inst(i, "MOV");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(Operand::Hex(u64::from(base) + i.at));
    Ok(p)
}

/// The callee edge of a call, paired with its push in `program_in`.
fn call(i: &Inst, f: Option<&Flow>) -> Res {
    let k = flow::index(i.at);
    let f = f.ok_or("call outside the control-flow pass")?;
    let t = f.calls.get(&k).ok_or("call without a callee")?;
    let mut p = inst(i, "BRA");
    p.ops.push(target(*t));
    Ok(p)
}

/// `SSY` and `PBK`: SM86 `BSSY` on the barrier of the push's stack depth,
/// to the same target.
pub(super) fn push(i: &Inst, f: Option<&Flow>) -> Res {
    let k = flow::index(i.at);
    let Some(&(b, t)) = f.and_then(|f| f.pushes.get(&k)) else {
        return Err("push outside the control-flow pass");
    };
    let mut p = inst(i, "BSSY");
    p.ops.push(Operand::Barrier(b));
    if let (true, Some(base)) = (
        f.is_some_and(|f| f.selecting.contains(&k)),
        f.and_then(|f| f.sel_base),
    ) {
        // Some pop more than one push reaches takes this entry: keep where it reconverges in its group's register.
        p.mods.push(relift_gpu_nv::translate::pseudo::BSSY_SELECT);
        p.ops.push(reg(
            u64::from(base) + f.map_or(0, |f| f.push_slot[&k]) as u64
        ));
        p.ops.push(Operand::Hex(flow::offset(t)));
    }
    p.ops.push(target(t));
    Ok(p)
}

/// A selector holds an absolute offset, so cancel the implicit next PC
/// of BRX at the actual jump site (possibly past the guest code).
pub(super) fn selector_jump(site: usize, r: u8) -> Inst86 {
    let mut p = with(
        Inst86::new("BRX"),
        &[relift_gpu_nv::translate::pseudo::BRX_MAXWELL],
    );
    p.fields.ra = r;
    p.fields.offset = -((flow::offset(site) + 8) as i64);
    p.ops.push(reg(u64::from(r)));
    p
}

/// A pop branches directly to its unique target or dispatches through
/// the selector written by the push. BRX itself takes no predicate.
fn pop(i: &Inst, f: Option<&Flow>) -> Res {
    let k = flow::index(i.at);
    let t = if let Some(&site) = f.and_then(|f| f.return_jumps.get(&k)) {
        site
    } else if let Some((depth, _)) = f.and_then(|f| f.selected.get(&k)) {
        // A pop more than one push reaches: jump through the depth's selector, which each of those pushes wrote
        // with its target's address (the cases are exactly their targets, so no other value is ever there).
        let base = f
            .and_then(|f| f.sel_base)
            .ok_or("selected pop without selector registers")?;
        if f.is_some_and(|_| i.guard().is_some_and(|g| g != (7, false))) {
            return Err("guarded pop that more than one push reaches");
        }
        if i.get("Ccc").is_some_and(|c| c != 15) {
            return Err("pop on a condition code test that more than one push reaches");
        }
        return Ok(selector_jump(k, base + *depth as u8));
    } else {
        *f.and_then(|f| f.pops.get(&k))
            .ok_or("pop outside the control-flow pass")?
    };
    let cond = cc_cond(i)?;
    if cond == Some(pred(PT, true)) {
        return Ok(inst(i, "NOP"));
    }
    let mut p = inst(i, "BRA");
    if let Some(c) = cond {
        p.ops.push(c);
    }
    p.ops.push(target(t));
    Ok(p)
}

/// The SM86 names of the rounding modes: none, RM, RP, RZ.
const RND: [&str; 4] = ["", "RM", "RP", "RZ"];

/// The flush and rounding modifiers shared by FMUL, FADD and FFMA:
/// `.FTZ`, then the scale `scale` (FMUL's), the rounding mode and `.SAT`.
/// Maxwell's `.FMZ` stops: the translator does not model it.
fn modes(
    i: &Inst,
    ftz_field: &str,
    scale: &'static str,
) -> Result<[&'static str; 4], &'static str> {
    if f(i, "WriteCC") != 0 {
        return Err("float arithmetic that writes the condition code");
    }
    let ftz = match f(i, ftz_field) {
        0 => "",
        1 => "FTZ",
        _ => return Err("float arithmetic with .FMZ"),
    };
    let sat = if f(i, "Sat") != 0 { "SAT" } else { "" };
    Ok([ftz, scale, RND[f(i, "RoundMode") as usize & 3], sat])
}

/// The SM86 name of Maxwell's `FMUL` scale: none, D2, D4, D8, M8, M4, M2.
fn fmul_scale(s: u64) -> Option<&'static str> {
    ["", "D2", "D4", "D8", "M8", "M4", "M2"]
        .get(s as usize)
        .copied()
}

/// `FMUL`: SM86 `FMUL` with the same rounding, flush, saturation and
/// scale; Maxwell's `.NEG` negates the product, here on the first source.
fn fmul(i: &Inst) -> Res {
    let scale = fmul_scale(f(i, "Scale"));
    let m = modes(i, "Fmz", scale.unwrap_or(""))?;
    if scale.is_none() {
        return Err("FMUL with an invalid scale");
    }
    let b = src_b(i, false, false)?;
    let mut p = with(inst(i, "FMUL"), &m);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, false));
    p.ops.push(b);
    Ok(p)
}

/// `FADD`: SM86 `FADD` with the same modes and operand negation and
/// absolute values.
fn fadd(i: &Inst) -> Res {
    let m = modes(i, "Ftz", "")?;
    let b = src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0)?;
    let mut p = with(inst(i, "FADD"), &m);
    p.ops.push(reg(f(i, "Dest")));
    p.ops
        .push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0));
    p.ops.push(b);
    Ok(p)
}

/// `FFMA`: SM86 `FFMA`, `a * b + c` with the same modes; Maxwell's `.NEG`
/// of the product goes on the first source, `.NEG` of the addend on the
/// third. `FFMA32I` adds its destination; the register-constant form takes
/// the register as `b` and the constant as `c`.
fn ffma(i: &Inst) -> Res {
    let m = modes(i, "Fmz", "")?;
    let neg_c = f(i, "NegC") != 0;
    let (b, c) = if i.enc.src == Src::RegCBuf {
        (reg(f(i, "SrcC")), cbuf_of(i, neg_c, false)?)
    } else {
        let b = src_b(i, false, false)?;
        let c = if i.enc.src == Src::Imm32 {
            f(i, "Dest")
        } else {
            f(i, "SrcC")
        };
        (b, reg_m(c, neg_c, false))
    };
    let mut p = with(inst(i, "FFMA"), &m);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, false));
    p.ops.push(b);
    p.ops.push(c);
    Ok(p)
}

/// The SM86 names of the `MUFU` functions Maxwell shares, by Maxwell's
/// `MufuOp` (the same numbers).
const MUFU: [&str; 9] = ["COS", "SIN", "EX2", "LG2", "RCP", "RSQ", "", "", "SQRT"];

/// `MUFU`: SM86 `MUFU` of the same function with the operand's negation
/// and absolute value; `.SAT`, which SM86 lacks, is the pseudo-instruction
/// `MUFU.SAT`. The 64-bit forms stop.
fn mufu(i: &Inst) -> Lowered {
    let kind = MUFU.get(f(i, "MufuOp") as usize).copied().unwrap_or("");
    if kind.is_empty() {
        return Lowered::Stop("MUFU.RCP64H, MUFU.RSQ64H or an invalid function");
    }
    let mut p = with(inst(i, "MUFU"), &[kind]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops
        .push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0));
    if f(i, "Sat") == 0 {
        return Lowered::Exact(p);
    }
    p.mods.push(MUFU_SAT);
    Lowered::Pseudo(p)
}

/// `RRO`: the pseudo-instruction `RRO.SINCOS` or `RRO.EX2` of the operand
/// with its negation and absolute value.
fn rro(i: &Inst) -> Lowered {
    if !matches!(i.enc.src, Src::Reg | Src::Imm | Src::CBuf) {
        return Lowered::Stop("RRO form");
    }
    let src = match src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0) {
        Ok(s) => s,
        Err(r) => return Lowered::Stop(r),
    };
    let op = if f(i, "RroOp") != 0 {
        RRO_EX2
    } else {
        RRO_SINCOS
    };
    let mut p = with(inst(i, "RRO"), &[op]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(src);
    Lowered::Pseudo(p)
}

/// The `MOV` of `src` to `Dest` with the full lane mask, the only mask
/// that lowers.
fn mov(i: &Inst, name: &'static str, src: impl FnOnce() -> Result<Operand, &'static str>) -> Res {
    if f(i, "QuadMask") != 0xf {
        return Err(name);
    }
    let mut p = inst(i, "MOV");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(src()?);
    Ok(p)
}

fn integer_product(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0
        || f(i, "X") != 0
        || f(i, "Sat") != 0
        || f(i, "Hilo") != 0
        || f(i, "AvgMode") != 0
    {
        return Err("integer multiply with flags, carry, saturation, high product or negation");
    }
    let (b, c) = match (i.op(), i.enc.src) {
        (Op::Imul, _) => (int_b(i)?, reg(RZ)),
        (_, Src::Imm32) => (int_b(i)?, reg(f(i, "Dest"))),
        (_, Src::RegCBuf) => (reg(f(i, "SrcC")), cbuf_of(i, false, false)?),
        _ => (int_b(i)?, reg(f(i, "SrcC"))),
    };
    let mut p = with(inst(i, "IMAD"), &["U32"]);
    p.ops.extend([reg(f(i, "Dest")), reg(f(i, "SrcA")), b, c]);
    Ok(p)
}

fn funnel_shift(i: &Inst) -> Res {
    let left = i.op() == Op::ShfL;
    let mode = f(i, "XModeShf");
    if mode >= 2 || f(i, "WriteCC") != 0 || (left && mode != 0) {
        return Err("SHF with carry, condition codes or reserved left .HI");
    }
    let width = match f(i, "MaxShift") {
        0 => "U32",
        2 => "U64",
        3 => "S64",
        _ => return Err("reserved SHF width"),
    };
    let count = if i.enc.src == Src::Imm {
        Operand::Hex(f(i, "Imm6"))
    } else {
        reg(f(i, "SrcB"))
    };
    let mut p = with(
        inst(i, "SHF"),
        &[
            if left { "L" } else { "R" },
            width,
            if f(i, "M") != 0 { "W" } else { "" },
            if left || mode == 1 { "HI" } else { "" },
        ],
    );
    p.ops.extend([
        reg(f(i, "Dest")),
        reg(f(i, "SrcA")),
        count,
        reg(f(i, "SrcC")),
    ]);
    Ok(p)
}

fn byte_permute(i: &Inst) -> Res {
    let mode = match f(i, "PMode") {
        0 => "",
        1 => "F4E",
        2 => "B4E",
        3 => "RC8",
        4 => "ECL",
        5 => "ECR",
        6 => "RC16",
        _ => return Err("reserved PRMT mode"),
    };
    let (selector, high) = if i.enc.src == Src::RegCBuf {
        (reg(f(i, "SrcC")), cbuf_of(i, false, false)?)
    } else {
        (int_b(i)?, reg(f(i, "SrcC")))
    };
    let mut p = with(inst(i, "PRMT"), &[mode]);
    p.ops
        .extend([reg(f(i, "Dest")), reg(f(i, "SrcA")), selector, high]);
    Ok(p)
}

fn double_arithmetic(i: &Inst) -> Res {
    let mut p = with(inst(i, i.op().name()), &modes(i, "Ftz", "")?);
    let a = reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0);
    p.ops.extend([reg(f(i, "Dest")), a]);
    let neg_c = f(i, "NegC") != 0;
    if i.enc.src == Src::RegCBuf {
        p.ops.extend([reg(f(i, "SrcC")), cbuf_of(i, neg_c, false)?]);
    } else {
        p.ops.push(double_b(i)?);
        if i.op() == Op::Dfma {
            p.ops.push(reg_m(f(i, "SrcC"), neg_c, false));
        }
    }
    Ok(p)
}

fn double_b(i: &Inst) -> Result<Operand, &'static str> {
    let neg = f(i, "NegB") != 0;
    let abs = f(i, "AbsB") != 0;
    if i.enc.src != Src::Imm {
        return src_b(i, neg, abs);
    }
    let bits = (f(i, "Imm20") as u32) << 12;
    let mut value = bits;
    if bits & 0x7fff_ffff <= 0x7ff0_0000 {
        if abs {
            value &= 0x7fff_ffff;
        }
        if neg {
            value ^= 0x8000_0000;
        }
    }
    Ok(Operand::F64Hi(value))
}

fn double_minmax(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("DMNMX with condition codes");
    }
    let mut p = inst(i, "DMNMX");
    let a = reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0);
    p.ops
        .extend([reg(f(i, "Dest")), a, double_b(i)?, src_pred(i)]);
    Ok(p)
}

fn double_predicates(i: &Inst) -> Res {
    let cmp = FCMP[f(i, "FComp") as usize];
    if matches!(cmp, "F" | "T") {
        return Err("DSETP constant comparison");
    }
    let bop = BOOL
        .get(f(i, "Bop") as usize)
        .ok_or("DSETP boolean operation")?;
    if f(i, "WriteCC") != 0 {
        return Err("DSET with condition codes");
    }
    let mut p = with(inst(i, i.op().name()), &[cmp, bop]);
    if i.op() == Op::Dset {
        if f(i, "BVal") != 0 {
            p.mods.push("BF");
        }
        p.ops.push(reg(f(i, "Dest")));
    } else {
        p.ops.extend([
            pred(f(i, "DestPred"), false),
            pred(f(i, "DestPredInv"), false),
        ]);
    }
    p.ops.extend([
        reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0),
        double_b(i)?,
        src_pred(i),
    ]);
    Ok(p)
}

/// Tag the scalar explicitly: an unmarked SM86 cbuf operand contains two halves.
fn half_constant(i: &Inst, neg: bool, abs: bool) -> Result<Operand, &'static str> {
    let mut constant = cbuf_of(i, neg, abs)?;
    if let Operand::CBuf { mods, .. } = &mut constant {
        mods.swz = relift_gpu_nv::Swz::F32;
    }
    Ok(constant)
}

fn mixed_reg(n: u64, neg: bool, abs: bool, swz: u64) -> Result<Operand, &'static str> {
    if swz == 1 {
        return Ok(Operand::Reg(
            n as u8,
            RegMods {
                neg,
                abs,
                swz: relift_gpu_nv::Swz::F32,
                ..RegMods::default()
            },
        ));
    }
    hreg(n, neg, abs, swz)
}

/// In both constant forms nvdisasm puts the field named NegA on the
/// second factor. SrcC and its swizzle move together to B in the RC form.
fn mixed_product(i: &Inst) -> Res {
    let flush = match f(i, "Fmz") {
        0 => "",
        1 => "FTZ",
        2 => "FMZ",
        _ => return Err("reserved half flush mode"),
    };
    let format = ["", "F32", HADD2_MRG_H0, HADD2_MRG_H1][f(i, "OFmt") as usize];
    let sat = if f(i, "Sat") != 0 { "SAT" } else { "" };
    let mut p = with(inst(i, i.op().name()), &[HALF_CBUF_F32, format, flush, sat]);
    let a = mixed_reg(f(i, "SrcA"), false, f(i, "AbsA") != 0, f(i, "ASwizzle"))?;
    p.ops.extend([reg(f(i, "Dest")), a]);
    let neg_b = f(i, "NegA") != 0;
    let neg_c = f(i, "NegC") != 0;
    let other = |neg| mixed_reg(f(i, "SrcC"), neg, false, f(i, "CSwizzle"));
    if i.enc.src == Src::RegCBuf {
        p.ops
            .extend([other(neg_b)?, half_constant(i, neg_c, false)?]);
    } else {
        p.ops.push(half_constant(i, neg_b, f(i, "AbsB") != 0)?);
        if i.op() == Op::Hfma2 {
            p.ops.push(other(neg_c)?);
        }
    }
    Ok(p)
}

/// A half lowering: the mixed form is a pseudo-instruction, the rest SM86 forms.
fn half_form(r: Res) -> Lowered {
    match r {
        Err(e) => Lowered::Stop(e),
        Ok(p)
            if [HALF_CBUF_F32, HALF_FMZ, HADD2_MRG_H0, HADD2_MRG_H1]
                .iter()
                .any(|m| p.has(m)) =>
        {
            Lowered::Pseudo(p)
        }
        Ok(p) => Lowered::Exact(p),
    }
}

/// The source of a half instruction: read as one binary32 in the mixed form, else as two halves.
fn half_src(wide: bool) -> fn(u64, bool, bool, u64) -> Result<Operand, &'static str> {
    if wide { mixed_reg } else { hreg }
}

/// `HMUL2` and `HFMA2` with a register or immediate second source. A source swizzle of F32 makes it the mixed form
/// (see `mixed_product`) with the same operands.
fn half_product(i: &Inst) -> Lowered {
    half_form(half_product_inst(i))
}

fn half_product_inst(i: &Inst) -> Res {
    let fused = i.op() == Op::Hfma2;
    let full = i.enc.src == Src::Imm32;
    let (swz, neg_c, fmz) = if fused && full {
        (
            (i.word >> 53) & 3,
            (i.word >> 52) & 1 != 0,
            (i.word >> 55) & 3,
        )
    } else {
        (f(i, "ASwizzle"), f(i, "NegC") != 0, f(i, "Fmz"))
    };
    let flush = match fmz {
        0 => "",
        1 => "FTZ",
        2 => HALF_FMZ,
        _ => return Err("reserved half flush mode"),
    };
    let ofmt = f(i, "OFmt") as usize & 3;
    let format = ["", "F32", HADD2_MRG_H0, HADD2_MRG_H1][ofmt];
    let sat = if f(i, "Sat") != 0 { "SAT" } else { "" };
    let wide = [swz, f(i, "BSwizzle"), f(i, "CSwizzle")].contains(&1) || (fused && ofmt == 1);
    if wide {
        let mut p = with(inst(i, i.op().name()), &[HALF_CBUF_F32, format, flush, sat]);
        let a = mixed_reg(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0, swz)?;
        let b = match i.enc.src {
            Src::Reg => mixed_reg(f(i, "SrcB"), false, f(i, "AbsB") != 0, f(i, "BSwizzle"))?,
            Src::Imm => himm(i),
            _ => Operand::F16x2((i.word >> 36) as u16, (i.word >> 20) as u16),
        };
        p.ops.extend([reg(f(i, "Dest")), a, b]);
        if fused {
            let c = if full { f(i, "Dest") } else { f(i, "SrcC") };
            p.ops.push(mixed_reg(c, neg_c, false, f(i, "CSwizzle"))?);
        }
        return Ok(p);
    }
    let mut p = with(inst(i, i.op().name()), &[flush, sat, format]);
    let a = hreg(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0, swz)?;
    let b = match i.enc.src {
        Src::Reg => hreg(f(i, "SrcB"), false, f(i, "AbsB") != 0, f(i, "BSwizzle"))?,
        Src::Imm => himm(i),
        Src::Imm32 => Operand::F16x2((i.word >> 36) as u16, (i.word >> 20) as u16),
        _ => return Err("half product with a broadcast binary32 constant"),
    };
    p.ops.extend([reg(f(i, "Dest")), a, b]);
    if fused {
        let c = if full { f(i, "Dest") } else { f(i, "SrcC") };
        p.ops.push(hreg(c, neg_c, false, f(i, "CSwizzle"))?);
    }
    Ok(p)
}

fn half_compare(i: &Inst) -> Res {
    let wide = i.enc.src == Src::CBuf || [f(i, "ASwizzle"), f(i, "BSwizzle")].contains(&1);
    let b = match i.enc.src {
        Src::Reg => half_src(wide)(
            f(i, "SrcB"),
            f(i, "NegB") != 0,
            f(i, "AbsB") != 0,
            f(i, "BSwizzle"),
        )?,
        Src::Imm => himm(i),
        Src::CBuf => half_constant(i, f(i, "NegB") != 0, false)?,
        _ => return Err("invalid HSET2 source"),
    };
    let bop = BOOL
        .get(f(i, "Bop") as usize)
        .ok_or("HSET2 boolean operation")?;
    let mut p = with(
        inst(i, "HSET2"),
        &[
            FCMP[f(i, "Cmp") as usize],
            if f(i, "Ftz") != 0 { "FTZ" } else { "" },
            if f(i, "Bval") != 0 { "BF" } else { "" },
            bop,
        ],
    );
    if wide {
        p.mods.push(HALF_CBUF_F32);
    }
    let a = half_src(wide)(
        f(i, "SrcA"),
        f(i, "NegA") != 0,
        f(i, "AbsA") != 0,
        f(i, "ASwizzle"),
    )?;
    p.ops.extend([reg(f(i, "Dest")), a, b, src_pred(i)]);
    Ok(p)
}

fn geometry_io(i: &Inst, fl: Option<&Flow>) -> Res {
    let d = reg(f(i, "Dest"));
    let ra = f(i, "SrcA");
    let a = reg(ra);
    match i.op() {
        Op::Al2p => {
            if flow::undefined_predicate(i).is_some()
                && !fl.is_some_and(|w| w.dead_preds.contains(&flow::index(i.at)))
            {
                return Err("AL2P whose destination predicate the program may read");
            }
            let mut p = inst(i, "IADD3");
            let off = sext(f(i, "Imm11"), 11) as u32;
            p.ops.extend([d, a, Operand::Hex(u64::from(off)), reg(RZ)]);
            Ok(p)
        }
        Op::Isberd => {
            if f(i, "AlSize") | f(i, "IBase") | f(i, "O") | f(i, "P") != 0 {
                return Err("ISBERD other than map access");
            }
            let mut p = inst(i, "ISBERD");
            p.ops.extend([
                d,
                Operand::Mem {
                    base: Some(Box::new(a)),
                    ubase: None,
                    offset: 0,
                    stride: 0,
                },
            ]);
            p.fields.ra = ra as u8;
            p.fields.rd = f(i, "Dest") as u8;
            Ok(p)
        }
        _ => {
            let modifier = match f(i, "OutType") {
                1 => "EMIT",
                2 => "CUT",
                3 => "EMIT_THEN_CUT",
                _ => return Err("reserved OUT operation"),
            };
            let stream = match i.enc.src {
                Src::Reg | Src::CBuf => int_b(i)?,
                Src::Imm if f(i, "Imm20") < 4 => int_b(i)?,
                _ => return Err("OUT geometry stream outside 0..3"),
            };
            let mut p = with(inst(i, "OUT"), &[modifier]);
            p.ops.extend([d, a, stream]);
            Ok(p)
        }
    }
}

fn pixel_input(i: &Inst) -> Res {
    let mode = match f(i, "PixMode") {
        0 => "MSCOUNT",
        1 => "COVMASK",
        2 => "COVERED",
        3 => "OFFSET",
        4 => "CENTROID_OFFSET",
        5 => "MY_INDEX",
        _ => return Err("reserved PIXLD mode"),
    };
    let mut p = with(inst(i, "PIXLD"), &[mode]);
    p.ops.extend([
        reg(f(i, "Dest")),
        pred(f(i, "DestPred"), false),
        reg(f(i, "SrcA")),
        Operand::Int(f(i, "Imm8") as i8 as i64),
    ]);
    Ok(p)
}

fn imadsp(i: &Inst) -> Res {
    if f(i, "ASelect") != 0 || f(i, "CSelect") != 0 || f(i, "BSelect") & 1 != 0 {
        return Err("IMADSP outside U32 by U24 or U16H0 plus U32");
    }
    let mut p = integer_product(i)?;
    p.mnemonic = "IMADSP";
    p.mods.clear();
    p.mods
        .push(if f(i, "BSelect") == 2 { "U16H0" } else { "U24" });
    Ok(p)
}

fn video_word(i: &Inst) -> Res {
    if i.op() == Op::Vmad
        && (f(i, "BVideo") == 0
            || f(i, "ASelect") != 6
            || f(i, "BSelect") != 6
            || f(i, "Sat") != 0
            || f(i, "AvgMode") != 0
            || f(i, "VideoScale") != 0)
    {
        return vmad(i);
    }
    if f(i, "BVideo") == 0
        || f(i, "ASelect") != 6
        || f(i, "BSelect") != 6
        || f(i, "WriteCC") != 0
        || f(i, "Sat") != 0
        || f(i, "AvgMode") != 0
        || f(i, "VideoScale") != 0
        || f(i, "DFormat") != 0
        || (i.op() != Op::Vmad && f(i, "VideoOp") != 4)
    {
        return Err("video operation outside plain U32 register accumulation");
    }
    let mut p = inst(i, i.op().name());
    if i.op() == Op::Vset {
        p.mods.push(ICMP[f(i, "VComp") as usize]);
    }
    if f(i, "Mv") != 0 {
        p.mods.push("W");
    }
    p.ops.extend([
        reg(f(i, "Dest")),
        reg(f(i, "SrcA")),
        reg(f(i, "SrcB")),
        reg(f(i, "SrcC")),
    ]);
    Ok(p)
}

fn video_sad(i: &Inst) -> Res {
    if f(i, "Asel4") != 4
        || f(i, "Bsel4") != 4
        || f(i, "LaneMask4") != 15
        || f(i, "VRed") != 1
        || f(i, "WriteCC") | f(i, "Sat") | f(i, "SrcAFmt") | f(i, "SrcBFmt") | f(i, "DFormat") != 0
    {
        return Err("VABSDIFF4 outside unsigned identity reduction");
    }
    let mut p = inst(i, "VABSDIFF4");
    p.ops.extend([
        reg(f(i, "Dest")),
        reg(f(i, "SrcA")),
        reg(f(i, "SrcB")),
        reg(f(i, "SrcC")),
    ]);
    Ok(p)
}

/// The B operand of a video instruction and its select: the register `SrcB` with `BSelect` (BVideo), else
/// `Imm16` as the word select, sign-extended and signed where `BSelect` is signed (Ryujinx's Vmad, Vmnmx and
/// Vsetp; envydis's `U16_20` and `S16_20` by bit 49).
fn video_b(i: &Inst) -> (Operand, u64) {
    let bsel = f(i, "BSelect");
    if f(i, "BVideo") != 0 {
        return (reg(f(i, "SrcB")), bsel);
    }
    let v = f(i, "Imm16");
    let b = if bsel & 8 != 0 {
        (sext(v, 16) as u64) & 0xffff_ffff
    } else {
        v
    };
    (Operand::Hex(b), 6 | (bsel & 8))
}

/// `VMAD Rd, A, B, C` other than the plain word accumulation: the pseudo-instruction `VMAD.SEL Rd, A, B, C, asel,
/// bsel, mode` (see `relift_gpu_nv::translate::pseudo::VIDEO_SEL`), Ryujinx's Vmad: the selected and extended
/// parts of A and B (B the register or Imm16, see [`video_b`]) multiplied to 64 bits by their signs, negated by
/// AvgMode, C added (negated by AvgMode), one added for `.PO`, shifted right by 7 or 15 and saturated. `mode` is
/// AvgMode, VideoScale at bit 2, Sat at bit 4 and at bit 5 whether the shift and saturation are signed: Ryujinx's
/// `resSigned`, a select of the signed word (B's select field as encoded, which with an immediate B is bit 46 and
/// immediate bits 8 to 10) or a negation. Envydis reads the same selects, signs, shifts, `.SAT` and `.CC`. `.CC`
/// (no source defines its flags: Ryujinx leaves them unset) and the fourth scale (envydis decodes none) stop.
fn vmad(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("VMAD with the condition code");
    }
    if f(i, "VideoScale") == 3 {
        return Err("VMAD with the reserved scale");
    }
    let (asel, (b, bsel)) = (f(i, "ASelect"), video_b(i));
    if asel & 7 == 7 || bsel & 7 == 7 {
        return Err("VMAD with an invalid select");
    }
    let avg = f(i, "AvgMode");
    let signed = asel == 14 || f(i, "BSelect") == 14 || avg == 1 || avg == 2;
    let mode = avg
        | (f(i, "VideoScale") << 2)
        | (u64::from(f(i, "Sat") != 0) << 4)
        | (u64::from(signed) << 5);
    let mut p = with(inst(i, "VMAD"), &[VIDEO_SEL]);
    p.ops.extend([
        reg(f(i, "Dest")),
        reg(f(i, "SrcA")),
        b,
        reg(f(i, "SrcC")),
        Operand::Hex(asel),
        Operand::Hex(bsel),
        Operand::Hex(mode),
    ]);
    Ok(p)
}

/// `VSETP` of selected parts: the pseudo-instruction `VSETP.cmp.bop Pd, Pq, A, B, Pc, asel, bsel` (see
/// `relift_gpu_nv::translate::pseudo::VSETP`), Ryujinx's Vsetp (B the register or Imm16, see [`video_b`]). A signed
/// and an unsigned operand where one is a word compare at 33 bits as PTX's scalar video instructions extend their
/// operands (Ryujinx gives false there, its own TODO).
fn vsetp(i: &Inst) -> Res {
    let (asel, (b, bsel)) = (f(i, "ASelect"), video_b(i));
    if asel & 7 == 7 || bsel & 7 == 7 {
        return Err("VSETP with an invalid select");
    }
    let bop = BOOL
        .get(f(i, "BoolOp") as usize)
        .ok_or("VSETP boolean operation")?;
    let mut p = with(inst(i, VSETP), &[ICMP[f(i, "VComp") as usize], bop]);
    p.ops.extend([
        pred(f(i, "DestPred"), false),
        pred(f(i, "DestPredInv"), false),
        reg(f(i, "SrcA")),
        b,
        src_pred(i),
        Operand::Hex(asel),
        Operand::Hex(bsel),
    ]);
    Ok(p)
}

fn video_predicate(i: &Inst) -> Res {
    let a = f(i, "ASelect");
    if f(i, "BVideo") == 0 || a != f(i, "BSelect") || a & 7 != 6 {
        return vsetp(i);
    }
    let bop = BOOL
        .get(f(i, "BoolOp") as usize)
        .ok_or("VSETP boolean operation")?;
    let mut p = with(
        inst(i, "ISETP"),
        &[
            ICMP[f(i, "VComp") as usize],
            if a == 6 { "U32" } else { "" },
            bop,
        ],
    );
    p.ops.extend([
        pred(f(i, "DestPred"), false),
        pred(f(i, "DestPredInv"), false),
        reg(f(i, "SrcA")),
        reg(f(i, "SrcB")),
        src_pred(i),
    ]);
    Ok(p)
}

fn txd(i: &Inst) -> Res {
    if f(i, "Lc") != 0 || f(i, "DestPred") != PT {
        return Err("TXD with .LC or a sparse predicate");
    }
    let Some(dim @ (0 | 1 | 4 | 5)) = tex_dim(f(i, "Dim")) else {
        return Err("TXD dimension other than 1D or 2D or their arrays");
    };
    let rd = f(i, "Dest");
    let rd2 = rd2_of(rd).ok_or("TXD writing past R254")?;
    let aoffi = f(i, "Toff") != 0;
    tex_inst(
        i,
        TexInst {
            name: "TXD",
            scr: false,
            bindless: i.op() == Op::TxdB,
            mods: &[if aoffi { "AOFFI" } else { "" }],
            rd,
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((dim, &DIMS)),
            mask: f(i, "WMask") as u8,
            tex: Tex {
                aoffi,
                ..Tex::default()
            },
        },
    )
}

/// `MOV32I Rd, imm`: SM86 `MOV Rd, imm`.
fn mov32i(i: &Inst) -> Res {
    mov(i, "MOV32I with a lane mask other than 0xf", || {
        Ok(Operand::Hex(f(i, "Imm32")))
    })
}

/// `MOV Rd, c[bank][offset]`: SM86 `MOV Rd, c[bank][offset]`, the offset
/// in bytes (Maxwell holds it in words).
fn mov_c(i: &Inst) -> Res {
    mov(i, "MOV with a lane mask other than 0xf", || {
        cbuf_of(i, false, false)
    })
}

/// `MOV Rd, Rs`: SM86 `MOV Rd, Rs`.
fn mov_r(i: &Inst) -> Res {
    mov(i, "MOV with a lane mask other than 0xf", || {
        Ok(reg(f(i, "SrcA")))
    })
}

/// The source predicate of `i`.
fn src_pred(i: &Inst) -> Operand {
    pred(f(i, "SrcPred"), f(i, "SrcPredInv") != 0)
}

fn fchk(i: &Inst) -> Res {
    if f(i, "ChkModeF") != 0 {
        return Err("reserved FCHK mode");
    }
    let mut p = with(inst(i, "FCHK"), &["DIVIDE"]);
    p.ops.extend([
        pred(f(i, "DestPred"), false),
        reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0),
        src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0)?,
    ]);
    Ok(p)
}

/// `FMNMX`: SM86 `FMNMX` with the same operands, their negation and
/// absolute values, `.FTZ` and the predicate that picks the minimum.
fn fmnmx(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("FMNMX that writes the condition code");
    }
    let b = src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0)?;
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let mut p = with(inst(i, "FMNMX"), &[ftz]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops
        .push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0));
    p.ops.push(b);
    p.ops.push(src_pred(i));
    Ok(p)
}

/// The SM86 names of the float comparisons, by Maxwell's `FComp` (the
/// same numbers).
const FCMP: [&str; 16] = [
    "F", "LT", "EQ", "LE", "GT", "NE", "GE", "NUM", "NAN", "LTU", "EQU", "LEU", "GTU", "NEU",
    "GEU", "T",
];

/// The SM86 names of the boolean operations: AND, OR, XOR.
const BOOL: [&str; 3] = ["AND", "OR", "XOR"];

/// `FSETP`: SM86 `FSETP` with the same comparison, `.FTZ`, boolean
/// operation, both destinations and operand modifiers. Maxwell's bit 47 is
/// `.FTZ` (envydis); Ryujinx's form also names it the condition code bit,
/// which FSETP does not write.
fn fsetp(i: &Inst) -> Res {
    let Some(bop) = BOOL.get(f(i, "Bop") as usize) else {
        return Err("FSETP with an invalid boolean operation");
    };
    let b = src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0)?;
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let mut p = with(
        inst(i, "FSETP"),
        &[FCMP[f(i, "FComp") as usize & 15], ftz, bop],
    );
    p.ops.push(pred(f(i, "DestPred"), false));
    p.ops.push(pred(f(i, "DestPredInv"), false));
    p.ops
        .push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0));
    p.ops.push(b);
    p.ops.push(src_pred(i));
    Ok(p)
}

/// The SM86 name of an integer type, by signedness and size (8, 16, 32
/// bits); a signed 32-bit integer has none.
fn ity(signed: bool, size: u64) -> &'static str {
    match (signed, size) {
        (false, 0) => "U8",
        (true, 0) => "S8",
        (false, 1) => "U16",
        (true, 1) => "S16",
        (false, _) => "U32",
        (true, _) => "",
    }
}

/// `I2F`: SM86 `I2F` to F32 with the same source size, signedness, byte
/// or half selection and rounding mode. Maxwell's integer `.ABS` and
/// `.NEG` of the source have no SM86 form: the pseudo-instruction
/// `I2F.IABS` or `I2F.INEG`.
fn i2f(i: &Inst) -> Lowered {
    if f(i, "WriteCC") != 0 {
        return Lowered::Stop("I2F that writes the condition code");
    }
    if f(i, "DstFmt") != 2 {
        return Lowered::Stop("I2F to F16 or F64");
    }
    let src = f(i, "ISrcFmt");
    let (size, signed) = (src & 3, src >> 2 != 0);
    if size == 3 {
        return Lowered::Stop("I2F from a 64-bit integer");
    }
    let sel = match (size, f(i, "ByteSel")) {
        (_, 0) => None,
        (0, s) => Some(relift_gpu_nv::Swz::B(s as u8)),
        (1, 2) => Some(relift_gpu_nv::Swz::H(1)),
        _ => return Lowered::Stop("I2F with a byte selection its source size does not have"),
    };
    let (neg, abs) = (f(i, "NegB") != 0, f(i, "AbsB") != 0);
    if (neg || abs) && size != 2 {
        return Lowered::Stop("I2F of an 8 or 16-bit integer with .ABS or .NEG");
    }
    let b = match i.enc.src {
        Src::Reg => reg(f(i, "SrcB")),
        Src::Imm => {
            let v = f(i, "Imm20");
            let v = if v & 0x8_0000 != 0 {
                v | 0xfff0_0000
            } else {
                v
            };
            Operand::Int(i64::from(v as u32 as i32))
        }
        Src::CBuf => match cbuf_of(i, false, false) {
            Ok(c) => c,
            Err(r) => return Lowered::Stop(r),
        },
        _ => return Lowered::Stop("no SM86 operand form"),
    };
    if (neg || abs) && i.enc.src != Src::Reg {
        return Lowered::Stop("I2F of a constant with .ABS or .NEG");
    }
    let b = match (b, sel) {
        (Operand::Reg(n, mut m), Some(s)) => {
            m.swz = s;
            Operand::Reg(n, m)
        }
        (
            Operand::CBuf {
                bank,
                index,
                offset,
                mut mods,
                space,
            },
            Some(s),
        ) => {
            mods.swz = s;
            Operand::CBuf {
                bank,
                index,
                offset,
                mods,
                space,
            }
        }
        (b, _) => b,
    };
    let mut p = with(
        inst(i, "I2F"),
        &[ity(signed, size), RND[f(i, "RoundMode") as usize & 3]],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(b);
    if !neg && !abs {
        return Lowered::Exact(p);
    }
    if abs {
        p.mods.push(I2F_IABS);
    }
    if neg {
        p.mods.push(I2F_INEG);
    }
    Lowered::Pseudo(p)
}

/// The SM86 names of the integer roundings of `F2I` and `FRND`: none,
/// FLOOR, CEIL, TRUNC.
const IRND: [&str; 4] = ["", "FLOOR", "CEIL", "TRUNC"];

/// The float source of a conversion: `src_b` with the operand's negation
/// and absolute value.
fn cvt_src(i: &Inst) -> Result<Operand, &'static str> {
    src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0)
}

/// `F2I`: SM86 `F2I.NTZ` from F32 with the same destination size and
/// signedness, rounding, `.FTZ` and the operand's negation and absolute
/// value. `.NTZ` makes a NaN zero, as Maxwell's F2I gives it (inferred,
/// s2-console-questions).
fn f2i(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("F2I that writes the condition code");
    }
    let src = f(i, "SrcFmt");
    if f(i, "Sh") != 0 && src != 1 {
        return Err("F2I.SH from a format other than F16");
    }
    let (half, wide) = match src {
        1 => (true, false),
        2 => (false, false),
        3 => (false, true),
        _ => return Err("F2I of a reserved format"),
    };
    let dst = f(i, "IDstFmt");
    let ty = match (dst >> 2 != 0, dst & 3) {
        (false, 3) => "U64",
        (true, 3) => "S64",
        (s, n) => ity(s, n),
    };
    let b = match src {
        1 => half_cvt_src(i)?,
        3 => double_cvt_src(i)?,
        _ => cvt_src(i)?,
    };
    let ftz = f(i, "Ftz") != 0 && !half && !wide;
    let mut p = with(
        inst(i, "F2I"),
        &[
            if ftz { "FTZ" } else { "" },
            ty,
            if half {
                "F16"
            } else if wide {
                "F64"
            } else {
                ""
            },
            IRND[f(i, "RoundMode") as usize & 3],
            "NTZ",
            if half && f(i, "Ftz") != 0 {
                HALF_IN_FTZ
            } else {
                ""
            },
        ],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(b);
    Ok(p)
}

/// The half source of a conversion: the low half of the register, constant or immediate word, or its high half
/// with `.SH`, with the operand's negation and absolute value (Ryujinx's UnpackReg, UnpackCbuf and UnpackImm; the
/// immediate word is Imm20 shifted left 12, its half folded here with the modifiers on the half).
fn half_cvt_src(i: &Inst) -> Result<Operand, &'static str> {
    let (neg, abs) = (f(i, "NegB") != 0, f(i, "AbsB") != 0);
    let sel = f(i, "Sh") as u8;
    match i.enc.src {
        Src::Imm => {
            let w = f(i, "Imm20") << 12;
            let mut h = if sel != 0 { w >> 16 } else { w } & 0xffff;
            if abs {
                h &= 0x7fff;
            }
            if neg {
                h ^= 0x8000;
            }
            Ok(Operand::Hex(h))
        }
        Src::CBuf => {
            let mut c = cbuf_of(i, neg, abs)?;
            if let Operand::CBuf { mods, .. } = &mut c {
                mods.swz = relift_gpu_nv::Swz::H(sel);
            }
            Ok(c)
        }
        _ => Ok(Operand::Reg(
            f(i, "SrcB") as u8,
            RegMods {
                neg,
                abs,
                swz: relift_gpu_nv::Swz::H(sel),
                ..RegMods::default()
            },
        )),
    }
}

/// The binary64 source of a conversion: the register pair, the constant pair or the immediate's top 20 bits
/// (Ryujinx's GetSrcImm with isFP64), with the operand's negation and absolute value.
fn double_cvt_src(i: &Inst) -> Result<Operand, &'static str> {
    double_b(i)
}

/// `F2F` between formats (DstFmt and SrcFmt 1 F16, 2 F32, 3 F64), as Ryujinx's `EmitF2F` converts: an integer
/// rounding of F16 to F16 is SM86 `FRND.F16`, a plain F16 to F16 the pseudo-instruction `F2F.F16.F16` (the half
/// with its sign modifiers, a NaN canonical, the high half zero as `WriteFP` packs it), F16 and F32, F32 and F64
/// without `.FTZ` SM86 `F2F` with the float rounding. Every other combination (`.SAT`, F16 with F64, an integer
/// rounding between formats or from F64 to F64, `.FTZ` with F64, F32 to F32 without an integer rounding) is the
/// pseudo-instruction `MXF2F` (see `relift_gpu_nv::translate::pseudo::MXF2F`).
fn f2f_formats(i: &Inst) -> Lowered {
    match f2f_formats_inst(i) {
        Err(e) => Lowered::Stop(e),
        Ok(p) if p.mnemonic == MXF2F || (p.mnemonic == "F2F" && p.has("F16") && !p.has("F32")) => {
            Lowered::Pseudo(p)
        }
        Ok(p) => Lowered::Exact(p),
    }
}

fn f2f_formats_inst(i: &Inst) -> Res {
    let (src, dst) = (f(i, "SrcFmt"), f(i, "DstFmt"));
    let mode = f(i, "RoundMode");
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let sat = f(i, "Sat") != 0;
    const FTY: [&str; 4] = ["", "F16", "F32", "F64"];
    if src == 0 || dst == 0 {
        return Err("F2F of a reserved format");
    }
    if f(i, "Sh") != 0 && src != 1 {
        return Err("F2F.SH from a format other than F16");
    }
    let b = match src {
        1 => half_cvt_src(i)?,
        3 => double_cvt_src(i)?,
        _ => cvt_src(i)?,
    };
    let exact_cvt = !sat
        && mode < 4
        && src != dst
        && !(src == 1 && dst == 3)
        && !(src == 3 && dst == 1)
        && ((src != 3 && dst != 3) || ftz.is_empty());
    let mut p = if !sat && src == 1 && dst == 1 {
        if mode >= 4 {
            with(inst(i, "FRND"), &[ftz, "F16", IRND[mode as usize & 3]])
        } else {
            with(inst(i, "F2F"), &[ftz, "F16", "F16"])
        }
    } else if exact_cvt {
        with(
            inst(i, "F2F"),
            &[
                ftz,
                FTY[dst as usize],
                FTY[src as usize],
                RND[mode as usize & 3],
            ],
        )
    } else {
        let rounding = if mode >= 4 {
            ["ROUND", "FLOOR", "CEIL", "TRUNC"][mode as usize & 3]
        } else {
            RND[mode as usize & 3]
        };
        with(
            inst(i, MXF2F),
            &[
                ftz,
                FTY[dst as usize],
                FTY[src as usize],
                rounding,
                if sat { "SAT" } else { "" },
            ],
        )
    };
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(b);
    Ok(p)
}

/// `F2F` from F32 to F32 with an integer rounding: SM86 `FRND` with the
/// same rounding, `.FTZ` and operand modifiers; with `.SAT` the pseudo-instruction `FRND.SAT`. Other formats see
/// `f2f_formats`.
fn f2f(i: &Inst) -> Lowered {
    if f(i, "WriteCC") == 0
        && (f(i, "SrcFmt") != 2 || f(i, "DstFmt") != 2 || f(i, "Sh") != 0 || f(i, "RoundMode") < 4)
    {
        return f2f_formats(i);
    }
    let sat = f(i, "Sat") != 0;
    match f2f_inst(i) {
        Err(e) => Lowered::Stop(e),
        Ok(p) if !sat => Lowered::Exact(p),
        Ok(p) => Lowered::Pseudo(with(p, &[FRND_SAT])),
    }
}

fn f2f_inst(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("F2F that writes the condition code");
    }
    if f(i, "SrcFmt") != 2 || f(i, "DstFmt") != 2 || f(i, "Sh") != 0 {
        return Err("F2F between formats");
    }
    let mode = f(i, "RoundMode");
    if mode < 4 {
        return Err("F2F from F32 to F32 without an integer rounding");
    }
    let b = cvt_src(i)?;
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let mut p = with(inst(i, "FRND"), &[ftz, IRND[mode as usize & 3]]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(b);
    Ok(p)
}

/// The SM86 names of the attribute access sizes: 32, 64, 96, 128 bits.
const ASIZE: [&str; 4] = ["", "64", "96", "128"];

/// The attribute at byte offset `offset`.
fn attr(offset: u64) -> Operand {
    Operand::Attr {
        index: None,
        offset: offset as u32,
        patch: false,
    }
}

/// `AST a[imm], Rs, Rv`: SM86 `AST` with the same offset, data and vertex
/// registers, size and `.P`.
fn ast(i: &Inst) -> Res {
    if f(i, "SrcA") != RZ {
        return Err("AST with a register in the attribute address");
    }
    let p_ = if f(i, "P") != 0 { "P" } else { "" };
    let mut p = with(inst(i, "AST"), &[p_, ASIZE[f(i, "AlSize") as usize & 3]]);
    p.ops.push(attr(f(i, "Imm11")));
    p.ops.push(reg(f(i, "SrcB")));
    if f(i, "SrcC") != RZ {
        p.ops.push(reg(f(i, "SrcC")));
    }
    Ok(p)
}

/// `ALD Rd, a[imm], Rv`: SM86 `ALD` with the same offset, vertex register,
/// size and the `.P` and `.O` flags.
fn ald(i: &Inst) -> Res {
    if f(i, "SrcA") != RZ {
        return Err("ALD with a register in the attribute address");
    }
    let o = if f(i, "O") != 0 { "O" } else { "" };
    let p_ = if f(i, "P") != 0 { "P" } else { "" };
    let mut p = with(inst(i, "ALD"), &[o, p_, ASIZE[f(i, "AlSize") as usize & 3]]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(attr(f(i, "Imm11")));
    if f(i, "SrcB") != RZ {
        p.ops.push(reg(f(i, "SrcB")));
    }
    Ok(p)
}

/// `IPA`: SM86 `IPA` for `.PASS` and `.CONSTANT` at the center or the
/// centroid; with `.MUL` or `.SAT` the pseudo-instruction `IPA` with those
/// modifiers and the multiplier as its third operand.
fn ipa(i: &Inst, fl: Option<&Flow>) -> Lowered {
    if f(i, "Idx") != 0 {
        return ipa_indexed(i, fl);
    }
    if f(i, "SrcA") != RZ || f(i, "SrcC") != RZ {
        return Lowered::Stop("IPA with a register in the address or an offset register");
    }
    if f(i, "SrcPred") != PT || f(i, "SrcPredInv") != 0 {
        return Lowered::Stop("IPA with a source predicate other than PT");
    }
    let off = f(i, "Imm10");
    if !off.is_multiple_of(4) {
        return Lowered::Stop("IPA of an unaligned attribute");
    }
    let centroid = match f(i, "Msi") {
        0 => false,
        1 => true,
        _ => return Lowered::Stop("IPA at an offset or a sample"),
    };
    let (freq, mul) = match f(i, "IpaOp") {
        0 => ("PASS", false),
        1 => ("PASS", true),
        2 => ("CONSTANT", false),
        _ => return Lowered::Stop("IPA.SC"),
    };
    let b = f(i, "SrcB");
    if !mul && b != RZ {
        return Lowered::Stop("IPA with a multiplier register but no .MUL");
    }
    let sat = f(i, "Sat") != 0;
    let mut p = with(
        inst(i, "IPA"),
        &[freq, if centroid { "CENTROID" } else { "" }],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(attr(off));
    if !mul && !sat {
        return Lowered::Exact(p);
    }
    if mul {
        p.mods.push(IPA_MUL);
    }
    if sat {
        p.mods.push(IPA_SAT);
    }
    if mul {
        p.ops.push(reg(b));
    }
    Lowered::Pseudo(p)
}

/// `IPA.IDX Rd, a[Ra], Rb`: the SM86 `IPA` of `a[Ra]`, which picks the
/// generic input component at the address in `Ra` at run time (zero for any
/// other address) with that input's own SPH interpolation mode, as the
/// pseudo `IPA.MUL` when `.MUL` or `.SAT`. As Ryujinx's and yuzu's `Ipa`,
/// `Imm10` and the offset register take no part and `.SC` reads a generic
/// input as `.PASS` does. With `Ra` RZ it is the direct `IPA` of
/// `a[Imm10]`, as yuzu's (Ryujinx's index `0 - 0x80` is out of range). At the center or the centroid, as a direct `IPA`; an offset
/// or a sample stops as it does there, and mode 3 has no source. The
/// predicate field is a destination no source defines (see
/// `flow::undefined_predicate`).
fn ipa_indexed(i: &Inst, fl: Option<&Flow>) -> Lowered {
    if flow::undefined_predicate(i).is_some()
        && !fl.is_some_and(|w| w.dead_preds.contains(&flow::index(i.at)))
    {
        return Lowered::Stop("indexed IPA whose predicate field the program may read");
    }
    let centroid = match f(i, "Msi") {
        0 => false,
        1 => true,
        2 => return Lowered::Stop("IPA at an offset or a sample"),
        _ => return Lowered::Stop("IPA with the reserved sample mode 3"),
    };
    let a = f(i, "SrcA");
    let (freq, mul) = match f(i, "IpaOp") {
        1 => ("PASS", true),
        2 => ("CONSTANT", false),
        3 if a == RZ => return Lowered::Stop("IPA.SC"),
        _ => ("PASS", false),
    };
    let address = if a == RZ {
        let off = f(i, "Imm10");
        if !off.is_multiple_of(4) {
            return Lowered::Stop("IPA of an unaligned attribute");
        }
        attr(off)
    } else {
        Operand::Attr {
            index: Some(Box::new(reg(a))),
            offset: 0,
            patch: false,
        }
    };
    let b = f(i, "SrcB");
    if !mul && b != RZ {
        return Lowered::Stop("IPA with a multiplier register but no .MUL");
    }
    let sat = f(i, "Sat") != 0;
    let mut p = with(
        inst(i, "IPA"),
        &[freq, if centroid { "CENTROID" } else { "" }],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(address);
    if !mul && !sat {
        return Lowered::Exact(p);
    }
    if mul {
        p.mods.push(IPA_MUL);
    }
    if sat {
        p.mods.push(IPA_SAT);
    }
    if mul {
        p.ops.push(reg(b));
    }
    Lowered::Pseudo(p)
}

/// The constant bank of bound texture handles: every NVN1 driver sets
/// Maxwell's texture constant buffer index (3D method 0x982) to 2.
const TEXTURE_BANK: u32 = 2;

/// The components each `TEXS` write mask selects, by whether `Rd2` is a
/// register (Ryujinx's TEXS table, envydis's component names).
pub(super) const TEXS_MASKS: [[u8; 8]; 2] = [
    [
        0b0001, 0b0010, 0b0100, 0b1000, 0b0011, 0b1001, 0b1010, 0b1100,
    ],
    [0b0111, 0b1011, 0b1101, 0b1110, 0b1111, 0, 0, 0],
];

/// The SM86 texture dimension index of Maxwell's `TexDim`: 1D, 1D array,
/// 2D, 2D array, 3D, (3D array), cube and cube array are 0, 4, 1, 5, 2,
/// (none), 3 and 7 there.
fn tex_dim(d: u64) -> Option<u8> {
    [
        Some(0),
        Some(4),
        Some(1),
        Some(5),
        Some(2),
        None,
        Some(3),
        Some(7),
    ][d as usize & 7]
}

/// The SM86 names of the texture dimensions, by index, of `TEX`, `TLD`
/// and `TLD4`.
const DIMS: [&str; 8] = [
    "1D",
    "2D",
    "3D",
    "CUBE",
    "ARRAY_1D",
    "ARRAY_2D",
    "",
    "ARRAY_CUBE",
];
const DIMS_LD: [&str; 8] = ["1D", "2D", "3D", "", "ARRAY_1D", "ARRAY_2D", "", ""];

/// The SM86 names of the LOD modes of `TEX`: none, LZ, LB, LL.
const LOD: [&str; 4] = ["", "LZ", "LB", "LL"];

/// The SM86 names of the `TLD4` components: R, G, B, A.
const COMP: [&str; 4] = ["R", "G", "B", "A"];

/// One SM86 texture instruction before it is built: the registers, the
/// handle (bound to `c[2][4 * TidB]`, or a register with `.B`), the
/// dimension (an index into `names`), the component mask and the
/// modifiers between `.B` and `.NODEP`.
struct TexInst<'a> {
    name: &'static str,
    scr: bool,
    bindless: bool,
    mods: &'a [&'static str],
    rd: u64,
    rd2: u64,
    ra: u64,
    rb: u64,
    dim: Option<(u8, &'static [&'static str; 8])>,
    mask: u8,
    tex: Tex,
}

/// The instruction of `t` for the Maxwell `i`, as the SM86 decoder gives
/// the texture forms.
fn tex_inst(i: &Inst, t: TexInst<'_>) -> Res {
    let mut p = inst(i, t.name);
    if t.scr {
        p.mods.push("SCR");
    }
    if t.bindless {
        p.mods.push("B");
    }
    let half = matches!(i.op(), Op::TexsF16 | Op::TldsF16 | Op::Tld4sF16);
    p.mods.extend(t.mods.iter().filter(|m| !m.is_empty()));
    if half {
        p.mods
            .insert(if t.name == "TLD4" { 2 } else { 1 }, "F16.RN");
    }
    if f(i, "Nodep") != 0 {
        p.mods.push("NODEP");
    }
    let txq = t.name == "TXQ";
    p.ops.push(reg(t.rd2));
    p.ops.push(reg(t.rd));
    p.ops.push(if t.ra == RZ && (t.bindless || !txq) {
        Operand::Sym("???255".to_string())
    } else {
        reg(t.ra)
    });
    if !txq {
        if t.rb != RZ {
            p.ops.push(reg(t.rb));
        } else if t.bindless {
            p.ops.push(Operand::Sym("???255".to_string()));
        }
    } else {
        p.ops.push(Operand::Sym("TEX_HEADER_DIMENSION".to_string()));
    }
    let tid = f(i, "TidB");
    let handle = if t.bindless {
        Handle::Reg
    } else {
        p.ops.push(Operand::Hex(u64::from(TEXTURE_BANK)));
        p.ops.push(Operand::Hex(tid));
        Handle::Bound {
            bank: TEXTURE_BANK,
            offset: 4 * tid as u32,
        }
    };
    let mut dim = 0;
    if let Some((d, names)) = t.dim {
        let n = names[usize::from(d)];
        if n.is_empty() {
            return Err("a texture dimension SM86 does not have");
        }
        p.ops.push(Operand::Sym(n.to_string()));
        dim = d;
    }
    if t.mask != 0xf || txq || t.name == "TXA" {
        p.ops.push(Operand::Hex(u64::from(t.mask)));
    }
    p.fields = Fields {
        rd: t.rd as u8,
        ra: t.ra as u8,
        rb: t.rb as u8,
        rc: t.rd2 as u8,
        mask: t.mask,
        tex: Tex {
            handle,
            dim,
            f16: u8::from(half),
            fault: if txq { 0 } else { PT as u8 },
            ..t.tex
        },
        ..Fields::default()
    };
    Ok(p)
}

/// `TEXS`: SM86 `TEX.SCR` on the bound handle `c[2][TidB * 4]` with the
/// target's dimension, LOD mode and depth compare, the component mask of
/// the write mask, and the same `Rd`, `Rd2`, `Ra` and `Rb`: each target's
/// sources are those `.SCR` splits over `Ra`, `Ra + 1`, `Rb` and `Rb + 1`
/// in the same order.
fn texs(i: &Inst) -> Res {
    let (dim, lod, dc) = match f(i, "Target") {
        0 => (0, 1, false),
        1 => (1, 0, false),
        2 => (1, 1, false),
        3 => (1, 3, false),
        4 => (1, 0, true),
        6 => (1, 1, true),
        7 => (5, 0, false),
        8 => (5, 1, false),
        10 => (2, 0, false),
        11 => (2, 1, false),
        12 => (3, 0, false),
        13 => (3, 3, false),
        _ => {
            return Err("TEXS with an explicit LOD and a depth compare or an array depth compare");
        }
    };
    let rd2 = f(i, "Dest2");
    let mask = TEXS_MASKS[usize::from(rd2 != RZ)][f(i, "WMask") as usize & 7];
    if mask == 0 {
        return Err("TEXS with an empty write mask");
    }
    tex_inst(
        i,
        TexInst {
            name: "TEX",
            scr: true,
            bindless: false,
            mods: &[LOD[lod as usize], if dc { "DC" } else { "" }],
            rd: f(i, "Dest"),
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((dim, &DIMS)),
            mask,
            tex: Tex {
                lod,
                dc,
                scr: true,
                ..Tex::default()
            },
        },
    )
}

/// The second destination of an SM86 texture instruction that writes
/// Maxwell's four consecutive registers from `Rd`: `Rd + 2`, or RZ with
/// `Rd`.
fn rd2_of(rd: u64) -> Option<u64> {
    match rd {
        RZ => Some(RZ),
        r if r + 3 < RZ => Some(r + 2),
        _ => None,
    }
}

/// `TEX` and `TEX.B`: SM86 `TEX` (with a register handle for `.B`) with
/// the same dimension, LOD mode (none, LZ, LB, LL), offsets, depth compare
/// and component mask. Both read the array index and coordinates from `Ra`
/// on and the handle, LOD or bias, offsets and reference from `Rb` on, in
/// the same order; Maxwell writes the components to `Rd` on, which SM86
/// writes to `Rd`, `Rd + 1` and its `Rd2`, `Rd2 + 1`.
fn tex(i: &Inst, bindless: bool) -> Res {
    let (lod, aoffi, lc) = if bindless {
        (f(i, "Lodb"), f(i, "Aoffib"), f(i, "Lcb"))
    } else {
        (f(i, "Lod"), f(i, "Aoffi"), f(i, "Lc"))
    };
    if lod > 3 || lc != 0 {
        return Err("TEX with .LC or an array LOD mode");
    }
    if f(i, "Ndv") != 0 || f(i, "DestPred") != PT {
        return Err("TEX with .NDV or a sparse predicate");
    }
    let Some(dim) = tex_dim(f(i, "Dim")) else {
        return Err("TEX of a 3D array");
    };
    let rd = f(i, "Dest");
    let Some(rd2) = rd2_of(rd) else {
        return Err("TEX writing past R254");
    };
    let (aoffi, dc) = (aoffi != 0, f(i, "Dc") != 0);
    tex_inst(
        i,
        TexInst {
            name: "TEX",
            scr: false,
            bindless,
            mods: &[
                LOD[lod as usize],
                if aoffi { "AOFFI" } else { "" },
                if dc { "DC" } else { "" },
            ],
            rd,
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((dim, &DIMS)),
            mask: f(i, "WMask") as u8 & 0xf,
            tex: Tex {
                lod: lod as u8,
                aoffi,
                dc,
                ..Tex::default()
            },
        },
    )
}

/// `TLD4`: SM86 `TLD4` on the bound handle with the same component, offsets (none, per-texel `AOFFI`, per-sample
/// `PTP`), depth compare and dimension. `.LC`, `.NDV` and a sparse predicate stop.
fn tld4(i: &Inst) -> Res {
    if f(i, "Lc") != 0 || f(i, "Ndv") != 0 || f(i, "DestPred") != PT {
        return Err("TLD4 with .LC, .NDV or a sparse predicate");
    }
    let Some(dim) = tex_dim(f(i, "Dim")) else {
        return Err("TLD4 of a 3D array");
    };
    let rd = f(i, "Dest");
    let Some(rd2) = rd2_of(rd) else {
        return Err("TLD4 writing past R254");
    };
    let comp = f(i, "TexComp") as u8 & 3;
    let offsets = f(i, "Toff") as u8 & 3;
    let dc = f(i, "Dc") != 0;
    let off = match offsets {
        1 => "AOFFI",
        2 => "PTP",
        3 => return Err("TLD4 offsets"),
        _ => "",
    };
    tex_inst(
        i,
        TexInst {
            name: "TLD4",
            scr: false,
            bindless: i.op() == Op::Tld4B,
            mods: &[COMP[usize::from(comp)], off, if dc { "DC" } else { "" }],
            rd,
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((dim, &DIMS)),
            mask: f(i, "WMask") as u8 & 0xf,
            tex: Tex {
                component: comp,
                offsets,
                dc,
                ..Tex::default()
            },
        },
    )
}

/// `TLD4S`: SM86 `TLD4.SCR` of a 2D texture on the bound handle with the
/// same component, offsets (six bits per coordinate) and depth compare;
/// its sources are those `.SCR` splits over `Ra`, `Ra + 1`, `Rb` and
/// `Rb + 1` (coordinates, offsets, reference), as Ryujinx's TLD4S reads
/// them. It writes four components (two with `Rd2` RZ), as TEXS's mask 4.
fn tld4s(i: &Inst) -> Res {
    let rd2 = f(i, "Dest2");
    let comp = f(i, "TexComp") as u8 & 3;
    let offsets = f(i, "Aoffi") as u8 & 3;
    let dc = f(i, "Dc") != 0;
    let off = match offsets {
        1 => "AOFFI",
        2 => "PTP",
        3 => return Err("TLD4S offsets"),
        _ => "",
    };
    tex_inst(
        i,
        TexInst {
            name: "TLD4",
            scr: true,
            bindless: false,
            mods: &[COMP[usize::from(comp)], off, if dc { "DC" } else { "" }],
            rd: f(i, "Dest"),
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((1, &DIMS)),
            mask: TEXS_MASKS[usize::from(rd2 != RZ)][4],
            tex: Tex {
                component: comp,
                offsets,
                dc,
                scr: true,
                ..Tex::default()
            },
        },
    )
}

/// The SM86 names of the LOD modes of `TLD`: LZ, LL.
fn tld_lod(ll: bool) -> (u8, &'static str) {
    if ll { (3, "LL") } else { (1, "LZ") }
}

/// `TLDS`: SM86 `TLD.SCR` on the bound handle with the target's
/// dimension, LOD mode, offsets and sample; each target's sources are
/// those `.SCR` splits over `Ra`, `Ra + 1`, `Rb`, `Rb + 1` in Ryujinx's
/// order. The 2D array target, whose layer Ryujinx reads from `Ra` after
/// the coordinates in `Rb`, stops.
fn tlds(i: &Inst) -> Res {
    let (dim, ll, aoffi, ms) = match f(i, "Target") {
        0 => (0, false, false, false),
        1 => (0, true, false, false),
        2 => (1, false, false, false),
        4 => (1, false, true, false),
        5 => (1, true, false, false),
        6 => (1, false, false, true),
        7 => (2, false, false, false),
        12 => (1, true, true, false),
        8 => (5, false, false, false),
        _ => return Err("TLDS target"),
    };
    // The 2D array target reads the layer from Ra and the coordinates from Rb and Rb + 1 (Ryujinx's TLDS; nouveau's
    // register constraints for TXF.A2D keep the layer alone and the coordinates as one pair).
    let a2d = f(i, "Target") == 8;
    let rd2 = f(i, "Dest2");
    let mask = TEXS_MASKS[usize::from(rd2 != RZ)][f(i, "WMask") as usize & 7];
    if mask == 0 {
        return Err("TLDS with an empty write mask");
    }
    let (lod, lname) = tld_lod(ll);
    tex_inst(
        i,
        TexInst {
            name: "TLD",
            scr: true,
            bindless: false,
            mods: &[
                lname,
                if aoffi { "AOFFI" } else { "" },
                if ms { "MS" } else { "" },
            ],
            rd: f(i, "Dest"),
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((dim, &DIMS_LD)),
            mask,
            tex: Tex {
                lod,
                aoffi,
                ms,
                scr: true,
                scr_first_alone: a2d,
                ..Tex::default()
            },
        },
    )
}

/// `TLD.B`: SM86 `TLD.B` with the same dimension, LOD mode (LZ or LL),
/// offsets and sample; both read the layer and coordinates from `Ra` on
/// and the handle, LOD, offsets and sample from `Rb` on. `.CL` stops.
fn tld(i: &Inst) -> Res {
    if f(i, "Cl") != 0 || f(i, "DestPred") != PT {
        return Err("TLD with .CL or a sparse predicate");
    }
    let Some(dim) = tex_dim(f(i, "Dim")) else {
        return Err("TLD of a 3D array");
    };
    let rd = f(i, "Dest");
    let Some(rd2) = rd2_of(rd) else {
        return Err("TLD writing past R254");
    };
    let (aoffi, ms) = (f(i, "Toff") != 0, f(i, "Ms") != 0);
    let (lod, lname) = tld_lod(f(i, "Lod") != 0);
    tex_inst(
        i,
        TexInst {
            name: "TLD",
            scr: false,
            bindless: i.op() == Op::TldB,
            mods: &[
                lname,
                if aoffi { "AOFFI" } else { "" },
                if ms { "MS" } else { "" },
            ],
            rd,
            rd2,
            ra: f(i, "SrcA"),
            rb: f(i, "SrcB"),
            dim: Some((dim, &DIMS_LD)),
            mask: f(i, "WMask") as u8 & 0xf,
            tex: Tex {
                lod,
                aoffi,
                ms,
                ..Tex::default()
            },
        },
    )
}

/// `TMML` and `TMML.B`: SM86 `TMML.LOD` (with a register handle for `.B`) with the same dimension and component
/// mask. Both read the array index and coordinates from `Ra` on and, with `.B`, the handle from `Rb`; both give
/// component 0 the computed LOD relative to the base level and component 1 the level accessed, each times 256 as an
/// integer (Ryujinx's EmitTmml for Maxwell and its ATmml for Ampere, the same packing). Maxwell writes the components
/// to `Rd` on, SM86 to `Rd`, `Rd + 1` and its `Rd2`, `Rd2 + 1`. `.NDV` stops.
fn tmml(i: &Inst, bindless: bool) -> Res {
    if f(i, "Ndv") != 0 {
        return Err("TMML with .NDV");
    }
    let Some(dim) = tex_dim(f(i, "Dim")) else {
        return Err("TMML of a 3D array");
    };
    let rd = f(i, "Dest");
    let Some(rd2) = rd2_of(rd) else {
        return Err("TMML writing past R254");
    };
    let mask = f(i, "WMask") as u8 & 0xf;
    if mask == 0 {
        return Err("TMML with an empty write mask");
    }
    tex_inst(
        i,
        TexInst {
            name: "TMML",
            scr: false,
            bindless,
            mods: &["LOD"],
            rd,
            rd2,
            ra: f(i, "SrcA"),
            rb: if bindless { f(i, "SrcB") } else { RZ },
            dim: Some((dim, &DIMS)),
            mask,
            tex: Tex::default(),
        },
    )
}

/// TXA has a bound handle but no explicit dimension. Keep the four-bit
/// result mask even when full: no dimension operand separates it from TidB.
fn txa(i: &Inst) -> Res {
    let rd = f(i, "Dest");
    tex_inst(
        i,
        TexInst {
            name: "TXA",
            scr: false,
            bindless: false,
            mods: &[if f(i, "Ndv") != 0 { "NDV" } else { "" }],
            rd,
            rd2: (rd + 2).min(RZ),
            ra: f(i, "SrcA"),
            rb: RZ,
            dim: None,
            mask: f(i, "WMask") as u8,
            tex: Tex::default(),
        },
    )
}

/// `TXQ` and `TXQ.B` of the dimensions: SM86 `TXQ` (with a register
/// handle for `.B`) `TEX_HEADER_DIMENSION` with the same component mask;
/// both read the handle (bindless) and then the level from `Ra` on. Other
/// queries stop.
fn txq(i: &Inst, bindless: bool) -> Res {
    if f(i, "TexQuery") != 1 {
        return Err("TXQ other than the dimensions");
    }
    let rd = f(i, "Dest");
    let Some(rd2) = rd2_of(rd) else {
        return Err("TXQ writing past R254");
    };
    tex_inst(
        i,
        TexInst {
            name: "TXQ",
            scr: false,
            bindless,
            mods: &[],
            rd,
            rd2,
            ra: f(i, "SrcA"),
            rb: RZ,
            dim: None,
            mask: f(i, "WMask") as u8 & 0xf,
            tex: Tex::default(),
        },
    )
}

/// `FSET`: SM86 `FSET` with the same comparison, `.FTZ`, boolean operation,
/// operand modifiers and `.BF` (the result is 1.0 rather than all ones).
fn fset(i: &Inst, flow_info: Option<&Flow>) -> Res {
    let nz = cc_zero(i, flow_info)?;
    let Some(bop) = BOOL.get(f(i, "Bop") as usize) else {
        return Err("FSET with an invalid boolean operation");
    };
    let b = src_b(i, f(i, "NegB") != 0, f(i, "AbsB") != 0)?;
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let bf = if f(i, "BVal") != 0 { "BF" } else { "" };
    let mut p = with(
        inst(i, "FSET"),
        &[bf, FCMP[f(i, "FComp") as usize & 15], ftz, bop],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops
        .push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, f(i, "AbsA") != 0));
    p.ops.push(b);
    p.ops.push(src_pred(i));
    if let Some(mask) = nz {
        p.mods.push(CC_ZERO);
        p.ops.push(Operand::Hex(u64::from(mask)));
    }
    Ok(p)
}

/// The mask of tests an instruction that writes the zero and sign flags computes again (see `pseudo::CC_ZERO` and
/// [`Flow::cc_tests`]), none when it does not write the condition code.
fn cc_zero(i: &Inst, flow_info: Option<&Flow>) -> Result<Option<u32>, &'static str> {
    if f(i, "WriteCC") == 0 {
        return Ok(None);
    }
    match flow_info {
        Some(w) => Ok(Some(w.cc_tests)),
        None => Err("condition code write outside a program"),
    }
}

/// `ISET`: the pseudo-instruction `ISET` (see `relift_gpu_nv::translate`): the result is all ones, or 1.0 with
/// `.BF`, where the comparison combined with the source predicate holds. The extended compare stops.
fn iset(i: &Inst, flow_info: Option<&Flow>) -> Res {
    if f(i, "X") != 0 {
        return Err("ISET.X");
    }
    let Some(bop) = BOOL.get(f(i, "Bop") as usize) else {
        return Err("ISET with an invalid boolean operation");
    };
    let nz = cc_zero(i, flow_info)?;
    let unsigned = if f(i, "Signed") != 0 { "" } else { "U32" };
    let bf = if f(i, "BVal") != 0 { "BF" } else { "" };
    let mut p = with(
        inst(i, "ISET"),
        &[bf, ICMP[f(i, "IComp") as usize & 7], unsigned, bop],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(src_pred(i));
    if let Some(mask) = nz {
        p.mods.push(CC_ZERO);
        p.ops.push(Operand::Hex(u64::from(mask)));
    }
    Ok(p)
}

/// `IMNMX`: SM86 `IMNMX` (`.U32` when the signed bit is clear) of the same sources: the minimum where the
/// (possibly inverted) predicate holds, else the maximum. The extended modes and the condition code stop.
fn imnmx(i: &Inst) -> Res {
    if f(i, "XMode") != 0 || f(i, "WriteCC") != 0 {
        return Err("IMNMX with an extended mode or the condition code");
    }
    let unsigned = if f(i, "Signed") != 0 { "" } else { "U32" };
    let mut p = with(inst(i, "IMNMX"), &[unsigned]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(src_pred(i));
    Ok(p)
}

/// The SM86 swizzle of a Maxwell half-float source swizzle (F16: as is; F32 takes the mixed form, see `mixed_reg`).
fn hswz(v: u64) -> Result<relift_gpu_nv::Swz, &'static str> {
    Ok(match v {
        0 => relift_gpu_nv::Swz::None,
        2 => relift_gpu_nv::Swz::H0H0,
        3 => relift_gpu_nv::Swz::H1H1,
        _ => return Err("half-float source read as F32"),
    })
}

/// A half-float register source with its negation, absolute value and swizzle.
fn hreg(n: u64, neg: bool, abs: bool, swz: u64) -> Result<Operand, &'static str> {
    Ok(Operand::Reg(
        n as u8,
        RegMods {
            neg,
            abs,
            swz: hswz(swz)?,
            ..RegMods::default()
        },
    ))
}

/// The two halves an immediate form holds: each is a binary16 without its low 6 bits (sign, 5 exponent bits and
/// the top 4 fraction bits, as Maxwell stores a half immediate in 10 bits).
fn himm(i: &Inst) -> Operand {
    Operand::F16x2((f(i, "BimmH1") << 6) as u16, (f(i, "BimmH0") << 6) as u16)
}

/// `HADD2` (register, immediate or constant second source): SM86 `HADD2` of the same halves, `.FTZ`, `.SAT`. The
/// F32 output (`OFmt` 1) is SM86's `HADD2.F32`, the sum of the low lanes as one float, which Ryujinx's
/// `GetHalfPacked` writes for it (`results[0]`); the merge outputs (`OFmt` 2 and 3) are the pseudo-instruction
/// `HADD2.MRG_H0` or `.MRG_H1` (see `relift_gpu_nv::translate::pseudo`). The F32 source swizzle stops.
fn hadd2(i: &Inst) -> Lowered {
    if i.enc.src == Src::CBuf || [f(i, "ASwizzle"), f(i, "BSwizzle")].contains(&1) {
        return mixed_sum(i).map_or_else(Lowered::Stop, Lowered::Pseudo);
    }
    let ofmt = f(i, "OFmt");
    match hadd2_inst(i) {
        Err(e) => Lowered::Stop(e),
        Ok(p) if ofmt == 0 => Lowered::Exact(p),
        Ok(p) if ofmt == 1 => Lowered::Exact(with(p, &["F32"])),
        Ok(p) => Lowered::Pseudo(with(
            p,
            &[if ofmt == 2 {
                HADD2_MRG_H0
            } else {
                HADD2_MRG_H1
            }],
        )),
    }
}

/// `HADD2` in binary32 on each lane (see `mixed_product`), for a constant or a source swizzle of F32: either is one
/// binary32 on both lanes, with its own negation and absolute value.
fn mixed_sum(i: &Inst) -> Res {
    let format = ["", "F32", HADD2_MRG_H0, HADD2_MRG_H1][f(i, "OFmt") as usize & 3];
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let sat = if f(i, "Sat") != 0 { "SAT" } else { "" };
    let mut p = with(inst(i, "HADD2"), &[HALF_CBUF_F32, format, ftz, sat]);
    let a = mixed_reg(
        f(i, "SrcA"),
        f(i, "NegA") != 0,
        f(i, "AbsA") != 0,
        f(i, "ASwizzle"),
    )?;
    let (neg_b, abs_b) = (f(i, "NegB") != 0, f(i, "AbsB") != 0);
    let b = match i.enc.src {
        Src::CBuf => half_constant(i, neg_b, abs_b)?,
        Src::Reg => mixed_reg(f(i, "SrcB"), neg_b, abs_b, f(i, "BSwizzle"))?,
        Src::Imm => himm(i),
        _ => {
            let v = f(i, "Imm");
            Operand::F16x2((v >> 16) as u16, v as u16)
        }
    };
    p.ops.extend([reg(f(i, "Dest")), a, b]);
    Ok(p)
}

fn hadd2_inst(i: &Inst) -> Res {
    let b = match i.enc.src {
        Src::Imm => himm(i),
        Src::Imm32 => {
            let v = f(i, "Imm");
            Operand::F16x2((v >> 16) as u16, v as u16)
        }
        Src::Reg => hreg(
            f(i, "SrcB"),
            f(i, "NegB") != 0,
            f(i, "AbsB") != 0,
            f(i, "BSwizzle"),
        )?,
        _ => return Err("HADD2 form with a 32-bit immediate or a constant"),
    };
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let sat = if f(i, "Sat") != 0 { "SAT" } else { "" };
    let mut p = with(inst(i, "HADD2"), &[ftz, sat]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(hreg(
        f(i, "SrcA"),
        f(i, "NegA") != 0,
        f(i, "AbsA") != 0,
        f(i, "ASwizzle"),
    )?);
    p.ops.push(b);
    Ok(p)
}

/// `HSETP2`: SM86 `HSETP2` with the same comparison on both halves, boolean operation, `.FTZ` and `.H_AND` (both
/// halves must hold, the second predicate their negation).
fn hsetp2(i: &Inst) -> Res {
    let Some(bop) = BOOL.get(f(i, "Bop") as usize) else {
        return Err("HSETP2 with an invalid boolean operation");
    };
    let wide = [f(i, "ASwizzle"), f(i, "BSwizzle")].contains(&1);
    let (cmp, b) = match i.enc.src {
        Src::Imm => (f(i, "FComp"), himm(i)),
        Src::Reg => (
            f(i, "FComp2"),
            half_src(wide)(
                f(i, "SrcB"),
                f(i, "NegB") != 0,
                f(i, "AbsB") != 0,
                f(i, "BSwizzle"),
            )?,
        ),
        _ => return Err("HSETP2 with a constant second source"),
    };
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let hand = if f(i, "HAnd") != 0 { "H_AND" } else { "" };
    let mut p = with(
        inst(i, "HSETP2"),
        &[FCMP[cmp as usize & 15], ftz, bop, hand],
    );
    if wide {
        p.mods.push(HALF_CBUF_F32);
    }
    p.ops.push(pred(f(i, "DestPred"), false));
    p.ops.push(pred(f(i, "DestPredInv"), false));
    p.ops.push(half_src(wide)(
        f(i, "SrcA"),
        f(i, "NegA") != 0,
        f(i, "AbsA") != 0,
        f(i, "ASwizzle"),
    )?);
    p.ops.push(b);
    p.ops.push(src_pred(i));
    Ok(p)
}

/// `SHFL`: SM86 `SHFL.mode Pd, Rd, Ra, B, C`: the lane (or delta) B and the clamp and segment word C come from a
/// register or from the 5 and 13 bit immediates, in the encoding both GPUs share (clamp in bits 0 to 4, segment
/// mask in bits 8 to 12).
fn shfl(i: &Inst) -> Res {
    const MODE: [&str; 4] = ["IDX", "UP", "DOWN", "BFLY"];
    let b = if f(i, "BFixShfl") != 0 {
        Operand::Hex(f(i, "SrcBImm"))
    } else {
        reg(f(i, "SrcB"))
    };
    let c = if f(i, "CFixShfl") != 0 {
        Operand::Hex(f(i, "SrcCImm"))
    } else {
        reg(f(i, "SrcC"))
    };
    let mut p = with(inst(i, "SHFL"), &[MODE[f(i, "ShflMode") as usize & 3]]);
    p.ops.push(pred(f(i, "DestPred"), false));
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(b);
    p.ops.push(c);
    Ok(p)
}

/// `FSWZADD`: SM86 `FSWZADD` with the control byte in the instruction's fields. Maxwell's control has lane 0 in
/// its low two bits, SM86's lane 3: the pairs are reversed. INFERRED (Ryujinx's quad order), not run on hardware.
fn fswzadd(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("FSWZADD that writes the condition code");
    }
    let m = f(i, "PnWord") as u8;
    let rev = (m >> 6) | ((m >> 2) & 0xc) | ((m << 2) & 0x30) | (m << 6);
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let ndv = if f(i, "Ndv") != 0 { "NDV" } else { "" };
    let rnd = RND[f(i, "RoundMode") as usize & 3];
    let mut p = with(inst(i, "FSWZADD"), &[ftz, ndv, rnd]);
    p.fields.swizzle = rev;
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(reg(f(i, "SrcB")));
    Ok(p)
}

/// `LOP3`: SM86 `LOP3.LUT` of the same three sources and 8-bit table (a = 0xf0, b = 0xcc, c = 0xaa on both).
/// The register form may also write a predicate (the result is not zero); the extended form and the condition
/// code stop. The immediate and constant forms take the table from bits 48 to 55.
fn lop3(i: &Inst) -> Res {
    if f(i, "X") != 0 || f(i, "WriteCC") != 0 {
        return Err("LOP3 with .X or the condition code");
    }
    let pd = if i.enc.src == Src::Reg {
        match (f(i, "PredicateOp"), f(i, "DestPred")) {
            (0, _) | (_, 7) => None,
            (3, d) => Some(d),
            _ => return Err("LOP3 with a predicate result other than not-zero"),
        }
    } else {
        None
    };
    let mut p = with(inst(i, "LOP3"), &["LUT"]);
    if let Some(d) = pd {
        p.ops.push(pred(d, false));
    }
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(reg(f(i, "SrcC")));
    p.ops.push(Operand::Hex(f(i, "Imm")));
    p.ops.push(pred(PT, true));
    Ok(p)
}

/// `BFE`: the pseudo-instruction `BFE` (signed with `.S32`, `.BREV` bit reverses first); the condition code stops.
fn bfe(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("BFE that writes the condition code");
    }
    let s = if f(i, "Signed") != 0 { "S32" } else { "" };
    let r = if f(i, "Brev") != 0 { "BREV" } else { "" };
    let mut p = with(inst(i, "BFE"), &[s, r]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    Ok(p)
}

/// `BFI`: the pseudo-instruction `BFI Rd, Ra, B, C` (C is the base the field is put into).
fn bfi(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("BFI that writes the condition code");
    }
    let mut p = inst(i, "BFI");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    match i.enc.src {
        Src::Reg | Src::Imm | Src::CBuf => {
            p.ops.push(int_b(i)?);
            p.ops.push(reg(f(i, "SrcC")));
        }
        // The control from SrcC and the base from the constant (Ryujinx's BfiRc; envydis's operand order).
        Src::RegCBuf => {
            p.ops.push(reg(f(i, "SrcC")));
            p.ops.push(cbuf_of(i, false, false)?);
        }
        _ => return Err("BFI form"),
    }
    Ok(p)
}

/// `R2P`: SM86 `R2P PR, Ra[.Bn], mask`, each predicate P0 to P6 whose mask
/// bit is set taking bit n of Ra's selected byte onward; the condition
/// code destination (`.CC`) stops.
fn r2p(i: &Inst) -> Res {
    if f(i, "Ccpr") != 0 {
        return Err("R2P into the condition code");
    }
    let mut a = reg(f(i, "SrcA"));
    if let (Operand::Reg(_, m), s @ 1..=3) = (&mut a, f(i, "ByteSel")) {
        m.swz = relift_gpu_nv::Swz::B(s as u8);
    }
    let mut p = inst(i, "R2P");
    p.ops.push(Operand::Sym("PR".into()));
    p.ops.push(a);
    p.ops.push(int_b(i)?);
    Ok(p)
}

fn p2r(i: &Inst) -> Res {
    if f(i, "Ccpr") != 0 {
        return Err("P2R from the condition code");
    }
    let mut p = inst(i, "P2R");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(Operand::Sym("PR".into()));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(Operand::Hex(f(i, "ByteSel")));
    Ok(p)
}

/// PSET and PSETP share both boolean operations and all three predicate sources.
fn pset(i: &Inst, flow_info: Option<&Flow>) -> Res {
    let (Some(ab), Some(cc)) = (
        BOOL.get(f(i, "BoolOpAB") as usize),
        BOOL.get(f(i, "BoolOpC") as usize),
    ) else {
        return Err("PSET/PSETP with an invalid boolean operation");
    };
    let mut p = if i.op() == Op::Pset {
        let bf = if f(i, "BVal") != 0 { "BF" } else { "" };
        let mut p = with(inst(i, "PSET"), &[bf, ab, cc]);
        p.ops.push(reg(f(i, "Dest")));
        p
    } else {
        let mut p = with(inst(i, "PSETP"), &[ab, cc]);
        p.ops.push(pred(f(i, "DestPred"), false));
        p.ops.push(pred(f(i, "DestPredInv"), false));
        p
    };
    p.ops.push(pred(f(i, "Src2Pred"), f(i, "Src2PredInv") != 0));
    p.ops.push(pred(f(i, "Src1Pred"), f(i, "Src1PredInv") != 0));
    p.ops.push(src_pred(i));
    if i.op() == Op::Pset
        && let Some(mask) = cc_zero(i, flow_info)?
    {
        p.mods.push(CC_ZERO);
        p.ops.push(Operand::Hex(u64::from(mask)));
    }
    Ok(p)
}

/// `SEL`: SM86 `SEL`, the first source where the predicate holds and the
/// second elsewhere.
fn sel(i: &Inst) -> Res {
    let mut p = inst(i, "SEL");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(src_pred(i));
    Ok(p)
}

/// The SM86 names of the integer comparisons, by Maxwell's `IComp`.
const ICMP: [&str; 8] = ["F", "LT", "EQ", "LE", "GT", "NE", "GE", "T"];

/// `ISETP`: SM86 `ISETP` with the same comparison, signedness (`.U32`
/// when the signed bit is clear), boolean operation and both destinations.
/// The extended compare (`.X`) is the pseudo-instruction `ISETP.cmp.CCX` (see
/// `relift_gpu_nv::translate::pseudo::ISETP_CC`), which reads the condition code's flags.
fn isetp(i: &Inst) -> Res {
    let Some(bop) = BOOL.get(f(i, "Bop") as usize) else {
        return Err("ISETP with an invalid boolean operation");
    };
    let unsigned = if f(i, "Signed") != 0 { "" } else { "U32" };
    let x = if f(i, "X") != 0 { ISETP_CC } else { "" };
    let mut p = with(
        inst(i, "ISETP"),
        &[ICMP[f(i, "IComp") as usize & 7], unsigned, bop, x],
    );
    p.ops.push(pred(f(i, "DestPred"), false));
    p.ops.push(pred(f(i, "DestPredInv"), false));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(src_pred(i));
    Ok(p)
}

/// `LDC`: SM86 `LDC` of the same size from `c[bank][Ra + offset]`, the
/// register an index unless it is RZ. The segmented address modes stop.
fn ldc(i: &Inst) -> Res {
    if f(i, "AddressMode") != 0 {
        return Err("LDC with an indexed address mode");
    }
    let size = ls_size(f(i, "LsSize"))?;
    let offset = i64::from(f(i, "CbufOffset") as u16 as i16);
    let index = match f(i, "SrcA") {
        255 => CbufIndex::None,
        r => CbufIndex::Reg(r as u8),
    };
    let mut p = with(inst(i, "LDC"), &[size]);
    p.fields.cbuf = Cbuf {
        bank_ureg: false,
        bank: f(i, "CbufSlot") as u32,
        offset,
        index,
        mode: 0,
    };
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(Operand::CBuf {
        bank: CBank::Imm(f(i, "CbufSlot") as u32),
        index: match index {
            CbufIndex::Reg(r) => Some(Box::new(reg(u64::from(r)))),
            _ => None,
        },
        offset,
        mods: RegMods::default(),
        space: false,
    });
    Ok(p)
}

/// `SHL`: SM86 `SHF.L.U32` of the source with RZ above it, `.W` when the
/// count wraps; the extended and condition code forms stop.
fn shl(i: &Inst) -> Res {
    if f(i, "X") != 0 || f(i, "WriteCC") != 0 {
        return Err("SHL with .X or the condition code");
    }
    let mut p = with(
        inst(i, "SHF"),
        &["L", "U32", if f(i, "M") != 0 { "W" } else { "" }],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(reg(RZ));
    Ok(p)
}

/// `SHR`: SM86 `SHF.R.U32.HI` (or `.S32` when signed) with RZ below the
/// source, `.W` when the count wraps; the extended, bit reversed and
/// condition code forms stop.
fn shr(i: &Inst) -> Res {
    if f(i, "XMode") != 0 || f(i, "Brev") != 0 || f(i, "WriteCC") != 0 {
        return Err("SHR with .X, .BREV or the condition code");
    }
    let ty = if f(i, "Signed") != 0 { "S32" } else { "U32" };
    let mut p = with(
        inst(i, "SHF"),
        &["R", ty, if f(i, "M") != 0 { "W" } else { "" }, "HI"],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(RZ));
    p.ops.push(int_b(i)?);
    p.ops.push(reg(f(i, "SrcA")));
    Ok(p)
}

/// The `LOP3` lookup table of `op` (0 AND, 1 OR, 2 XOR, 3 pass B) over
/// the sources `a`, `b` (0xf0 and 0xcc), each inverted when asked.
fn lop_lut(op: u64, neg_a: bool, neg_b: bool) -> u64 {
    let mut lut = 0;
    for k in 0..8u64 {
        let a = (k >> 2 & 1 != 0) != neg_a;
        let b = (k >> 1 & 1 != 0) != neg_b;
        let r = match op {
            0 => a && b,
            1 => a || b,
            2 => a != b,
            _ => b,
        };
        lut |= u64::from(r) << k;
    }
    lut
}

/// `LOP` and `LOP32I`: SM86 `LOP3.LUT` over the two sources and RZ, the
/// table of the operation with the sources' inversions. A predicate result,
/// the extended form and the condition code stop.
fn lop(i: &Inst) -> Res {
    let (op, na, nb) = (
        i.get("Lop").or_else(|| i.get("LogicOp")).unwrap_or(0),
        f(i, "NegA") != 0,
        f(i, "NegB") != 0,
    );
    // PredicateOp: 0 none, 1 true, 2 zero, 3 not zero, written to DestPred (PT: not written). The not-zero form is
    // LOP3's own predicate output; the others stop.
    let po = if i.enc.src == Src::Imm32 {
        0
    } else {
        f(i, "PredicateOp")
    };
    let dest_pred = f(i, "DestPred");
    let pd = match (po, dest_pred) {
        (0, _) | (_, 7) => None,
        (3, d) => Some(d),
        _ => return Err("LOP with a predicate result other than not-zero"),
    };
    if f(i, "X") != 0 || f(i, "WriteCC") != 0 {
        return Err("LOP with .X or the condition code");
    }
    let mut p = with(inst(i, "LOP3"), &["LUT"]);
    if let Some(d) = pd {
        p.ops.push(pred(d, false));
    }
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(int_b(i)?);
    p.ops.push(reg(RZ));
    p.ops.push(Operand::Hex(lop_lut(op, na, nb)));
    p.ops.push(pred(PT, true));
    Ok(p)
}

/// The special registers `S2R` reads that a draw gives a fixed value: the
/// W scale factors (1.0 unless the viewport scales W, which no NVN call of
/// this runtime sets), read only by the cull pass of a vertex program.
const WSCALE_XY: u64 = 30;
const WSCALE_Z: u64 = 31;

/// `SR_Y_DIRECTION`, 1.0 or -1.0 by the draw's window origin (envydis's special register 0x12).
const Y_DIRECTION_SR: u64 = 0x12;

/// The SM86 name of a shared Maxwell special register: graphics invocation identifiers, the lane, the thread
/// and workgroup ids, and the lane masks. A warp is 32 lanes on both, so the lane id and masks are the same bits.
/// `SR_THREAD_KILL` (19, Ryujinx's `ThreadKill`) is all ones in a helper invocation and zero elsewhere.
fn sreg86(n: u64) -> Option<&'static str> {
    Some(match n {
        0 => "SR_LANEID",
        17 => "SR_INVOCATION_ID",
        29 => "SR_INVOCATION_INFO",
        33 => "SR_TID.X",
        34 => "SR_TID.Y",
        35 => "SR_TID.Z",
        37 => "SR_CTAID.X",
        38 => "SR_CTAID.Y",
        39 => "SR_CTAID.Z",
        56 => "SR_EQMASK",
        57 => "SR_LTMASK",
        58 => "SR_LEMASK",
        59 => "SR_GTMASK",
        60 => "SR_GEMASK",
        19 => "SR_THREAD_KILL",
        _ => return None,
    })
}

/// `S2R` and `CS2R` of a W scale factor: `MOV` of 1.0; of `SR_Y_DIRECTION` the pseudo-instruction `S2R.YDIR` (see
/// `relift_gpu_nv::translate::pseudo::Y_DIRECTION`); of the lane, thread and workgroup ids and the lane masks
/// SM86 `S2R` of the same register ([`sreg86`]). Other registers stop.
fn s2r(i: &Inst) -> Res {
    let name = match (i.enc.op, f(i, "SReg")) {
        (Op::Cs2r, 0x50) => Some("SR_CLOCKLO"),
        (Op::Cs2r, 0x51) => Some("SR_CLOCKHI"),
        (Op::Cs2r, 0x52 | 0x53) => return Err("CS2R GLOBALTIMER requires device-wide nanoseconds"),
        (_, sr) => sreg86(sr),
    };
    if let Some(name) = name {
        let mut p = inst(i, "S2R");
        p.ops.push(reg(f(i, "Dest")));
        p.ops.push(Operand::Sym(name.into()));
        return Ok(p);
    }
    if f(i, "SReg") == Y_DIRECTION_SR {
        let mut p = with(
            inst(i, "S2R"),
            &[relift_gpu_nv::translate::pseudo::Y_DIRECTION],
        );
        p.ops.push(reg(f(i, "Dest")));
        return Ok(p);
    }
    match f(i, "SReg") {
        15 => return Err("S2R SR_ORDERING_TICKET outside a recognised ordered pixel lock"),
        28 => return Err("S2R SR_AFFINITY outside a recognised ordered pixel lock"),
        _ => {}
    }
    if !matches!(f(i, "SReg"), WSCALE_XY | WSCALE_Z) {
        if i.enc.op == Op::Cs2r {
            return Err("CS2R of a counter or unmodeled special register");
        }
        return Err("S2R of a special register no draw value is known for");
    }
    let mut p = inst(i, "MOV");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(Operand::Hex(0x3f80_0000));
    Ok(p)
}

/// `FCMP Rd, A, B, C`: the pseudo-instruction `FCMP.cmp[.FTZ] Rd, A, B, C` (see
/// `relift_gpu_nv::translate::pseudo::FCMP`): `Rd = A` where `C cmp 0.0` holds, else `B`. The forms as Ryujinx's
/// FcmpR, FcmpI (B the Imm20 float), FcmpC (B the constant) and FcmpRc (B the register SrcC, C the constant) read
/// them; envydis's operands agree (gm107.c: REG_39 or the constant last).
fn fcmp(i: &Inst) -> Res {
    let (b, c) = if i.enc.src == Src::RegCBuf {
        (reg(f(i, "SrcC")), cbuf_of(i, false, false)?)
    } else {
        (src_b(i, false, false)?, reg(f(i, "SrcC")))
    };
    let ftz = if f(i, "Ftz") != 0 { "FTZ" } else { "" };
    let mut p = with(inst(i, FCMP_OP), &[FCMP[f(i, "FComp") as usize & 15], ftz]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(b);
    p.ops.push(c);
    Ok(p)
}

/// `ICMP Rd, A, B, C`: the pseudo-instruction `ICMP.cmp[.U32] Rd, A, B, C` (see
/// `relift_gpu_nv::translate::pseudo::ICMP`): `Rd = A` where `C cmp 0` holds, else `B`. The forms as Ryujinx's
/// IcmpR, IcmpI (B the Imm20 sign extended), IcmpC (B the constant) and IcmpRc (B the register SrcC, C the
/// constant) read them.
fn icmp(i: &Inst) -> Res {
    let (b, c) = if i.enc.src == Src::RegCBuf {
        (reg(f(i, "SrcC")), cbuf_of(i, false, false)?)
    } else {
        (int_b(i)?, reg(f(i, "SrcC")))
    };
    let unsigned = if f(i, "Signed") != 0 { "" } else { "U32" };
    let mut p = with(
        inst(i, ICMP_OP),
        &[ICMP[f(i, "IComp") as usize & 7], unsigned],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(b);
    p.ops.push(c);
    Ok(p)
}

/// The pseudo-instruction type name of a Maxwell `ISrcDstFmt` (bit 2 signed, bits 0 and 1 the size: 8, 16, 32).
fn i2i_ty(v: u64) -> Option<&'static str> {
    Some(match v {
        0 => "U8",
        1 => "U16",
        2 => "U32",
        4 => "S8",
        5 => "S16",
        6 => "S32",
        _ => return None,
    })
}

/// `I2I`: the pseudo-instruction `I2I.MAXWELL.<dst>.<src>` (see `relift_gpu_nv::translate::pseudo::I2I_MAXWELL`),
/// in the cases whose result is settled: Ryujinx's EmitI2I extracts the selected byte or half (ByteSel times 8
/// bits, nouveau's `emitI2I` sub-op field 41), takes its wrapping absolute value and negation, and with `.SAT`
/// clamps it to the destination type by the destination's signedness; it writes the 32-bit value whole. So a
/// narrower destination without `.SAT` (whose upper bits Ryujinx and the hardware may disagree on), `.SAT` between
/// a signed and an unsigned type (Ryujinx clamps a negative source as a large unsigned one), a 16-bit source with
/// an odd byte selection and a selection of a 32-bit source or an immediate stop. `.CC` writes the zero and sign
/// flags of the result (Ryujinx's `SetZnFlags`; nouveau's `emitCC` bit 47).
fn i2i(i: &Inst, fl: Option<&Flow>) -> Res {
    let (Some(dst), Some(src)) = (i2i_ty(f(i, "IDstFmt")), i2i_ty(f(i, "ISrcFmt"))) else {
        return Err("I2I of a 64-bit or invalid type");
    };
    let sat = f(i, "Sat") != 0;
    let (dsz, ssz) = (f(i, "IDstFmt") & 3, f(i, "ISrcFmt") & 3);
    let (dsig, ssig) = (f(i, "IDstFmt") & 4 != 0, f(i, "ISrcFmt") & 4 != 0);
    if dsz != 2 && !sat {
        return Err("I2I to an 8 or 16-bit type without .SAT");
    }
    if sat && dsig != ssig {
        return Err("I2I.SAT between a signed and an unsigned type");
    }
    let sel = f(i, "ByteSel");
    let swz = match (ssz, sel) {
        (_, 0) => None,
        (0, s) => Some(relift_gpu_nv::Swz::B(s as u8)),
        (1, 2) => Some(relift_gpu_nv::Swz::H(1)),
        _ => return Err("I2I with a byte selection its source size does not have"),
    };
    let b = match (int_b(i)?, swz) {
        (b, None) => b,
        (Operand::Reg(n, mut m), Some(s)) => {
            m.swz = s;
            Operand::Reg(n, m)
        }
        (
            Operand::CBuf {
                bank,
                index,
                offset,
                mut mods,
                space,
            },
            Some(s),
        ) => {
            mods.swz = s;
            Operand::CBuf {
                bank,
                index,
                offset,
                mods,
                space,
            }
        }
        _ => return Err("I2I of a selected byte of an immediate"),
    };
    let mask = cc_zero(i, fl)?;
    let mut p = with(
        inst(i, "I2I"),
        &[
            I2I_MAXWELL,
            dst,
            src,
            if sat { "SAT" } else { "" },
            if f(i, "AbsB") != 0 { I2F_IABS } else { "" },
            if f(i, "NegB") != 0 { I2F_INEG } else { "" },
        ],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(b);
    if let Some(mask) = mask {
        p.mods.push(CC_ZERO);
        p.ops.push(Operand::Hex(u64::from(mask)));
    }
    Ok(p)
}

/// `IADD3`: SM86 `IADD3 Rd, A, B, C` (with `PT` carry outs) of the same negated sources when the sum is plain, as
/// Ryujinx's EmitIadd3 adds them; the right or left shift of A + B by 16 (`Lrs`) and the half selections of the
/// register form (`Apart`, `Bpart`, `Cpart`: whole, low half, high half, zero-extended) are the pseudo-instruction
/// `IADD3` with `RS`, `LS` and `xH0`, `xH1` (see `relift_gpu_nv::translate::pseudo::IADD3_MODS`). envydis's
/// operands agree (gm107.c `iadd3`: rs/ls bits 37 and 38, h0/h1 per source). `.X` and the condition code stop.
fn iadd3(i: &Inst) -> Lowered {
    if f(i, "X") != 0 || f(i, "WriteCC") != 0 {
        return Lowered::Stop("IADD3 with .X or the condition code");
    }
    let b = match int_b(i) {
        Ok(b) => b,
        Err(e) => return Lowered::Stop(e),
    };
    let mut mods: Vec<&'static str> = Vec::new();
    match f(i, "Lrs") {
        0 => {}
        1 => mods.push("RS"),
        2 => mods.push("LS"),
        _ => return Lowered::Stop("IADD3 with an invalid shift mode"),
    }
    for (field, lo, hi) in [
        ("Apart", "AH0", "AH1"),
        ("Bpart", "BH0", "BH1"),
        ("Cpart", "CH0", "CH1"),
    ] {
        match f(i, field) {
            0 => {}
            1 => mods.push(lo),
            2 => mods.push(hi),
            _ => return Lowered::Stop("IADD3 with an invalid half selection"),
        }
    }
    let mut p = with(inst(i, "IADD3"), &mods);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg_m(f(i, "SrcA"), f(i, "NegA") != 0, false));
    p.ops.push(negated(b, f(i, "NegB") != 0));
    p.ops.push(reg_m(f(i, "SrcC"), f(i, "NegC") != 0, false));
    if mods.is_empty() {
        Lowered::Exact(carry_out(p, PT as u8))
    } else {
        Lowered::Pseudo(p)
    }
}

/// `CSETP Pd, Pd2, CC.test, Ps`: the pseudo-instruction `PSETP.AND.bop Pd, Pd2, T, PT, Ps` with the test's
/// predicate T (see `flow::cc_read`): `Pd = T bop Ps`, `Pd2 = !T bop Ps`, as Ryujinx's Csetp combines
/// `GetCondition` and its negation with the source predicate. `.CC` stops.
fn cset(i: &Inst) -> Res {
    let pair = i.op() == Op::Csetp;
    if f(i, "WriteCC") != 0 {
        return Err(if pair {
            "CSETP that writes the condition code"
        } else {
            "CSET that writes the condition code"
        });
    }
    let Some(bop) = BOOL.get(f(i, "Bop") as usize) else {
        return Err(if pair {
            "CSETP with an invalid boolean operation"
        } else {
            "CSET with an invalid boolean operation"
        });
    };
    let t = cc_cond(i)?.unwrap_or(pred(PT, false));
    let mut p = if pair {
        let mut p = with(inst(i, "PSETP"), &["AND", bop]);
        p.ops.push(pred(f(i, "DestPred"), false));
        p.ops.push(pred(f(i, "DestPredInv"), false));
        p
    } else {
        let bf = if f(i, "BVal") != 0 { "BF" } else { "" };
        let mut p = with(inst(i, "PSET"), &[bf, "AND", bop]);
        p.ops.push(reg(f(i, "Dest")));
        p
    };
    p.ops.push(t);
    p.ops.push(pred(PT, false));
    p.ops.push(src_pred(i));
    Ok(p)
}

/// `LDL Rd, [Ra+imm]` and `STL [Ra+imm], Rd`: SM86 `LDL` and `STL` of the same size at the same thread-local
/// byte address (Ra, RZ for none, plus Imm24 sign-extended), as Ryujinx's EmitLdl and EmitStl read and write local
/// memory; the cache operation (`.LU`, `.CI`, `.CV`, `.CG`, `.WT`) orders nothing another invocation sees.
fn local(i: &Inst, store: bool) -> Res {
    let size = ls_size(f(i, "LsSize"))?;
    let ra = f(i, "SrcA");
    let v = f(i, "Imm24");
    let off = if v & 0x80_0000 != 0 {
        v as i64 - 0x100_0000
    } else {
        v as i64
    };
    let addr = match (ra, off) {
        (RZ, o) if o < 0 => return Err("local access at a negative address"),
        (RZ, o) => format!("[{o:#x}]"),
        (r, 0) => format!("[R{r}]"),
        (r, o) if o < 0 => format!("[R{r}-{:#x}]", -o),
        (r, o) => format!("[R{r}+{o:#x}]"),
    };
    let mut p = with(inst(i, if store { "STL" } else { "LDL" }), &[size]);
    if store {
        p.ops.push(Operand::Sym(addr));
        p.ops.push(reg(f(i, "Dest")));
    } else {
        p.ops.push(reg(f(i, "Dest")));
        p.ops.push(Operand::Sym(addr));
    }
    Ok(p)
}

/// A scratch (local or shared) byte address `[Ra+off]` in SM86's spelling, RZ for no register; `None` for a
/// negative address with no register.
fn scratch_addr(ra: u64, off: i64) -> Option<String> {
    Some(match (ra, off) {
        (RZ, o) if o < 0 => return None,
        (RZ, o) => format!("[{o:#x}]"),
        (r, 0) => format!("[R{r}]"),
        (r, o) if o < 0 => format!("[R{r}-{:#x}]", -o),
        (r, o) => format!("[R{r}+{o:#x}]"),
    })
}

/// `v`, `bits` wide, sign-extended.
fn sext(v: u64, bits: u32) -> i64 {
    let s = 64 - bits;
    ((v << s) as i64) >> s
}

/// `VOTE.mode Rd, Pd, Ps`: SM86 `VOTE` of the same mode (ALL, ANY, EQ) and operands. Ryujinx's Vote writes the
/// vote of the (possibly inverted) source predicate over the warp's active lanes to `VpDest` and their ballot to
/// `Dest` (RZ for none); envydis's `vote` prints the same fields (mode at 48, REG_00, PRED45, pred39), and SM86
/// VOTE reads them so too. A warp is 32 lanes on both.
fn vote(i: &Inst) -> Res {
    let mode = match f(i, "VoteMode") {
        0 => "ALL",
        1 => "ANY",
        2 => "EQ",
        _ => return Err("VOTE with an invalid mode"),
    };
    let mut p = with(inst(i, "VOTE"), &[mode]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(pred(f(i, "VpDest"), false));
    p.ops.push(pred(f(i, "SrcPred"), f(i, "SrcPredInv") != 0));
    Ok(p)
}

/// The integer source of `FLO` and `POPC`: register, Imm20 sign-extended or constant, inverted with `NegB`
/// (bit 40: envydis's `inv`, nouveau's `emitINV(0x28)`, Ryujinx's `BitwiseNot`).
fn inverted_b(i: &Inst) -> Result<Operand, &'static str> {
    let inv = f(i, "NegB") != 0;
    Ok(match int_b(i)? {
        Operand::Reg(n, m) => Operand::Reg(n, RegMods { not: inv, ..m }),
        Operand::Hex(v) if inv => Operand::Hex(!v & 0xffff_ffff),
        Operand::CBuf {
            bank,
            index,
            offset,
            mods,
            space,
        } => Operand::CBuf {
            bank,
            index,
            offset,
            mods: RegMods { not: inv, ..mods },
            space,
        },
        o => o,
    })
}

/// `FLO Rd, B`: SM86 `FLO` of the same signedness and `.SH`. Ryujinx's EmitFlo gives the index of the most
/// significant set bit (signed: of the first bit that differs from the sign, GLSL's findMSB) and 0xffffffff for
/// none, and with `.SH` 31 less it (FindLSB of the reversed bits), as the SM86 translator's FLO. `.SH` of a signed
/// source (Ryujinx ignores the sign there) and `.CC` stop.
fn flo(i: &Inst) -> Res {
    if f(i, "WriteCC") != 0 {
        return Err("FLO with the condition code");
    }
    let signed = f(i, "Signed") != 0;
    let sh = f(i, "Sh") != 0;
    if signed && sh {
        return Err("FLO.SH of a signed source");
    }
    let mut p = with(
        inst(i, "FLO"),
        &[if signed { "" } else { "U32" }, if sh { "SH" } else { "" }],
    );
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(inverted_b(i)?);
    Ok(p)
}

/// `POPC Rd, B`: SM86 `POPC` of the same (possibly inverted) source, Ryujinx's EmitPopc (bit count of B, of ~B
/// with `NegB`).
fn popc(i: &Inst) -> Res {
    let mut p = inst(i, "POPC");
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(inverted_b(i)?);
    Ok(p)
}

/// `LDS Rd, [Ra+imm]` and `STS [Ra+imm], Rd`: SM86 `LDS` and `STS` of the same size (U8, S8, U16, S16, 32, 64,
/// 128 bits) at the same shared byte address, Ra (RZ for none) plus Imm24 sign-extended, as Ryujinx's EmitLoad and
/// EmitStore read and write shared memory. `LDS.U` (bit 44, envydis's `u`) is a hint of a warp-uniform address
/// that Ryujinx does not read; it changes no value.
fn shared(i: &Inst, store: bool) -> Res {
    let size = ls_size(f(i, "LsSize"))?;
    let Some(addr) = scratch_addr(f(i, "SrcA"), sext(f(i, "Imm24"), 24)) else {
        return Err("shared access at a negative address");
    };
    let mut p = with(inst(i, if store { "STS" } else { "LDS" }), &[size]);
    if store {
        p.ops.push(Operand::Sym(addr));
        p.ops.push(reg(f(i, "Dest")));
    } else {
        p.ops.push(reg(f(i, "Dest")));
        p.ops.push(Operand::Sym(addr));
    }
    Ok(p)
}

/// SM86's name of a Maxwell atomic operation (Ryujinx's `AtomOp`, nouveau's `NV50_IR_SUBOP_ATOM_*` numbers):
/// ADD, MIN, MAX, INC, DEC, AND, OR, XOR, EXCH. `SAFEADD` (10) and the unnamed codes stop.
fn atom_op(v: u64) -> Result<&'static str, &'static str> {
    Ok(match v {
        0 => "ADD",
        1 => "MIN",
        2 => "MAX",
        3 => "INC",
        4 => "DEC",
        5 => "AND",
        6 => "OR",
        7 => "XOR",
        8 => "EXCH",
        _ => return Err("an atomic operation SM86 does not have (SAFEADD or an unnamed code)"),
    })
}

/// SM86's type modifier of a Maxwell global atomic's `AtomSize` (Ryujinx's names; nouveau's `emitATOM` numbers
/// U32 0, S32 1, U64 2, F32 3, S64 5 the same): none, S32, 64, F32.FTZ.RN, S64, with the operations each type
/// has in PTX's `atom` (INC and DEC only on 32-bit words, the float only ADD). Type 4 is F16x2 to Ryujinx and
/// B128 to nouveau: it stops.
fn atom_type(size: u64, op: &str) -> Result<&'static str, &'static str> {
    let ty = match size {
        0 => "",
        1 => "S32",
        2 => "64",
        3 => "F32.FTZ.RN",
        5 => "S64",
        _ => return Err("an atomic type the sources disagree on (F16x2 or B128)"),
    };
    match (ty, op) {
        ("F32.FTZ.RN", "ADD") => Ok(ty),
        ("F32.FTZ.RN", _) => Err("a float atomic other than ADD"),
        ("64" | "S64", "INC" | "DEC") => Err("a 64-bit atomic INC or DEC"),
        _ => Ok(ty),
    }
}

/// The SM86 address `[Ra.64+off]` of a Maxwell global atomic: a 64-bit register pair (`.E`) plus `off`. A 32-bit
/// address and an RZ base stop.
fn atom_addr(i: &Inst, off: i64) -> Result<Operand, &'static str> {
    if f(i, "E") == 0 {
        return Err("global atomic through a 32-bit address");
    }
    let ra = f(i, "SrcA");
    if ra == RZ {
        return Err("global atomic at an absolute address");
    }
    Ok(Operand::Sym(match off {
        0 => format!("[R{ra}.64]"),
        o if o < 0 => format!("[R{ra}.64-{:#x}]", -o),
        o => format!("[R{ra}.64+{o:#x}]"),
    }))
}

/// `ATOM.E.op.type Rd, [Ra+imm], Rb`: SM86 `ATOMG.E.op.type.STRONG.GPU PT, Rd, [Ra.64+imm], Rb`. Ryujinx's Atom
/// applies the operation to the word at the 64-bit address plus Imm20 sign-extended and returns the old value;
/// nouveau's `emitATOM` and envydis's `atom` name the same fields. Both run at device scope (the translator's
/// global atomics). PTX's `atom` defines each operation the same on both (INC: old >= b ? 0 : old + 1, DEC:
/// old == 0 || old > b ? b : old - 1).
fn atom(i: &Inst) -> Res {
    let op = atom_op(f(i, "Op"))?;
    let ty = atom_type(f(i, "Size"), op)?;
    let mut p = with(inst(i, "ATOMG"), &["E", op, ty, "STRONG.GPU"]);
    p.ops.push(pred(PT, false));
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(atom_addr(i, sext(f(i, "Imm20"), 20))?);
    p.ops.push(reg(f(i, "SrcB")));
    Ok(p)
}

/// SM53 ptxas emits a packed comparator then replacement for `atom.cas`,
/// and uses Rd directly as the old value. Even a literal zero is packed:
/// NAK's SM50 encoder warns that the separate RZ modes are unreliable.
fn cas(i: &Inst) -> Res {
    if f(i, "BcRz") != 0 || f(i, "AtomsBcRz") != 0 {
        return Err("CAS without a packed operand pair");
    }
    let rd = f(i, "Dest");
    let rb = f(i, "SrcB");
    let (mut p, words) = if i.op() == Op::AtomCas {
        if f(i, "SrcA") == RZ - 1 {
            return Err("CAS address pair past R254");
        }
        let wide = i.word & (1 << 49) != 0;
        let ty = if wide { "64" } else { "" };
        let mut p = with(inst(i, "ATOMG"), &["E", "CAS", ty, "STRONG.GPU"]);
        p.ops.push(pred(PT, false));
        p.ops.push(reg(rd));
        p.ops.push(atom_addr(i, sext(i.word >> 28, 20))?);
        (p, if wide { 2 } else { 1 })
    } else {
        match (i.word >> 52) & 7 {
            4 => {}
            5 => return Err("a 64-bit shared atomic"),
            0..=3 => return Err("ATOMS.CAST or CAST.SPIN"),
            _ => return Err("generic ATOM, not shared CAS"),
        }
        let addr = scratch_addr(f(i, "SrcA"), 4 * sext(i.word >> 30, 22))
            .ok_or("shared CAS at a negative address")?;
        let mut p = with(inst(i, "ATOMS"), &["CAS"]);
        p.ops.push(reg(rd));
        p.ops.push(Operand::Sym(addr));
        (p, 1)
    };
    if rb + 2 * words > RZ || (rd != RZ && rd + words > RZ) {
        return Err("CAS register tuple past R254");
    }
    p.ops.push(reg(rb));
    p.ops.push(reg(rb + words));
    Ok(p)
}

/// `RED.E.op.type [Ra+imm], Rb`: SM86 `RED.E.op.type.STRONG.GPU [Ra.64+imm], Rb`, the atomic without its result
/// (Ryujinx's Red; nouveau's `emitRED`: operation at 23, type at 20, data register at 0, as Ryujinx's fields).
/// Ryujinx adds Imm20 unsigned where Atom sign-extends it, so an offset with bit 19 set stops.
fn red(i: &Inst) -> Res {
    let op = atom_op(f(i, "RedOp"))?;
    let ty = atom_type(f(i, "RedSize"), op)?;
    let imm = f(i, "Imm20");
    if imm & 0x8_0000 != 0 {
        return Err("RED with an offset the sources read differently (bit 19 set)");
    }
    let mut p = with(inst(i, "RED"), &["E", op, ty, "STRONG.GPU"]);
    p.ops.push(atom_addr(i, imm as i64)?);
    p.ops.push(reg(f(i, "SrcB")));
    Ok(p)
}

/// `ATOMS.op.type Rd, [Ra+imm], Rb`: SM86 `ATOMS.op.type Rd, [Ra+imm*4], Rb`. Ryujinx's Atoms addresses the shared
/// word at Ra plus Imm22 words (sign-extended; nouveau's `emitADDR(0x08, 0x1e, 22, 2)` stores the byte offset
/// shifted right 2) and applies the operation at workgroup scope, as the translator's ATOMS does. The 64-bit
/// types stop (the translator has no 64-bit shared atomic).
fn atoms(i: &Inst) -> Res {
    let op = atom_op(f(i, "AtomOp"))?;
    let ty = match f(i, "AtomsSize") {
        0 => "",
        1 => "S32",
        _ => return Err("a 64-bit shared atomic"),
    };
    let Some(addr) = scratch_addr(f(i, "SrcA"), 4 * sext(f(i, "Imm22"), 22)) else {
        return Err("shared atomic at a negative address");
    };
    let mut p = with(inst(i, "ATOMS"), &[op, ty]);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(Operand::Sym(addr));
    p.ops.push(reg(f(i, "SrcB")));
    Ok(p)
}

/// Plain B2R takes an eight-bit selector. R2B uses a four-bit name in
/// every mode; WARP and RESULT reads have no index (SM53 nvdisasm).
fn bar_state(i: &Inst) -> Res {
    let mode = match f(i, "Mode") {
        0 => "",
        1 => "RESULT",
        2 => "WARP",
        _ => return Err("reserved barrier transfer mode"),
    };
    if i.op() == Op::R2b {
        let mut p = with(inst(i, "MXR2B"), &[mode]);
        p.ops
            .extend([Operand::Hex(f(i, "Name")), reg(f(i, "SrcB"))]);
        return Ok(p);
    }
    let mut p = with(inst(i, "MXB2R"), &[mode]);
    p.ops.push(reg(f(i, "Dest")));
    if mode.is_empty() {
        p.ops.push(Operand::Hex(f(i, "SrcA")));
    } else if f(i, "SrcA") != RZ {
        return Err("B2R.WARP with an explicit selector");
    }
    Ok(p)
}

/// SM53 B2R.RESULT has no barrier ID. The value is the last reduction's
/// result, not a snapshot of a named barrier or the warp arrival mask.
fn b2r(i: &Inst) -> Res {
    if f(i, "Mode") != 1 || f(i, "SrcA") != RZ {
        return Err("B2R without the reduction-result selector");
    }
    let mut p = with(inst(i, "B2R"), &["RESULT"]);
    p.ops.push(reg(f(i, "Dest")));
    if f(i, "DestPred") != PT {
        p.ops.push(pred(f(i, "DestPred"), false));
    }
    Ok(p)
}

/// `BAR.SYNC a`: SM86 `BAR.SYNC a`, a barrier of the whole workgroup (Ryujinx's Bar; the translator's BAR). The
/// barrier id is the immediate at 8 when bit 44 is set (Ryujinx's AFixBar, envydis's `U08_08`), else the register
/// SrcA; the thread count is the immediate at 20 when bit 43 is set (BFixBar, envydis's `U12_20`), else the
/// register there, RZ for none. envydis's `sync` is BarOp 0 with bit 39 set, which the source predicate PT gives.
/// `BAR.RED` uses the immediate zero count for a whole workgroup and reduces
/// the source predicate; `B2R.RESULT` retrieves its result later.
fn bar(i: &Inst) -> Res {
    if f(i, "BarOp") == 2 {
        if f(i, "AFixBar") == 0 || f(i, "SrcA") >= 16 {
            return Err("BAR.RED without an immediate barrier ID in 0..16");
        }
        if f(i, "BFixBar") == 0 || f(i, "Imm12") != 0 {
            return Err("BAR.RED without a zero immediate thread count");
        }
        let kind = match f(i, "BarRedOp") {
            0 => "RED.POPC",
            1 => "RED.AND",
            2 => "RED.OR",
            _ => return Err("reserved BAR.RED operation"),
        };
        let mut p = with(inst(i, "BAR"), &[kind]);
        p.ops.extend([Operand::Hex(f(i, "SrcA")), src_pred(i)]);
        return Ok(p);
    }
    if f(i, "BarOp") != 0 || f(i, "BarRedOp") != 0 {
        return Err("BAR other than SYNC");
    }
    if f(i, "SrcPred") != PT || f(i, "SrcPredInv") != 0 {
        return Err("BAR with a source predicate");
    }
    if f(i, "BFixBar") != 0 || (f(i, "Imm12") & 0xff) != RZ {
        return Err("BAR with a thread count");
    }
    let mut p = with(inst(i, "BAR"), &["SYNC"]);
    p.ops.push(if f(i, "AFixBar") != 0 {
        Operand::Hex(f(i, "SrcA"))
    } else {
        reg(f(i, "SrcA"))
    });
    Ok(p)
}

/// `MEMBAR.scope`: SM86 `MEMBAR` of the same scope (CTA, GL as GPU, SYS, VC), an acquire-release fence as
/// Ryujinx's Membar (GroupMemoryBarrier for CTA, MemoryBarrier otherwise). An invalidation (`Ivall`) stops.
fn membar(i: &Inst) -> Res {
    if f(i, "Ivall") != 0 {
        return Err("MEMBAR with a cache invalidation");
    }
    let scope = match f(i, "Membar") {
        0 => "CTA",
        1 => "GPU",
        2 => "SYS",
        _ => "VC",
    };
    Ok(with(inst(i, "MEMBAR"), &[scope]))
}

/// `VMNMX Rd, A, B, C`: the pseudo-instruction `VMNMX Rd, A, B, C, asel, bsel, op, flags` (see
/// `relift_gpu_nv::translate::pseudo::VMNMX`): Ryujinx's Vmnmx extends the selected byte, half or word of A and of
/// B (BVideo: the register, else Imm16, sign-extended where B's select is signed), takes their maximum with
/// bit 56 (Ryujinx's `Mn`; set gives the maximum) or minimum, then applies the secondary operation with C (ACC,
/// MIN, MAX, signed by DFormat, or a merge into C). `flags` bit 0 is the maximum, bit 1 DFormat. A and B of
/// different signedness (Ryujinx's own reasoning there is unchecked), `.SAT`, `.CC` and the eighth secondary
/// operation stop. INFERRED from Ryujinx: envydis names the selects and secondary operations but not bit 56.
fn vmnmx(i: &Inst) -> Res {
    if f(i, "Sat") != 0 || f(i, "WriteCC") != 0 {
        return Err("VMNMX with .SAT or the condition code");
    }
    let (asel, bsel, vop) = (f(i, "ASelect"), f(i, "BSelect"), f(i, "VideoOp"));
    if asel & 8 != bsel & 8 {
        return Err("VMNMX of a signed and an unsigned operand");
    }
    if vop > 6 {
        return Err("VMNMX with an unnamed secondary operation");
    }
    if matches!(asel & 7, 7) || matches!(bsel & 7, 7) {
        return Err("VMNMX with an invalid select");
    }
    let b = if f(i, "BVideo") != 0 {
        reg(f(i, "SrcB"))
    } else {
        let v = f(i, "Imm16");
        Operand::Hex(if bsel & 8 != 0 {
            (sext(v, 16) as u64) & 0xffff_ffff
        } else {
            v
        })
    };
    let flags = u64::from(f(i, "Mn") != 0) | (u64::from(f(i, "DFormat") != 0) << 1);
    let mut p = inst(i, VMNMX);
    p.ops.push(reg(f(i, "Dest")));
    p.ops.push(reg(f(i, "SrcA")));
    p.ops.push(b);
    p.ops.push(reg(f(i, "SrcC")));
    p.ops.push(Operand::Hex(asel));
    p.ops.push(Operand::Hex(if f(i, "BVideo") != 0 {
        bsel
    } else {
        6 | (bsel & 8)
    }));
    p.ops.push(Operand::Hex(vop));
    p.ops.push(Operand::Hex(flags));
    Ok(p)
}
