//! Pseudo-instructions: instructions of another GPU that no SM86 form
//! matches, which a front end puts in [`Program::code`] (see
//! `relift-gpu-sm53`'s lowering table). Each reads only its decoded
//! operands and is told apart from every SM86 instruction by a modifier no
//! SM86 form has.
//!
//! [`Program::code`]: crate::program::Program::code

use super::float::Round;
use super::{Ctx, Res, bad};
use crate::{Inst, Operand};

/// The modifier of Maxwell's `IPA.MUL`.
pub const IPA_MUL: &str = "MUL";

/// The modifier of a Maxwell `IPA` that saturates its result.
pub const IPA_SAT: &str = "SAT";

/// The modifier of a Maxwell `MUFU` that saturates its result.
pub const MUFU_SAT: &str = "SAT";

/// Maxwell's `RRO.SINCOS`, the range reduction before `MUFU.SIN` and
/// `MUFU.COS`.
pub const RRO_SINCOS: &str = "SINCOS";

/// Maxwell's `RRO.EX2`, the range reduction before `MUFU.EX2`.
pub const RRO_EX2: &str = "EX2";

/// The modifier of a Maxwell `I2F` that converts the absolute value of its
/// integer source.
pub const I2F_IABS: &str = "IABS";

/// The modifier of a Maxwell `I2F` that converts the negation of its
/// integer source (after `IABS` when both are set).
pub const I2F_INEG: &str = "INEG";

/// Maxwell's `XMAD`, a 16 by 16 bit multiply and a 32-bit add (see
/// [`xmad`]); its modifiers are [`XMAD_MODS`].
pub const XMAD: &str = "XMAD";

/// BPT.TRAP.MXFAULT pc, word: also report this Maxwell fault to the runtime.
pub const MXFAULT: &str = "MXFAULT";

/// `MXLOCK.BEGIN` and `MXLOCK.END`: where a fragment program's Maxwell
/// ordered pixel lock (the ordering ticket spin lock the SM53 lowering
/// recognises) is taken and given back. Each appears once, `BEGIN` first,
/// on every path through the program; between them each pixel's
/// invocations run one at a time in primitive order.
pub const MXLOCK: &str = "MXLOCK";
/// See [`MXLOCK`].
pub const MXLOCK_BEGIN: &str = "BEGIN";
/// See [`MXLOCK`].
pub const MXLOCK_END: &str = "END";

/// The modifiers of [`XMAD`]: signed A and B halves, the high half of A
/// and of B, the product shifted left 16 bits, the result's high half
/// replaced by B's low half, and the C modes (none is the whole C).
pub const XMAD_MODS: [&str; 10] = [
    "ASIGNED", "BSIGNED", "H1A", "H1B", "PSL", "MRG", "CLO", "CHI", "CSFU", "CBCC",
];

/// One turn per radian, `1 / (2 pi)` as a single-precision number.
const TURNS_PER_RADIAN: u32 = 0x3e22_f983;

pub(crate) fn inst(c: &mut Ctx, i: &Inst) -> Option<Res<()>> {
    if i.mnemonic == "MOV" && i.has("LMEMBASE") {
        let [Operand::Reg(dst, _), Operand::Reg(src, _)] = i.ops.as_slice() else {
            return Some(bad("MOV.LMEMBASE register transfer"));
        };
        c.inexact("LMEMBASE: opaque token transfer needs SM53 hardware confirmation".into());
        let value = c.load_reg(*src);
        c.store_reg(*dst, value);
        return Some(Ok(()));
    }
    if i.mnemonic == "IPA" && (i.has(IPA_MUL) || i.has(IPA_SAT)) {
        return Some(ipa(c, i));
    }
    if i.mnemonic == "MUFU" && i.has(MUFU_SAT) {
        return Some(mufu_sat(c, i));
    }
    if i.mnemonic == "RRO" {
        return Some(rro(c, i));
    }
    if i.mnemonic == "I2F" && (i.has(I2F_IABS) || i.has(I2F_INEG)) {
        return Some(i2f(c, i));
    }
    if i.mnemonic == "VMAD" && i.has(VIDEO_SEL) {
        return Some(vmad(c, i));
    }
    if matches!(
        i.mnemonic,
        "VABSDIFF4" | "VADD" | "VMAD" | "VSET" | "VABSDIFF" | "VSHL" | "VSHR"
    ) {
        return Some(video_word(c, i));
    }
    if i.mnemonic == "IMADSP" {
        return Some(imadsp(c, i));
    }
    if i.mnemonic == XMAD {
        return Some(xmad(c, i));
    }
    if i.mnemonic == FCMP {
        return Some(fcmp(c, i));
    }
    if i.mnemonic == ICMP {
        return Some(icmp(c, i));
    }
    if i.mnemonic == "S2R" && i.has(Y_DIRECTION) {
        return Some(y_direction(c, i));
    }
    if i.mnemonic == "I2I" && i.has(I2I_MAXWELL) {
        return Some(i2i(c, i));
    }
    if i.mnemonic == "IADD3" && i.has(IADD_FLAGS) {
        return Some(iadd_flags(c, i));
    }
    if i.mnemonic == VMNMX {
        return Some(vmnmx(c, i));
    }
    if i.mnemonic == VSETP {
        return Some(vsetp(c, i));
    }
    if i.mnemonic == "ISETP" && i.has(ISETP_CC) {
        return Some(isetp_cc(c, i));
    }
    if i.mnemonic == "IADD3" && i.mods.iter().any(|m| IADD3_MODS.contains(m)) {
        return Some(iadd3(c, i));
    }
    if matches!(i.mnemonic, "HADD2" | "HMUL2" | "HFMA2")
        && (i.has(HADD2_MRG_H0) || i.has(HADD2_MRG_H1))
    {
        return Some(half_merge(c, i));
    }
    if i.mnemonic == "FRND" && i.has(FRND_SAT) {
        return Some(frnd_sat(c, i));
    }
    None
}

