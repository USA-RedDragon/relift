//! AMD Sea Islands §§3, 6, 8, 13. CI CMPX writes the mask pair and
//! EXEC, unlike RDNA2. Share the private wave register file and ballot
//! accumulation, not the RDNA2 decoder or instruction definitions.
mod buffer;
mod carry;
mod compare;
mod lane;
mod lds;
mod relative;
mod saveexec;

use super::{EXEC_LO, LowerError, Options, Res, Tx, VCC_LO, fault, op};
use crate::gfx7::{float, packed};

fn stop<T>(why: &str) -> Res<T> {
    Err(LowerError::Unsupported(format!("gfx7 compute: {why}")))
}

/// IDXEN, stride 16, 64 records, no swizzle or add-tid. Only v0
/// (the local X coordinate) may index this resource.
fn store(t: &mut Tx, first: u32) -> Res<()> {
    let lo = t.sreg(0);
    let upper = t.sreg(1);
    let count = t.sreg(2);
    let format = t.sreg(3);
    let stride = t.opk(op::SHIFT_RIGHT_LOGICAL, upper, 16);
    let shape = t.testk(op::I_EQUAL, stride, 16);
    let size = t.testk(op::I_EQUAL, count, 64);
    let fmt = t.testk(op::I_EQUAL, format, 0x77fac);
    let bounds = t.and_b(shape, size);
    let valid = t.and_b(bounds, fmt);
    let bits = t.selk(valid, 0, fault::RESOURCE);
    t.fault(bits);
    let hi = t.opk(op::BITWISE_AND, upper, 65535);
    let base = t.pair(lo, hi);
    let bytes = t.cu64(1024);
    let align = t.cu(4);
    let (ok, start) = t.checked_range(base, align, bytes, valid);
    let exec = t.sreg(EXEC_LO);
    t.lanes(exec, |t, lane| {
        let index = t.vreg(0, lane);
        let offset = t.opk(op::SHIFT_LEFT_LOGICAL, index, 2);
        let dst = t.op(op::I_ADD, start, offset);
        for n in 0..4 {
            let value = t.vreg(first + n, lane);
            let word = t.opk(op::I_ADD, dst, n);
            t.window_store(word, value, None, ok);
        }
        Ok(())
    })
}

struct Compare {
    code: u32,
    dst: u32,
    src: [compare::Input; 2],
    abs: u32,
    neg: u32,
}

impl Compare {
    fn decode(
        word: u32,
        extra: Option<u32>,
        scalar: &[bool; 128],
        vector: &[bool; 256],
        scc: bool,
    ) -> Res<Self> {
        let long = word >> 26 == 0x34;
        let code = (word >> 17) & if long { 511 } else { 255 };
        if code >= 128 {
            return stop("unsupported compare encoding");
        }
        let (dst, a, b, abs, neg, literal) = if long {
            let Some(args) = extra else {
                return stop("truncated compare");
            };
            let dst = word & 255;
            if word & 0x1fc00 != 0
                || args & 0x9ffc0000 != 0
                || !dst.is_multiple_of(2)
                || !matches!(dst, 0..=102 | VCC_LO | EXEC_LO)
            {
                return stop("invalid floating compare operands");
            }
            (
                dst,
                args & 511,
                (args >> 9) & 511,
                (word >> 8) & 3,
                args >> 29,
                None,
            )
        } else {
            (VCC_LO, word & 511, 256 + ((word >> 9) & 255), 0, 0, extra)
        };
        let wide = code & 32 != 0;
        let operand = |src| match src {
            251 if scalar[VCC_LO as usize..VCC_LO as usize + 2]
                .iter()
                .all(|&v| v) =>
            {
                Ok(compare::Input::Zero(VCC_LO))
            }
            252 => Ok(compare::Input::Zero(EXEC_LO)),
            253 if scc => Ok(compare::Input::Scc),
            254 => stop("LDS_DIRECT requires launch LDS"),
            255 if wide => literal
                .map(|bits| compare::Input::Constant(u64::from(bits) << 32))
                .ok_or_else(|| {
                    LowerError::Unsupported(
                        "gfx7 compute: missing or forbidden FP64 literal".into(),
                    )
                }),
            _ => compare::Input::decode(src, wide, false, literal, scalar, vector),
        };
        let src = [operand(a)?, operand(b)?];
        if matches!(src, [compare::Input::Scalar(_), compare::Input::Scalar(_)]) && a != b {
            return stop("multiple floating compare scalar sources");
        }
        Ok(Self {
            code,
            dst,
            src,
            abs,
            neg,
        })
    }

