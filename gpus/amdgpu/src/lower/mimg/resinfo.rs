use super::{EXEC_LO, Inst, Res, Tx, fault, glsl, op, unsupported};

struct View {
    width: u32,
    height: u32,
    layers: u32,
    base: u32,
    levels: u32,
    valid: u32,
    null: u32,
}

fn field(t: &mut Tx, word: u32, shift: u32, mask: u32) -> u32 {
    let bits = t.opk(op::SHIFT_RIGHT_LOGICAL, word, shift);
    t.opk(op::BITWISE_AND, bits, mask)
}

/// RDNA 2 §8.2.6, table 45. The caller owns the checked, retired T#;
/// the address, tile mode and texels are not inputs to this query.
fn view(t: &mut Tx, start: u32, dim: u32) -> View {
    let w: [u32; 8] = std::array::from_fn(|k| t.sreg(start + k as u32));
    let mut bits = w[0];
    for &word in &w[1..] {
        bits = t.op(op::BITWISE_OR, bits, word);
    }
    let null = t.testk(op::I_EQUAL, bits, 0);
    let low = t.opk(op::SHIFT_RIGHT_LOGICAL, w[1], 30);
    let high = t.opk(op::BITWISE_AND, w[2], 0xfff);
    let high = t.opk(op::SHIFT_LEFT_LOGICAL, high, 2);
    let width = t.op(op::BITWISE_OR, low, high);
    let width = t.opk(op::I_ADD, width, 1);
    let height = field(t, w[2], 14, 0x3fff);
    let height = t.opk(op::I_ADD, height, 1);
    let base = field(t, w[3], 12, 15);
    let last = field(t, w[3], 16, 15);
    let max_mip = field(t, w[5], 4, 15);
    let levels = t.op(op::I_SUB, last, base);
    let levels = t.opk(op::I_ADD, levels, 1);
    let ty = t.opk(op::SHIFT_RIGHT_LOGICAL, w[3], 28);
    let mut valid = t.testk(op::I_EQUAL, ty, 8 + dim);
    let layout = t.opk(op::BITWISE_AND, w[2], 0xf000_3000);
    for good in [
        t.testk(op::I_EQUAL, layout, 0x8000_0000),
        t.test(op::U_LESS_THAN_EQUAL, base, last),
        t.test(op::U_LESS_THAN_EQUAL, last, max_mip),
    ] {
        valid = t.and_b(valid, good);
    }
    let layers = if dim == 5 {
        let first = field(t, w[4], 16, 0x1fff);
        let end = t.opk(op::BITWISE_AND, w[4], 0x1fff);
        let ordered = t.test(op::U_LESS_THAN_EQUAL, first, end);
        valid = t.and_b(valid, ordered);
        let count = t.op(op::I_SUB, end, first);
        t.opk(op::I_ADD, count, 1)
    } else {
        t.cu(1)
    };
    View {
        width,
        height,
        layers,
        base,
        levels,
        valid,
        null,
    }
}

impl Tx {
    /// RDNA 2 §12.16. Validate every active mip before writing any
    /// destination. This includes the case where VADDR aliases VDATA.
    pub(in crate::lower) fn wave_resinfo(&mut self, i: &Inst, worker: Option<u32>) -> Res<()> {
        let [w, z, ..] = i.raw;
        let dim = self.ifield(i, "DIM")?;
        let components = match dim {
            0 => 9,
            1 => 11,
            5 => 15,
            _ => return unsupported(i, "RESINFO dimension"),
        };
        if i.encoding().name != "ENC_MIMG" || w & !0x0f38 != 0xf038_0000 || z >> 21 != 0 {
            return unsupported(i, "RESINFO controls");
        }
        let mask = self.ifield(i, "DMASK")?;
        if mask == 0 || mask & !components != 0 {
            return unsupported(i, "RESINFO components");
        }
        let start = 4 * self.ifield(i, "SRSRC")?;
        let dst = self.ifield(i, "VDATA")?;
        let addr = self.ifield(i, "VADDR")?;
        if start > 96 || dst + mask.count_ones() > 256 {
            return unsupported(i, "RESINFO register span");
        }
        let exec = self.sreg(EXEC_LO);
        let active = self.image_active(exec);
        self.when(active, |t| {
            let desc = view(t, start, dim);
            let zero = t.cu(0);
            let one = t.cu(1);
            let peak = t.var(0);
            t.st(peak, zero);
            t.lanes(exec, |t, lane| {
                let mip = t.vreg(addr, lane);
                let prev = t.ld(peak);
                let next = t.ext(t.u32t, glsl::U_MAX, &[prev, mip]);
                t.st(peak, next);
                Ok(())
            })?;
            let mip = t.ld(peak);
            let inside = t.test(op::U_LESS_THAN, mip, desc.levels);
            let valid = t.and_b(desc.valid, inside);
            let ok = t.or_b(desc.null, valid);
            let bad = t.not_b(ok);
            if let Some(ptr) = worker {
                let old = t.ld(ptr);
                let failed = t.opk(op::BITWISE_OR, old, crate::lower::tx::FAST_IMAGE_FAULT);
                let next = t.sel(bad, failed, old);
                t.st(ptr, next);
            } else {
                t.fault_if(bad, fault::IMAGE);
            }
            t.when(ok, |t| {
                t.lanes(exec, |t, lane| {
                    let mip = t.vreg(addr, lane);
                    let mip = t.sel(desc.null, zero, mip);
                    let shift = t.op(op::I_ADD, desc.base, mip);
                    let [x, y] = [desc.width, desc.height].map(|n| {
                        let scaled = t.op(op::SHIFT_RIGHT_LOGICAL, n, shift);
                        t.ext(t.u32t, glsl::U_MAX, &[one, scaled])
                    });
                    let mut out = dst;
                    for (k, value) in [x, y, desc.layers, desc.levels].into_iter().enumerate() {
                        if mask & (1 << k) != 0 {
                            let value = t.sel(desc.null, zero, value);
                            t.set_vreg(out, lane, value);
                            out += 1;
                        }
                    }
                    Ok(())
                })
            })
        })
    }
}