/// Maxwell `XMAD Rd, A, B, C` as Ryujinx's `EmitXmad` computes it: the
/// selected 16-bit halves of A and B, each zero- or sign-extended,
/// multiplied (wrapping), shifted left 16 bits with `PSL`; plus C, its low
/// half (`CLO`), its high half (`CHI`), C plus B shifted left 16 (`CBCC`),
/// or C less the extended halves' sign bits shifted left 16 (`CSFU`); with
/// `MRG` the result's high half is B's low half. The sources are read
/// before the destination is written.
fn xmad(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    for m in &i.mods {
        if !XMAD_MODS.contains(m) {
            return bad(format!("XMAD.{m}"));
        }
    }
    if i.ops.len() != 4 {
        return bad("XMAD form");
    }
    let a = c.usrc(&i.ops[1])?;
    let b = c.usrc(&i.ops[2])?;
    let cv = c.usrc(&i.ops[3])?;
    let k16 = c.kc(16);
    let mask = c.kc(0xffff);
    let ext = |c: &mut Ctx, v: u32, high: bool, signed: bool| match (high, signed) {
        (true, true) => c.ib(op::SHIFT_RIGHT_ARITHMETIC, v, k16),
        (true, false) => c.ib(op::SHIFT_RIGHT_LOGICAL, v, k16),
        (false, true) => {
            let up = c.ib(op::SHIFT_LEFT_LOGICAL, v, k16);
            c.ib(op::SHIFT_RIGHT_ARITHMETIC, up, k16)
        }
        (false, false) => c.ib(op::BITWISE_AND, v, mask),
    };
    let ea = ext(c, a, i.has("H1A"), i.has("ASIGNED"));
    let eb = ext(c, b, i.has("H1B"), i.has("BSIGNED"));
    let mut prod = c.ib(op::I_MUL, ea, eb);
    if i.has("PSL") {
        prod = c.ib(op::SHIFT_LEFT_LOGICAL, prod, k16);
    }
    let cv = if i.has("CLO") {
        c.ib(op::BITWISE_AND, cv, mask)
    } else if i.has("CHI") {
        c.ib(op::SHIFT_RIGHT_LOGICAL, cv, k16)
    } else if i.has("CBCC") {
        let bs = c.ib(op::SHIFT_LEFT_LOGICAL, b, k16);
        c.ib(op::I_ADD, cv, bs)
    } else if i.has("CSFU") {
        let k31 = c.kc(31);
        let sa = c.ib(op::SHIFT_RIGHT_LOGICAL, ea, k31);
        let sa = c.ib(op::SHIFT_LEFT_LOGICAL, sa, k16);
        let sb = c.ib(op::SHIFT_RIGHT_LOGICAL, eb, k31);
        let sb = c.ib(op::SHIFT_LEFT_LOGICAL, sb, k16);
        let adj = c.ib(op::I_ADD, sa, sb);
        c.ib(op::I_SUB, cv, adj)
    } else {
        cv
    };
    let mut r = c.ib(op::I_ADD, prod, cv);
    if i.has("MRG") {
        let lo = c.ib(op::BITWISE_AND, r, mask);
        let hi = c.ib(op::SHIFT_LEFT_LOGICAL, b, k16);
        r = c.ib(op::BITWISE_OR, lo, hi);
    }
    c.store_dst(&i.ops[0], r)
}

/// Maxwell `I2F` with an integer `.ABS` or `.NEG` of its source: the SM86
/// `I2F` of the same types and rounding, converting the source's wrapping
/// absolute value and then its wrapping negation, as Ryujinx's `I2F`
/// emitter does.
fn i2f(c: &mut Ctx, i: &Inst) -> Res<()> {
    let mut plain = i.clone();
    plain.mods.retain(|m| *m != I2F_IABS && *m != I2F_INEG);
    super::int::conv::i2f_with(c, &plain, i.has(I2F_IABS), i.has(I2F_INEG))
}

/// Maxwell `MUFU` with `.SAT`: the SM86 `MUFU` of the same function, then
/// the clamp to [0, 1] with NaN to 0 of every saturating float result.
/// The operand is read before the result is written, so it may be the
/// destination.
fn mufu_sat(c: &mut Ctx, i: &Inst) -> Res<()> {
    let d = Ctx::dst_reg(&i.ops[0])?;
    let mut plain = i.clone();
    plain.mods.retain(|m| *m != MUFU_SAT);
    super::mufu::mufu(c, &plain)?;
    if d == 255 {
        return Ok(());
    }
    let v = c.load_reg(d);
    let v = c.sat_bits(v, true);
    c.store_reg(d, v);
    Ok(())
}

/// Maxwell `RRO`: the operand (negated or absolute as asked) in the form
/// the SM86 `MUFU` takes. For `.SINCOS` that is turns, the operand times
/// `1 / (2 pi)` rounded toward zero, as NVIDIA's compiler multiplies
/// before `MUFU.SIN` and `MUFU.COS` on SM70 and later where Maxwell code
/// has `RRO.SINCOS`; for `.EX2` the operand itself, which the SM86
/// `MUFU.EX2` converts to fixed point as Maxwell's `RRO.EX2` does
/// (inferred: the Maxwell format is console-only; Ryujinx copies the
/// operand for both and takes radians in its sine and cosine).
fn rro(c: &mut Ctx, i: &Inst) -> Res<()> {
    if i.ops.len() != 2 || i.mods.len() != 1 {
        return bad(format!("pseudo RRO form {i}"));
    }
    let v = c.fsrc_bits(&i.ops[1])?;
    let r = if i.has(RRO_SINCOS) {
        let k = c.m.c_u32(TURNS_PER_RADIAN);
        c.fmul_exact(v, k, Round::Zero, false, 0)
    } else if i.has(RRO_EX2) {
        v
    } else {
        return bad(format!("pseudo RRO form {i}"));
    };
    c.store_dst(&i.ops[0], r)
}

/// Maxwell `IPA` with a multiplier or saturation: the SM86 `IPA` of the
/// same attribute, then `* b` when `.MUL` (round to nearest even,
/// denormals kept) and a clamp to [0, 1] with NaN to 0 when `.SAT`, as
/// Ryujinx's `Ipa` emitter does. The multiplier is read before the
/// interpolated value is written, so `b` may be the destination.
fn ipa(c: &mut Ctx, i: &Inst) -> Res<()> {
    let mul = i.has(IPA_MUL);
    let sat = i.has(IPA_SAT);
    let want = if mul { 3 } else { 2 };
    if i.ops.len() != want {
        return bad(format!("pseudo IPA form {i}"));
    }
    let b = match i.ops.get(2) {
        Some(Operand::Reg(n, m)) if *m == Default::default() => Some(c.load_reg(*n)),
        Some(o) => return bad(format!("pseudo IPA multiplier {o}")),
        None => None,
    };
    let d = Ctx::dst_reg(&i.ops[0])?;
    if d == 255 {
        return Ok(());
    }
    let mut plain = i.clone();
    plain.mods.retain(|m| *m != IPA_MUL && *m != IPA_SAT);
    plain.ops.truncate(2);
    super::io::inst(c, &plain).unwrap_or_else(|| bad("pseudo IPA"))?;
    let mut v = c.load_reg(d);
    if let Some(b) = b {
        v = c.fmul_exact(v, b, Round::Nearest, false, 0);
    }
    let v = c.sat_bits(v, sat);
    c.store_reg(d, v);
    Ok(())
}