    fn emit(&self, t: &mut Tx, invalid: u32) -> Res<()> {
        let exec = t.sreg(EXEC_LO);
        let zero = t.cu(0);
        let low = t.var(0);
        let high = t.var(0);
        t.lanes(exec, |t, lane| {
            let wide = self.code & 32 != 0;
            let [x, y] = self.src.map(|n| n.load(t, lane, wide));
            let [a, b] = [x, y].map(|bits| compare::signals(t, bits, wide, self.code & 64 != 0));
            let signal = t.or_b(a, b);
            let raised = t.bit(signal);
            let prior = t.ld(invalid);
            let sticky = t.op(op::BITWISE_OR, prior, raised);
            t.st(invalid, sticky);
            let bit = if wide {
                compare::double(t, [x, y], self)
            } else {
                float::compare(&mut t.m, self.code, x, y, self.abs, self.neg)
            };
            t.accumulate_bit(low, Some(high), zero, lane, bit);
            Ok(())
        })?;
        for (i, reg) in [(0, low), (1, high)] {
            let value = t.ld(reg);
            t.set_sreg(self.dst + i, value);
            if self.code & 16 != 0 {
                t.set_sreg(EXEC_LO + i, value);
            }
        }
        Ok(())
    }
}

pub(crate) fn compute_wave(code: &[u32], registers: Option<(u32, u32)>) -> Res<(Vec<u32>, u32)> {
    if let Some((sgprs, vgprs)) = registers
        && (!(7..=104).contains(&sgprs) || !(1..=256).contains(&vgprs))
    {
        return stop("invalid CI register allocation");
    }
    let [body @ .., 0xbf810000] = code else {
        return stop("missing S_ENDPGM");
    };
    let mut options = Options::compute_wave(7, [64, 1, 1], 0, 0);
    options.wave64 = true;
    let mut t = Tx::new(&options);
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    t.graphics_inputs(&options)?;
    let inactive = t.load_word(crate::lower::ABI_BASE_INSTANCE);
    let shift = t.opk(op::BITWISE_AND, inactive, 63);
    let all = t.cu64(u64::MAX);
    let active = t.op64(op::SHIFT_RIGHT_LOGICAL, all, shift);
    let lo = t.lo(active);
    let hi = t.hi(active);
    t.set_sreg(EXEC_LO, lo);
    t.set_sreg(EXEC_LO + 1, hi);
    let invalid = t.var(0);
    let mut scc = false;
    let mut scalar = [false; 128];
    scalar[..7].fill(true);
    scalar[126..].fill(true);
    let mut vector = [false; 256];
    vector[0] = true;
    let mut full = [false; 64];
    full[63] = true;
    let mut pending_lds = false;
    let mut words = body.iter().copied();
    while let Some(word) = words.next() {
        if word & 0xff800000 == 0xb9000000 {
            let dst = (word >> 16) & 127;
            if word & 0xffff != 3 || dst > 103 {
                return stop("only TRAPSTS.EXCP invalid to SGPR supported");
            }
            let status = t.ld(invalid);
            t.set_sreg(dst, status);
            scalar[dst as usize] = true;
            full[dst as usize / 2] = false;
        } else if word >> 16 == 0xbf82 && registers.is_some() {
            let mut left = word as u16 as i16;
            if left < 0 {
                return stop("backward branch in straight-line CI region");
            }
            while left > 0 {
                let Some(skipped) = words.next() else {
                    return stop("branch beyond CI program");
                };
                if skipped & 0xffffff00 != 0xbefc0300 || skipped as u8 == 255 {
                    return stop("branch skips unknown instruction length");
                }
                left -= 1;
            }
        } else if (word & 0xffffff00 == 0xbefc0300 || word >> 16 == 0x807c) && registers.is_some() {
            let add = word >> 16 == 0x807c;
            let literal = if word as u8 == 255 || (add && (word >> 8) as u8 == 255) {
                words.next()
            } else {
                None
            };
            relative::index(&mut t, word, &scalar, literal)?;
            scalar[124] = true;
            scc |= add;
        } else if word >> 23 == 0x17d && matches!((word >> 8) as u8, 46..=49) {
            let Some((sgprs, _)) = registers else {
                return stop("M0-relative move requires CI register allocation");
            };
            relative::scalar(&mut t, word, sgprs, &mut scalar, &mut full)?;
        } else if (word >> 25 == 0x3f && matches!((word >> 9) as u8, 66..=68))
            || (word >> 26 == 0x34 && matches!((word >> 17) & 511, 450..=452))
        {
            let Some((_, vgprs)) = registers else {
                return stop("M0-relative move requires CI register allocation");
            };
            if !scalar[124] {
                return stop("undefined M0 for vector indexing");
            }
            if pending_lds {
                return stop("relative VGPR access requires LDS wait");
            }
            let args = if word >> 26 == 0x34 {
                words.next()
            } else {
                None
            };
            relative::vector(&mut t, word, args, vgprs, &mut vector, full[63])?;
        } else if word >> 27 == 24 {
            let literal = if word & 511 == 255 {
                let Some(value) = words.next() else {
                    return stop("missing SMRD literal");
                };
                Some(value)
            } else {
                None
            };
            buffer::load(&mut t, word, literal, &mut scalar, &mut full)?;
        } else if word & 0xff800000 == 0xbe800000 && matches!((word >> 8) & 255, 0x24..=0x2b) {
            let literal = if word & 255 == 255 {
                words.next()
            } else {
                None
            };
            let dst = saveexec::emit(&mut t, word, literal, &scalar, scc)?;
            scalar[dst..dst + 2].fill(true);
            full[dst / 2] = full[63];
            full[63] = false;
            scc = true;
        } else if word & 0xff80ff00 == 0xbe800400 {
            let src = word & 255;
            let dst = (word >> 16) & 127;
            if !src.is_multiple_of(2)
                || src > 126
                || !scalar[src as usize]
                || !scalar[src as usize + 1]
                || !dst.is_multiple_of(2)
                || !matches!(dst, 8..=102 | 106 | 126)
            {
                return stop("invalid scalar pair move");
            }
            for i in 0..2 {
                let value = t.sreg(src + i);
                t.set_sreg(dst + i, value);
                scalar[(dst + i) as usize] = true;
            }
            full[dst as usize / 2] = full[src as usize / 2];
        } else if matches!(word >> 23, 0x16e | 0x170) {
            let dst = (word >> 16) & 127;
            if !matches!(dst, 0..=103 | 106..=107 | 124 | 126..=127) || !scalar[dst as usize] {
                return stop("undefined SOPK destination");
            }
            let old = t.sreg(dst);
            if word >> 23 == 0x16e {
                let le = t.testk(op::U_LESS_THAN_EQUAL, old, word & 0xffff);
                t.set_scc(le);
                scc = true;
            } else {
                let product = t.opk(op::I_MUL, old, word as i16 as u32);
                t.set_sreg(dst, product);
                full[dst as usize / 2] = false;
            }
        } else if word & 0xffffff00 == 0xbefc0300 {
            let src = (word & 255) as usize;
            let value = if src == 255 {
                let Some(bits) = words.next() else {
                    return stop("truncated M0 literal");
                };
                t.cu(bits)
            } else if src < scalar.len() && scalar[src] {
                t.sreg(src as u32)
            } else {
                return stop("undefined M0 input");
            };
            t.set_sreg(124, value);
            scalar[124] = true;
        } else if word & 0xffff0000 == 0xd8340000 {
            if !scalar[124] {
                return stop("DS_WRITE_B32 requires M0");
            }
            let Some(args) = words.next() else {
                return stop("truncated DS_WRITE_B32");
            };
            lds::write(&mut t, word & 65535, args, &vector)?;
            pending_lds = true;
        } else if let Some(code) = lane::opcode(word) {
            let extra = if word >> 26 == 0x34 || word & 511 == 255 {
                words.next()
            } else {
                None
            };
            match lane::emit(&mut t, code, word, extra, &scalar, &vector)? {
                lane::Write::Scalar(dst) => {
                    scalar[dst] = true;
                    full[dst / 2] = false;
                }
                lane::Write::Vector(dst) => vector[dst] |= full[63],
                lane::Write::OneLane => {}
            }
        } else if matches!(word >> 25, 0x25..=0x2a)
            || (word >> 26 == 0x34 && matches!(word >> 17 & 511, 0x125..=0x12a))
        {
            let extra = if word >> 26 == 0x34 || word & 511 == 255 {
                words.next()
            } else {
                None
            };
            let sources = compare::Sources {
                scalar: &scalar,
                vector: &vector,
                scc,
                pending_lds,
            };
            let (dst, mask) = carry::emit(&mut t, word, extra, sources)?;
            vector[dst] |= full[63];
            scalar[mask..mask + 2].fill(true);
            full[mask / 2] = false;
        } else if word >> 25 == 0x3e || word >> 26 == 0x34 {
            let long = word >> 26 == 0x34;
            let opcode = word >> 17 & if long { 511 } else { 255 };
            if opcode & !0x67 == 0x90 {
                let extra = if long || word & 511 == 255 {
                    words.next()
                } else {
                    None
                };
                let target =
                    compare::integer(&mut t, word, extra, &scalar, &vector, scc, pending_lds)?;
                scalar[target..target + 2].fill(true);
                full[target / 2] = false;
                full[63] = false;
                continue;
            }
            let next = if long || word & 511 == 255 {
                words.next()
            } else {
                None
            };
            let cmp = Compare::decode(word, next, &scalar, &vector, scc)?;
            cmp.emit(&mut t, invalid)?;
            let target = cmp.dst as usize;
            scalar[target..target + 2].fill(true);
            full[target / 2] = false;
            if cmp.code & 16 != 0 {
                full[63] = false;
            }
        } else if word >> 25 == 0x3f {
            let dst = (word >> 17) & 255;
            let src = word & 511;
            let op = (word >> 9) & 255;
            if dst == 0 || !matches!(op, 1 | 17) {
                return stop("unsupported vector destination or opcode");
            }
            let direct = if src == 254 {
                if pending_lds {
                    return stop("LDS_DIRECT requires S_WAITCNT");
                }
                Some(lds::direct(&mut t)?)
            } else {
                None
            };
            if (src < 256
                && direct.is_none()
                && !(src == 253 && scc)
                && (src >= 128 || !scalar[src as usize]))
                || (src >= 256 && !vector[(src - 256) as usize])
            {
                return stop("undefined vector source");
            }
            let exec = t.sreg(EXEC_LO);
            t.lanes(exec, |t, lane| {
                let mut x = if let Some(value) = direct {
                    value
                } else if src == 253 {
                    t.scc()
                } else if src < 256 {
                    t.sreg(src)
                } else {
                    t.vreg(src - 256, lane)
                };
                if op == 17 {
                    x = packed::convert(&mut t.m, 0x191, x, 0, false);
                }
                t.set_vreg(dst, lane, x);
                Ok(())
            })?;
            vector[dst as usize] |= full[63];
        } else if word == 0xe0782000 {
            let Some(args) = words.next() else {
                return stop("truncated buffer store");
            };
            let first = ((args >> 8) & 255) as usize;
            if args & 0xffff00ff != 0x80000000
                || first > 252
                || !vector[first..first + 4].iter().all(|&x| x)
            {
                return stop("unsupported buffer store operands");
            }
            store(&mut t, first as u32)?;
        } else if word >> 26 == 0x38 {
            let Some(args) = words.next() else {
                return stop("truncated MUBUF");
            };
            buffer::atomic(&mut t, word, args, &scalar, &vector)?;
        } else if word == 0xbf8c0000 {
            pending_lds = false;
        } else {
            return stop("unsupported instruction");
        }
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let blocks = u32::from(t.lds.is_some());
    Ok((t.finish(main, splice, false), blocks))
}