/// The modifier of a `BRX` whose selector and offset are in Maxwell's code addresses (bundles of 32 bytes: a
/// scheduling word, then three instructions of 8), which a Switch 1 program lowers to. The jump is the same one
/// through a table, with the cases at the guest's own addresses: the jump goes to the address of the instruction after
/// the `BRX` plus 8 (the next slot, the scheduling word included), plus the offset, plus the register.
pub const BRX_MAXWELL: &str = "MAXWELL";

/// BRX with a runtime target. The register is followed by the fault word
/// and optional condition. The entire guest is a dispatch region.
pub const MX_DISPATCH: &str = "MXDISPATCH";

/// The byte address of instruction `k` of Maxwell code: bundles of 32 bytes, a scheduling word and then three
/// instructions of 8 (the lowering keeps instruction `k` at index `k`).
#[must_use]
pub fn maxwell_address(k: usize) -> u64 {
    (k / 3 * 32 + 8 + 8 * (k % 3)) as u64
}

/// The modifier of a pseudo-instruction that also writes the zero and sign flags of a Maxwell program's condition
/// code from its 32-bit result (`FSET`, `ISET`, Maxwell `I2I`): the zero flag is whether the result is 0, the sign
/// flag whether its bit 31 is set, as Ryujinx's `SetZnFlags` sets them for these forms (`FSET.BF`'s 1.0 and 0.0
/// give the same flags as its `SetFPZnFlags`). The carry and overflow flags keep their values. The last operand is
/// a mask (`Hex`) of the condition code tests ([`cc_test_pred`]) whose predicates are computed again from the four
/// flags after the write.
pub const CC_ZERO: &str = "CCZ";

/// The predicates that hold a Maxwell program's condition code flags: zero, sign (negative), carry and overflow
/// (Ryujinx's `GetZF`, `GetNF`, `GetCF`, `GetVF`). They lie past `PT` (7): SM86 code never names them, and a
/// Maxwell lowering writes them only through its condition code forms. A carry out of `IADD3`, `LEA` or `IMAD` into
/// [`CC_C`] is the flag's write.
pub const CC_Z: u8 = 8;
pub const CC_N: u8 = 9;
pub const CC_C: u8 = 10;
pub const CC_V: u8 = 11;

/// The predicate that holds the value of the condition code test `t` (Maxwell's `Ccc`, 0 to 31) for the readers
/// that branch, exit, pop or set a predicate on it; [`CC_ZERO`] writers keep it equal to the test of the flags.
#[must_use]
pub const fn cc_test_pred(t: u8) -> u8 {
    16 + t
}

/// The condition code test `t` of the flags `z`, `n`, `c`, `v`, as Ryujinx's `GetCondition` computes it; the
/// tests it does not name (the `CSM` and `FCSM` family) are none.
fn cc_test(c: &mut Ctx, t: u8, [z, n, cf, v]: [u32; 4]) -> Option<u32> {
    use crate::spirv::op;
    let t_ = c.boolt();
    let and = |c: &mut Ctx, a, b| c.m.emit(op::LOGICAL_AND, t_, &[a, b]);
    let or = |c: &mut Ctx, a, b| c.m.emit(op::LOGICAL_OR, t_, &[a, b]);
    let xor = |c: &mut Ctx, a, b| c.m.emit(op::LOGICAL_NOT_EQUAL, t_, &[a, b]);
    Some(match t {
        0 => c.m.c_bool(false),
        1 => {
            let nz = c.not(z);
            let a = and(c, n, nz);
            xor(c, a, v)
        }
        2 => {
            let nn = c.not(n);
            and(c, nn, z)
        }
        3 => {
            let zv = or(c, z, v);
            xor(c, n, zv)
        }
        4 => {
            let nv = xor(c, n, v);
            let a = or(c, nv, z);
            c.not(a)
        }
        5 => c.not(z),
        6 => {
            let a = xor(c, n, v);
            c.not(a)
        }
        7 => {
            let a = and(c, n, z);
            c.not(a)
        }
        8 => and(c, n, z),
        9 => xor(c, n, v),
        10 => z,
        11 => {
            let a = xor(c, n, v);
            or(c, a, z)
        }
        12 => {
            let nn = c.not(n);
            let a = or(c, v, z);
            xor(c, nn, a)
        }
        13 => {
            let nz = c.not(z);
            or(c, n, nz)
        }
        14 => {
            let nn = c.not(n);
            let a = or(c, nn, z);
            xor(c, a, v)
        }
        15 => c.m.c_bool(true),
        16 => c.not(v),
        17 => c.not(cf),
        18 => c.not(n),
        19 => {
            let nc = c.not(cf);
            or(c, z, nc)
        }
        20 => {
            let nz = c.not(z);
            and(c, cf, nz)
        }
        21 => n,
        22 => cf,
        23 => v,
        30 => or(c, n, z),
        31 => {
            let a = or(c, n, z);
            c.not(a)
        }
        _ => return None,
    })
}

/// Writes the zero and sign flags of the 32-bit result `u` and computes again the tests of `mask` (see
/// [`CC_ZERO`]).
pub(crate) fn cc_write_zn(c: &mut Ctx, u: u32, mask: &crate::Operand) -> Res<()> {
    use crate::spirv::op;
    let crate::Operand::Hex(mask) = *mask else {
        return bad("condition code write without its test mask");
    };
    let zero = c.kc(0);
    let z = c.icmp_op(op::I_EQUAL, u, zero);
    let s = c.icmp_op(op::S_LESS_THAN, u, zero);
    c.store_pred(CC_Z, z);
    c.store_pred(CC_N, s);
    let flags = [
        c.load_pred(CC_Z, false),
        c.load_pred(CC_N, false),
        c.load_pred(CC_C, false),
        c.load_pred(CC_V, false),
    ];
    for t in 0..32u8 {
        if mask >> t & 1 == 0 {
            continue;
        }
        let Some(v) = cc_test(c, t, flags) else {
            return bad(format!("condition code test {t}"));
        };
        c.store_pred(cc_test_pred(t), v);
    }
    Ok(())
}

/// The modifier of Maxwell's `S2R Rd, SR_Y_DIRECTION` (special register 0x12, envydis's `y_direction`):
/// `S2R.YDIR Rd`, the float 1.0 or -1.0 by whether the draw negates Y. The 3D class's window origin register says
/// so (Ryujinx's `YControl.NegateY`, bit 0), which NVN sets from the device's window origin mode
/// (`nvnDeviceSetWindowOriginMode`): lower left negates. The value is the specialization constant
/// [`Y_DIRECTION_SPEC`] (the float's bits, -1.0 by default, NVN's default lower-left origin), which the runtime
/// sets from the device's origin mode, as yuzu's `EmitYDirection` gives `y_negate ? -1.0 : 1.0` from its pipeline's
/// window origin state.
pub const Y_DIRECTION: &str = "YDIR";

/// The specialization constant id of a Maxwell program's `SR_Y_DIRECTION`: the bits of 1.0 (upper-left window
/// origin) or -1.0 (lower-left) (see [`Y_DIRECTION`]).
pub const Y_DIRECTION_SPEC: u32 = 0x402;

/// Maxwell generic LD/ST: distinguish the shared and local windows from global memory.
pub const MAXWELL_WINDOW: &str = "MAXWELL";
/// GPU virtual base of the 16 MiB local window (default 0xff000000).
pub const MAXWELL_LOCAL_WINDOW_SPEC: u32 = 7;
/// GPU virtual base of the 16 MiB shared window (default 0xfe000000).
pub const MAXWELL_SHARED_WINDOW_SPEC: u32 = 8;

fn y_direction(c: &mut Ctx, i: &Inst) -> Res<()> {
    if i.ops.len() != 1 || i.mods.len() != 1 {
        return bad("S2R.YDIR form");
    }
    let v = c.m.spec_u32(0xbf80_0000, Y_DIRECTION_SPEC);
    c.store_dst(&i.ops[0], v)
}

/// Maxwell's `FCMP Rd, A, B, C` (`.FTZ`): `Rd = A` where `C cmp 0.0` holds, else `B`, as Ryujinx's `EmitFcmp`
/// selects and nouveau's `emitFCMP` encodes it (the compared source is the third; nouveau reverses the test to
/// negate it). The comparison is the one `FSETP` makes, with `.FTZ` flushing a denormal `C` first; the chosen
/// source's bits are moved unchanged.
pub const FCMP: &str = "FCMP";

fn fcmp(c: &mut Ctx, i: &Inst) -> Res<()> {
    if i.ops.len() != 4 {
        return bad("FCMP form");
    }
    let mut cmp = None;
    let mut ftz = false;
    for m in &i.mods {
        match *m {
            "FTZ" => ftz = true,
            m => cmp = Some(m),
        }
    }
    let Some(cmp) = cmp else {
        return bad("FCMP without a comparison");
    };
    let a = c.usrc(&i.ops[1])?;
    let b = c.usrc(&i.ops[2])?;
    let x = c.fsrc_bits(&i.ops[3])?;
    let zero = c.kc(0);
    let r = c.fcompare_exact(cmp, x, zero, ftz)?;
    let v = c.bpick(r, a, b);
    c.store_dst(&i.ops[0], v)
}

/// Maxwell's `ICMP.cmp[.U32] Rd, A, B, C`: `Rd = A` where `C cmp 0` holds, else `B`, as Ryujinx's `EmitIcmp`
/// selects (the compared source is the third, signed unless `.U32`). The comparison is the one `ISETP` makes.
pub const ICMP: &str = "ICMP";

fn icmp(c: &mut Ctx, i: &Inst) -> Res<()> {
    if i.ops.len() != 4 {
        return bad("ICMP form");
    }
    let mut cmp = None;
    let mut signed = true;
    for m in &i.mods {
        match *m {
            "U32" => signed = false,
            m => cmp = Some(m),
        }
    }
    let Some(cmp) = cmp else {
        return bad("ICMP without a comparison");
    };
    let a = c.usrc(&i.ops[1])?;
    let b = c.usrc(&i.ops[2])?;
    let x = c.usrc(&i.ops[3])?;
    let zero = c.kc(0);
    let r = super::int::icmp(c, cmp, signed, x, zero)?;
    let v = c.bpick(r, a, b);
    c.store_dst(&i.ops[0], v)
}

/// The modifier of Maxwell's `I2I` (SM86's has other operands): `I2I.MAXWELL.<dst>.<src>[.SAT][.IABS][.INEG]
/// [.CCZ] Rd, B[, mask]` with the types `U8`, `S8`, `U16`, `S16`, `U32`, `S32` and the source's byte or half
/// selected by its swizzle (`B1` to `B3`, `H1`). As Ryujinx's `EmitI2I` computes it: the selected field zero- or
/// sign-extended by the source type, its wrapping absolute value, then its wrapping negation, then with `.SAT` a
/// clamp to the destination type's range by the destination's signedness. The lowering takes only the cases
/// whose result needs no other choice (see `relift-gpu-sm53`'s I2I row).
pub const I2I_MAXWELL: &str = "MAXWELL";

fn i2i(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    let mut tys = Vec::new();
    let (mut sat, mut abs, mut neg) = (false, false, false);
    for m in &i.mods {
        match *m {
            I2I_MAXWELL | CC_ZERO => {}
            "SAT" => sat = true,
            I2F_IABS => abs = true,
            I2F_INEG => neg = true,
            "U8" | "S8" | "U16" | "S16" | "U32" | "S32" => tys.push(*m),
            m => return bad(format!("I2I.{m}")),
        }
    }
    let [dst, src] = tys.as_slice() else {
        return bad("I2I types");
    };
    let cc = i.has(CC_ZERO);
    if i.ops.len() != if cc { 3 } else { 2 } {
        return bad("I2I operands");
    }
    let (v, m) = c.raw(&i.ops[1])?;
    if m.neg || m.abs || m.not {
        return bad("I2I operand mods");
    }
    let width = |t: &str| match t {
        "U8" | "S8" => 8,
        "U16" | "S16" => 16,
        _ => 32,
    };
    let at = match m.swz {
        crate::Swz::None => 0,
        crate::Swz::B(b) => 8 * u32::from(b),
        crate::Swz::H(h) => 16 * u32::from(h),
        _ => return bad("I2I selection"),
    };
    let sw = width(src);
    let mut x = if sw == 32 {
        v
    } else {
        let (o, w) = (c.kc(at), c.kc(sw));
        let u = c.u32t();
        let opc = if src.starts_with('S') {
            op::BIT_FIELD_S_EXTRACT
        } else {
            op::BIT_FIELD_U_EXTRACT
        };
        c.m.emit(opc, u, &[v, o, w])
    };
    let zero = c.kc(0);
    if abs {
        let lt = c.icmp_op(op::S_LESS_THAN, x, zero);
        let n = c.ib(op::I_SUB, zero, x);
        x = c.bpick(lt, n, x);
    }
    if neg {
        x = c.ib(op::I_SUB, zero, x);
    }
    if sat {
        let dw = width(dst);
        let (lo, hi) = match (dst.starts_with('S'), dw) {
            (true, 32) => (i32::MIN as u32, i32::MAX as u32),
            (true, w) => ((-(1i64 << (w - 1))) as i32 as u32, ((1u32 << (w - 1)) - 1)),
            (false, 32) => (0, u32::MAX),
            (false, w) => (0, (1u32 << w) - 1),
        };
        let (lo, hi) = (c.kc(lo), c.kc(hi));
        let (lt, gt) = if dst.starts_with('S') {
            (op::S_LESS_THAN, op::S_GREATER_THAN)
        } else {
            (op::U_LESS_THAN, op::U_GREATER_THAN)
        };
        let under = c.icmp_op(lt, x, lo);
        x = c.bpick(under, lo, x);
        let over = c.icmp_op(gt, x, hi);
        x = c.bpick(over, hi, x);
    }
    if cc {
        cc_write_zn(c, x, &i.ops[2])?;
    }
    c.store_dst(&i.ops[0], x)
}

/// The modifier of Maxwell's `IADD.CC` in a program that reads the zero, sign or overflow flag:
/// `IADD3.CCF[.X] Rd, A, B, mask` writes `Rd = A + B` (plus the carry flag with `.X`) and all four flags as
/// Ryujinx's `SetIaddFlags` sets them: the carry from the unsigned wrap (`d < a`, with `.X` `d < a || (d == a &&
/// carry in)`), the overflow from the signs (`(d ^ a) & ~(a ^ b)` negative), the sign from the result, and the
/// zero flag from the result (with `.X` and-ed with the zero flag before, so a multi-word sum is zero only where
/// every word is). Then the tests of `mask` are computed again (see [`CC_ZERO`]).
pub const IADD_FLAGS: &str = "CCF";

fn iadd_flags(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    let x = i.has("X");
    let [_, a, b, _, rest @ ..] = i.ops.as_slice() else {
        return bad("IADD3.CCF form");
    };
    let a = c.isrc_neg(a)?;
    let a = match (i.mods.as_slice(), rest) {
        ([IADD_FLAGS, "ISCADD"], [Operand::Hex(shift)]) if *shift < 32 => {
            c.sh(op::SHIFT_LEFT_LOGICAL, a, *shift as u32)
        }
        ([IADD_FLAGS] | [IADD_FLAGS, "X"], []) => a,
        _ => return bad("IADD3.CCF form"),
    };
    let b = c.isrc_neg(b)?;
    let mut d = c.ib(op::I_ADD, a, b);
    let cin = c.load_pred(CC_C, false);
    if x {
        let ci = c.b2u(cin);
        d = c.ib(op::I_ADD, d, ci);
    }
    let t = c.boolt();
    let lt = c.icmp_op(op::U_LESS_THAN, d, a);
    let carry = if x {
        let eq = c.icmp_op(op::I_EQUAL, d, a);
        let eqc = c.m.emit(op::LOGICAL_AND, t, &[eq, cin]);
        c.m.emit(op::LOGICAL_OR, t, &[lt, eqc])
    } else {
        lt
    };
    let da = c.ib(op::BITWISE_XOR, d, a);
    let ab = c.ib(op::BITWISE_XOR, a, b);
    let nab = c.inot(ab);
    let vv = c.ib(op::BITWISE_AND, da, nab);
    let zero = c.kc(0);
    let v = c.icmp_op(op::S_LESS_THAN, vv, zero);
    let mut z = c.icmp_op(op::I_EQUAL, d, zero);
    if x {
        let oz = c.load_pred(CC_Z, false);
        z = c.m.emit(op::LOGICAL_AND, t, &[z, oz]);
    }
    let n = c.icmp_op(op::S_LESS_THAN, d, zero);
    c.store_pred(CC_C, carry);
    c.store_pred(CC_V, v);
    c.store_pred(CC_Z, z);
    c.store_pred(CC_N, n);
    let crate::Operand::Hex(mask) = i.ops[3] else {
        return bad("IADD3.CCF without its test mask");
    };
    let flags = [
        c.load_pred(CC_Z, false),
        c.load_pred(CC_N, false),
        c.load_pred(CC_C, false),
        c.load_pred(CC_V, false),
    ];
    for k in 0..32u8 {
        if mask >> k & 1 == 0 {
            continue;
        }
        let Some(r) = cc_test(c, k, flags) else {
            return bad(format!("condition code test {k}"));
        };
        c.store_pred(cc_test_pred(k), r);
    }
    c.store_dst(&i.ops[0], d)
}

/// A video operand: `v` extended from its select (`VectorSelect`: bytes 0 to 3, halves 4 and 5, the word 6; plus 8
/// signed), as Ryujinx's `InstEmitAluHelper.Extend`.
fn video_ext(c: &mut Ctx, v: u32, sel: u32) -> Res<u32> {
    use crate::spirv::op;
    let (at, w) = match sel & 7 {
        s @ 0..=3 => (8 * s, 8),
        s @ 4..=5 => (16 * (s - 4), 16),
        6 => return Ok(v),
        _ => return bad("video select"),
    };
    let (o, n) = (c.kc(at), c.kc(w));
    let u = c.u32t();
    let opc = if sel & 8 != 0 {
        op::BIT_FIELD_S_EXTRACT
    } else {
        op::BIT_FIELD_U_EXTRACT
    };
    Ok(c.m.emit(opc, u, &[v, o, n]))
}

/// Maxwell's `VMAD.SEL Rd, A, B, C, asel, bsel, mode` (no SM86 form): Ryujinx's `Vmad`. A and B are extended from
/// their selects (see [`video_ext`]) and multiplied to 64 bits, each operand signed by its select; `mode` bits 0
/// and 1 are the AvgMode (1 negates C, 2 the product, 3 adds one), bits 2 and 3 the right shift (1 by 7, 2 by
/// 15) of the 64-bit sum, bit 4 the saturation of it to 32 bits and bit 5 whether the shift and saturation are
/// signed (Ryujinx's `resSigned`). C is added to the product as an unsigned word, as Ryujinx adds it.
pub const VIDEO_SEL: &str = "SEL";

fn vmad(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    if i.ops.len() != 7 || i.mods.len() != 1 {
        return bad("VMAD.SEL form");
    }
    let k = |o: &Operand| match *o {
        Operand::Hex(v) => Ok(v as u32),
        _ => bad("VMAD.SEL field"),
    };
    let (asel, bsel, mode) = (k(&i.ops[4])?, k(&i.ops[5])?, k(&i.ops[6])?);
    let (avg, scale, sat, signed) = (mode & 3, (mode >> 2) & 3, mode & 16 != 0, mode & 32 != 0);
    let a0 = c.usrc(&i.ops[1])?;
    let b0 = c.usrc(&i.ops[2])?;
    let cv = c.usrc(&i.ops[3])?;
    let a = video_ext(c, a0, asel)?;
    let b = video_ext(c, b0, bsel)?;
    let (sa, sb) = (asel & 8 != 0, bsel & 8 != 0);
    let (mut lo, mut hi) = if sa == sb {
        c.mul_wide(a, b, sa)
    } else {
        let (lo, hi) = c.mul_wide(a, b, false);
        let (s, other) = if sa { (a, b) } else { (b, a) };
        let mask = c.sh(op::SHIFT_RIGHT_ARITHMETIC, s, 31);
        let t = c.ib(op::I_MUL, other, mask);
        (lo, c.ib(op::I_ADD, t, hi))
    };
    if avg == 2 {
        let (nl, nh) = (c.inot(lo), c.inot(hi));
        let (one, zero) = (c.kc(1), c.kc(0));
        let (l, h, _) = c.add64((nl, nh), (one, zero), None);
        (lo, hi) = (l, h);
    }
    let cv = if avg == 1 {
        let zero = c.kc(0);
        c.ib(op::I_SUB, zero, cv)
    } else {
        cv
    };
    let (l, cy) = c.addc(lo, cv);
    (lo, hi) = (l, c.ib(op::I_ADD, hi, cy));
    if avg == 3 {
        let (one, zero) = (c.kc(1), c.kc(0));
        let (l, h, _) = c.add64((lo, hi), (one, zero), None);
        (lo, hi) = (l, h);
    }
    let shift = match scale {
        0 => 0,
        1 => 7,
        2 => 15,
        _ => return bad("VMAD.SEL scale"),
    };
    if shift != 0 {
        let l = c.sh(op::SHIFT_RIGHT_LOGICAL, lo, shift);
        let h = c.sh(op::SHIFT_LEFT_LOGICAL, hi, 32 - shift);
        lo = c.ib(op::BITWISE_OR, l, h);
        let opc = if signed {
            op::SHIFT_RIGHT_ARITHMETIC
        } else {
            op::SHIFT_RIGHT_LOGICAL
        };
        hi = c.sh(opc, hi, shift);
    }
    let mut r = lo;
    if sat {
        let zero = c.kc(0);
        let negative = c.icmp_op(op::S_LESS_THAN, hi, zero);
        if signed {
            let top = c.sh(op::SHIFT_RIGHT_ARITHMETIC, lo, 31);
            let over = c.icmp_op(op::I_NOT_EQUAL, hi, top);
            let (mn, mx) = (c.kc(0x8000_0000), c.kc(0x7fff_ffff));
            let clamp = c.bpick(negative, mn, mx);
            r = c.bpick(over, clamp, lo);
        } else {
            let over = c.icmp_op(op::I_NOT_EQUAL, hi, zero);
            let ones = c.kc(u32::MAX);
            let clamp = c.bpick(negative, zero, ones);
            r = c.bpick(over, clamp, lo);
        }
    }
    c.store_dst(&i.ops[0], r)
}

/// Maxwell's `VSETP.cmp.bop Pd, Pq, A, B, Pc, asel, bsel` (no SM86 form): Ryujinx's `Vsetp`. A and B are extended
/// from their selects (see [`video_ext`]) and compared, signed where both are signed or where their signs differ
/// and neither is a word (both then fit a signed word); with a word of the other sign the operands compare at 33
/// bits, as PTX's scalar video instructions extend them: a negative signed operand is below every unsigned one,
/// otherwise the unsigned comparison holds. `Pd` is the comparison and `Pq` its negation, each combined with `Pc`
/// by `bop`.
pub const VSETP: &str = "VSETP";

fn vsetp(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    let [cmp, bop] = i.mods.as_slice() else {
        return bad("VSETP form");
    };
    if i.ops.len() != 7 {
        return bad("VSETP form");
    }
    let k = |o: &Operand| match *o {
        Operand::Hex(v) => Ok(v as u32),
        _ => bad("VSETP field"),
    };
    let (asel, bsel) = (k(&i.ops[5])?, k(&i.ops[6])?);
    let (sa, sb) = (asel & 8 != 0, bsel & 8 != 0);
    let a0 = c.usrc(&i.ops[2])?;
    let b0 = c.usrc(&i.ops[3])?;
    let a = video_ext(c, a0, asel)?;
    let b = video_ext(c, b0, bsel)?;
    let u = super::int::icmp(c, cmp, sa || sb, a, b)?;
    let r = if sa != sb && (asel & 7 == 6 || bsel & 7 == 6) && !matches!(*cmp, "F" | "T") {
        let u = super::int::icmp(c, cmp, false, a, b)?;
        let s = if sa { a } else { b };
        let zero = c.kc(0);
        let negative = c.icmp_op(op::S_LESS_THAN, s, zero);
        let below = matches!(
            (*cmp, sa),
            ("LT" | "LE" | "NE", true) | ("GT" | "GE" | "NE", false)
        );
        let k = c.m.c_bool(below);
        let t = c.boolt();
        c.m.emit(op::SELECT, t, &[negative, k, u])
    } else {
        u
    };
    vsetp_combine(c, i, bop, r)
}

fn vsetp_combine(c: &mut Ctx, i: &Inst, bop: &str, r: u32) -> Res<()> {
    let pc = c.pred_operand(&i.ops[4])?;
    let nr = c.not_if(r, true);
    let p = c.bool_op(bop, r, pc)?;
    let q = c.bool_op(bop, nr, pc)?;
    c.store_pdst(&i.ops[0], p)?;
    c.store_pdst(&i.ops[1], q)
}

/// Maxwell's `ISETP.X` (`ISETP.cmp[.U32].bop.CCX Pd, Pq, A, B, Pc`): Ryujinx's `GetIntComparisonExtended`, the
/// comparison of the high words A and B continued from the low words' subtraction through the condition code:
/// `EQ` is `A == B` and the zero flag, `NE` `A != B` or not the zero flag, `LT` `A < B` or equal and no carry, `LE`
/// `A < B` or equal and the zero flag or no carry, `GT` `A > B` or equal, not the zero flag and the carry, `GE`
/// `A > B` or equal and the carry; `Pd` is the result and `Pq` its negation, each combined with `Pc` by `bop`.
pub const ISETP_CC: &str = "CCX";

fn isetp_cc(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    let (mut cmp, mut bop, mut signed) = (None, None, true);
    for m in &i.mods {
        match *m {
            "U32" => signed = false,
            "AND" | "OR" | "XOR" => bop = Some(*m),
            ISETP_CC => {}
            m => cmp = Some(m),
        }
    }
    let (Some(cmp), Some(bop)) = (cmp, bop) else {
        return bad("ISETP.CCX form");
    };
    if i.ops.len() != 5 {
        return bad("ISETP.CCX operands");
    }
    let a = c.usrc(&i.ops[2])?;
    let b = c.usrc(&i.ops[3])?;
    let t = c.boolt();
    let z = c.load_pred(CC_Z, false);
    let cy = c.load_pred(CC_C, false);
    let nz = c.m.emit(op::LOGICAL_NOT, t, &[z]);
    let ncy = c.m.emit(op::LOGICAL_NOT, t, &[cy]);
    let eq = c.icmp_op(op::I_EQUAL, a, b);
    let tie = |c: &mut Ctx, w: u32| c.m.emit(op::LOGICAL_AND, t, &[eq, w]);
    let r = match cmp {
        "F" => c.m.c_bool(false),
        "T" => c.m.c_bool(true),
        "EQ" => tie(c, z),
        "NE" => {
            let ne = c.icmp_op(op::I_NOT_EQUAL, a, b);
            c.m.emit(op::LOGICAL_OR, t, &[ne, nz])
        }
        "LT" | "LE" | "GT" | "GE" => {
            let w = match cmp {
                "LT" => ncy,
                "LE" => c.m.emit(op::LOGICAL_OR, t, &[z, ncy]),
                "GT" => c.m.emit(op::LOGICAL_AND, t, &[nz, cy]),
                _ => cy,
            };
            let prev = tie(c, w);
            let strict = if matches!(cmp, "LT" | "LE") {
                "LT"
            } else {
                "GT"
            };
            let s = super::int::icmp(c, strict, signed, a, b)?;
            c.m.emit(op::LOGICAL_OR, t, &[s, prev])
        }
        _ => return bad("ISETP.CCX comparison"),
    };
    let pc = c.pred_operand(&i.ops[4])?;
    let nr = c.not_if(r, true);
    let p = c.bool_op(bop, r, pc)?;
    let q = c.bool_op(bop, nr, pc)?;
    c.store_pdst(&i.ops[0], p)?;
    c.store_pdst(&i.ops[1], q)
}

/// Maxwell's `VMNMX Rd, A, B, C, asel, bsel, op, flags` (no SM86 form): Ryujinx's `Vmnmx`. A and B are each
/// extended from their select (`VectorSelect`: bytes 0 to 3, halves 4 and 5, the word 6; plus 8 signed), the
/// maximum (`flags` bit 0) or minimum taken by that signedness (the lowering stops mixed signs), then the
/// secondary `op` with C: 0 to 3 merge the result's low 16 or 8 bits into C's high half, low half, byte 0 or
/// byte 2, 4 adds C, 5 and 6 take the minimum or maximum with C, signed where `flags` bit 1 (DFormat) is set.
pub const VMNMX: &str = "VMNMX";

fn video_word(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::{glsl, op};
    let [d, a, b, z] = i.ops.as_slice() else {
        return bad("video accumulation form");
    };
    let a = c.usrc(a)?;
    let b = c.usrc(b)?;
    let z = c.usrc(z)?;
    let u = c.u32t();
    let v = match i.mnemonic {
        "VADD" => c.ib(op::I_ADD, a, b),
        "VMAD" => c.ib(op::I_MUL, a, b),
        "VSET" => {
            let yes = super::int::icmp(c, i.mods.first().copied().unwrap_or(""), false, a, b)?;
            c.b2u(yes)
        }
        "VABSDIFF4" => {
            let mut sum = c.kc(0);
            for k in [0, 8, 16, 24] {
                let x = c.sh(op::SHIFT_RIGHT_LOGICAL, a, k);
                let y = c.sh(op::SHIFT_RIGHT_LOGICAL, b, k);
                let x = c.and_k(x, 255);
                let y = c.and_k(y, 255);
                let hi = c.ext(u, glsl::U_MAX, &[x, y]);
                let lo = c.ext(u, glsl::U_MIN, &[x, y]);
                let diff = c.ib(op::I_SUB, hi, lo);
                sum = c.ib(op::I_ADD, sum, diff);
            }
            sum
        }
        "VABSDIFF" => {
            let hi = c.ext(u, glsl::U_MAX, &[a, b]);
            let lo = c.ext(u, glsl::U_MIN, &[a, b]);
            c.ib(op::I_SUB, hi, lo)
        }
        "VSHL" | "VSHR" => {
            let shift = c.and_k(b, 31);
            let opc = if i.mnemonic == "VSHL" {
                op::SHIFT_LEFT_LOGICAL
            } else {
                op::SHIFT_RIGHT_LOGICAL
            };
            let result = c.ib(opc, a, shift);
            if i.has("W") {
                result
            } else {
                let valid = c.icmp_op(op::I_EQUAL, b, shift);
                let zero = c.kc(0);
                c.bpick(valid, result, zero)
            }
        }
        _ => return bad("video opcode"),
    };
    let sum = c.ib(op::I_ADD, v, z);
    c.store_dst(d, sum)
}

fn imadsp(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    let mask = match i.mods.as_slice() {
        ["U24"] => 0xff_ffff,
        ["U16H0"] => 0xffff,
        _ => return bad("IMADSP mode"),
    };
    let [d, a, b, z] = i.ops.as_slice() else {
        return bad("IMADSP form");
    };
    let a = c.usrc(a)?;
    let b = c.usrc(b)?;
    let b = c.and_k(b, mask);
    let z = c.usrc(z)?;
    let product = c.ib(op::I_MUL, a, b);
    let sum = c.ib(op::I_ADD, product, z);
    c.store_dst(d, sum)
}

fn vmnmx(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::{glsl, op};
    if !i.mods.is_empty() || i.ops.len() != 8 {
        return bad("VMNMX form");
    }
    let k = |o: &crate::Operand| match *o {
        crate::Operand::Hex(v) => Ok(v as u32),
        _ => bad("VMNMX field"),
    };
    let (asel, bsel, vop, flags) = (k(&i.ops[4])?, k(&i.ops[5])?, k(&i.ops[6])?, k(&i.ops[7])?);
    let a0 = c.usrc(&i.ops[1])?;
    let b0 = c.usrc(&i.ops[2])?;
    let cv = c.usrc(&i.ops[3])?;
    let a = video_ext(c, a0, asel)?;
    let b = video_ext(c, b0, bsel)?;
    let u = c.u32t();
    let signed = asel & 8 != 0;
    let f = match (flags & 1 != 0, signed) {
        (true, true) => glsl::S_MAX,
        (true, false) => glsl::U_MAX,
        (false, true) => glsl::S_MIN,
        (false, false) => glsl::U_MIN,
    };
    let r = c.ext(u, f, &[a, b]);
    let ds = flags & 2 != 0;
    let ins = |c: &mut Ctx, at: u32, w: u32| {
        let (o, n) = (c.kc(at), c.kc(w));
        let u = c.u32t();
        c.m.emit(op::BIT_FIELD_INSERT, u, &[cv, r, o, n])
    };
    let out = match vop {
        0 => ins(c, 16, 16),
        1 => ins(c, 0, 16),
        2 => ins(c, 0, 8),
        3 => ins(c, 16, 8),
        4 => c.ib(op::I_ADD, r, cv),
        5 => c.ext(u, if ds { glsl::S_MIN } else { glsl::U_MIN }, &[r, cv]),
        6 => c.ext(u, if ds { glsl::S_MAX } else { glsl::U_MAX }, &[r, cv]),
        _ => return bad("VMNMX secondary operation"),
    };
    c.store_dst(&i.ops[0], out)
}

/// The modifiers of Maxwell's `IADD3` that SM86's lacks: the sum of A and B shifted right (`RS`) or left (`LS`)
/// 16 bits before C is added, and each source's low (`xH0`) or high (`xH1`) half zero-extended, as Ryujinx's
/// `EmitIadd3` computes it (each source's half is taken, then negated, A and B added, the sum shifted, C added;
/// every step wraps). An `IADD3` without them is SM86's.
pub const IADD3_MODS: [&str; 8] = ["RS", "LS", "AH0", "AH1", "BH0", "BH1", "CH0", "CH1"];

fn iadd3(c: &mut Ctx, i: &Inst) -> Res<()> {
    use crate::spirv::op;
    for m in &i.mods {
        if !IADD3_MODS.contains(m) {
            return bad(format!("Maxwell IADD3.{m}"));
        }
    }
    if i.ops.len() != 4 {
        return bad("Maxwell IADD3 form");
    }
    let src = |c: &mut Ctx, k: usize, name: char| -> Res<u32> {
        let (v, m) = c.raw(&i.ops[k])?;
        if m.abs || m.not || m.swz != crate::Swz::None {
            return bad("Maxwell IADD3 operand mods");
        }
        let lo = format!("{name}H0");
        let hi = format!("{name}H1");
        let v = if i.mods.iter().any(|x| *x == lo) {
            c.and_k(v, 0xffff)
        } else if i.mods.iter().any(|x| *x == hi) {
            c.sh(op::SHIFT_RIGHT_LOGICAL, v, 16)
        } else {
            v
        };
        Ok(if m.neg {
            let zero = c.kc(0);
            c.ib(op::I_SUB, zero, v)
        } else {
            v
        })
    };
    let a = src(c, 1, 'A')?;
    let b = src(c, 2, 'B')?;
    let cv = src(c, 3, 'C')?;
    let mut s = c.ib(op::I_ADD, a, b);
    if i.has("RS") {
        s = c.sh(op::SHIFT_RIGHT_LOGICAL, s, 16);
    } else if i.has("LS") {
        s = c.sh(op::SHIFT_LEFT_LOGICAL, s, 16);
    }
    let r = c.ib(op::I_ADD, s, cv);
    c.store_dst(&i.ops[0], r)
}

/// Maxwell arithmetic or comparison with a binary32 constant broadcast.
pub const HALF_CBUF_F32: &str = "CBUF_F32";

/// Maxwell `F2F` between any two of F16, F32 and F64 with any rounding, `.FTZ` and `.SAT`: `MXF2F.[FTZ.]dst.src
/// [.RM|.RP|.RZ|.ROUND|.FLOOR|.CEIL|.TRUNC][.SAT] Rd, src`. The source (a half by its selector, a binary32 or a
/// binary64 pair, with its sign modifiers; `.FTZ` reads a binary16 or binary32 subnormal as the signed zero) is
/// widened exactly to binary64 and rounded once to the destination: by the float rounding, or with an integer
/// rounding to the nearest integer of that direction where the destination's grid is finer than 1 and to the
/// destination's grid in that direction elsewhere. `.FTZ` writes a binary16 or binary32 subnormal result as the
/// signed zero, `.SAT` clamps the result to [0, 1] with a NaN and any negative value +0. A binary16 result fills
/// the low half with the high half zero, a binary64 result the register pair.
pub const MXF2F: &str = "MXF2F";

/// The modifier of Maxwell `F2I.F16.FTZ`: the half source reads as the signed zero when it is subnormal.
pub const HALF_IN_FTZ: &str = "FTZ_IN";

/// The flush mode of Maxwell half products that makes a product with a zero factor +0 whatever the other factor
/// (infinity and NaN included) and reads and writes subnormals as zero; the sum of a fused operation is +0 plus
/// the addend.
pub const HALF_FMZ: &str = "FMZ";

/// The modifiers of Maxwell half arithmetic that writes one half of its destination and keeps the other (`OFmt` MRG_H0
/// and MRG_H1): the low half of the two-half result into the low half (`MRG_H0`), or the high half into the high
/// half (`MRG_H1`), as Ryujinx's `GetHalfPacked` merges them. The destination is read before it is written.
pub const HADD2_MRG_H0: &str = "MRG_H0";
pub const HADD2_MRG_H1: &str = "MRG_H1";

fn half_merge(c: &mut Ctx, i: &Inst) -> Res<()> {
    let d = Ctx::dst_reg(&i.ops[0])?;
    if d == 255 {
        return Ok(());
    }
    let h0 = i.has(HADD2_MRG_H0);
    let old = c.load_reg(d);
    let mut plain = i.clone();
    plain
        .mods
        .retain(|m| *m != HADD2_MRG_H0 && *m != HADD2_MRG_H1);
    super::int::inst(c, &plain).unwrap_or_else(|| bad("pseudo half arithmetic"))?;
    let new = c.load_reg(d);
    let (keep, take) = if h0 {
        (c.and_k(old, 0xffff_0000), c.and_k(new, 0xffff))
    } else {
        (c.and_k(old, 0xffff), c.and_k(new, 0xffff_0000))
    };
    let r = c.ib(crate::spirv::op::BITWISE_OR, keep, take);
    c.store_reg(d, r);
    Ok(())
}

/// The modifier of a Maxwell `F2F.F32.F32` with an integer rounding and `.SAT`: SM86's `FRND` of the same rounding,
/// then the clamp to [0, 1] with NaN to 0 of every saturating float result, as Ryujinx's `F2F` saturates its
/// rounded result.
pub const FRND_SAT: &str = "SAT";

fn frnd_sat(c: &mut Ctx, i: &Inst) -> Res<()> {
    let d = Ctx::dst_reg(&i.ops[0])?;
    let mut plain = i.clone();
    plain.mods.retain(|m| *m != FRND_SAT);
    super::float::inst(c, &plain).unwrap_or_else(|| bad("pseudo FRND"))?;
    if d == 255 {
        return Ok(());
    }
    let v = c.load_reg(d);
    let v = c.sat_bits(v, true);
    c.store_reg(d, v);
    Ok(())
}

/// The modifier of a `BSSY` that also keeps where its reconvergence is in a register: `BSSY.SEL B, R, value,
/// target` marks the region as `BSSY B, target` does and writes the constant `value` to `R`. A front end whose
/// guest pops its reconvergence points from a stack lowers a pop that more than one push can reach to a `BRX`
/// through the register the push wrote, as Ryujinx's decoder keeps each push's target in a variable and switches
/// over them at the pop.
pub const BSSY_SELECT: &str = "SEL";
