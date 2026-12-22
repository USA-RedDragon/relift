//! Tensor-core matrix multiply-accumulate: HMMA.16816.F16 and
//! HMMA.1688.F16.
//!
//! The fragments are the PTX `mma.m16n8k16` and `mma.m16n8k8` layouts:
//! lane `t` (group `g = t / 4`, thread `q = t % 4`) holds A rows `g` and
//! `g + 8` at columns `2q`, `2q + 1` (and `2q + 8`, `2q + 9`), B column `g`
//! at rows `2q`, `2q + 1` (and `2q + 8`, `2q + 9`), and C and D rows `g` and
//! `g + 8` at columns `2q`, `2q + 1`. Each lane gathers the A rows and B
//! columns it needs from the other lanes of the warp.
//!
//! The arithmetic is the one measured on the hardware. Each group of eight
//! products is one fused step: the products are exact, every product and
//! the accumulator are aligned to a grid 24 bits below the largest exponent
//! among them (the sum of the two input exponents for a product, before
//! normalizing; zero terms do not count) and cut toward zero to that grid,
//! the sum is exact, and it is rounded to half precision to nearest even,
//! a zero result being `+0`. The K = 16 shape is two such steps, the first
//! result rounded to half precision before the second. A NaN input, an
//! infinity times zero or infinities of both signs give `0x7fff`; otherwise
//! an infinite input gives that infinity.
//!
//! Where the runtime's probe measured that the host's cooperative matrix
//! multiply-adds give these results ([`HostProfile::coop_hmma`]) and warps
//! are 32-wide subgroups, HMMA is one `OpCooperativeMatrixMulAddKHR` on
//! matrices built from the lanes' registers instead: each lane's
//! components are its fragment's halves in register order, except that the
//! K = 16 A takes registers 0, 2, 1, 3 (the order the probe checks).
//!
//! [`HostProfile::coop_hmma`]: crate::translate::HostProfile::coop_hmma

pub(super) mod narrow;
pub(super) mod rdna;
use super::{Ctx, Res, bad};
use crate::program::Stage;
use crate::spirv::{glsl, op};
use crate::translate::host::WarpPath;
use crate::{Inst, Operand};

const FUNCTION_PARAMETER: u16 = 55;
const FUNCTION_CALL: u16 = 57;
const RETURN_VALUE: u16 = 254;
const DOT8_KEY: u32 = 0x4_0000;
const DOT8_FLOAT_KEY: u32 = 0x4_0001;
const HMMA_KEY: u32 = 0x4_0010;
const HMMA_COOP_KEY: u32 = 0x8;
/// The step functions are called, not inlined (`DontInline`): a program
/// has hundreds of HMMA and eight steps each, and inlined they made
/// binaries of megabytes and drivers compile for minutes.
const DOT8_CONTROL: u32 = 2;
const NO_EXP: u32 = -64i32 as u32;
const COMPOSITE_INSERT: u16 = 82;
const CAP_FLOAT16: u32 = 9;
const CAP_COOPERATIVE_MATRIX: u32 = 6022;
const USE_A: u32 = 0;
const USE_B: u32 = 1;
const USE_ACCUMULATOR: u32 = 2;

pub(crate) fn inst(c: &mut Ctx, i: &Inst) -> Option<Res<()>> {
    Some(match i.mnemonic {
        "HMMA" => hmma(c, i),
        _ => return None,
    })
}

fn reg_of(o: &Operand) -> Res<u8> {
    match o {
        Operand::Reg(n, m) if !m.neg && !m.abs && !m.not => Ok(*n),
        o => bad(format!("HMMA operand {o}")),
    }
}

pub(super) fn shared_site(c: &mut Ctx, insts: &[Inst], range: std::ops::Range<usize>) -> Res<bool> {
    if !c.hmma_callable()
        || c.coop_hmma_ok()
        || (c.host.rdna_wmma
            && c.stage == Stage::Compute
            && c.iface.host.warp == WarpPath::Subgroup)
        || c.simt_pass().is_some()
        || c.trace.spec.is_some()
        || c.debug.on
    {
        return Ok(false);
    }
    let mut shape = None;
    let mut sites = Vec::new();
    for k in range.clone() {
        let i = &insts[k];
        if i.mnemonic != "HMMA"
            || i.guard.is_some()
            || i.mods
                .iter()
                .any(|m| !matches!(*m, "1688" | "16816" | "F16"))
        {
            continue;
        }
        let [d, a, b, acc] = i.ops.as_slice() else {
            continue;
        };
        let k16 = i.mods.contains(&"16816");
        if *shape.get_or_insert(k16) == k16 {
            sites.push((k, [reg_of(d)?, reg_of(a)?, reg_of(b)?, reg_of(acc)?]));
        }
    }
    if sites.len() < 2 || sites.len() > 30_000 {
        return Ok(false);
    }
    let (na, nb) = if shape == Some(true) { (4, 2) } else { (2, 1) };
    let helper = c.hmma_fn(na, nb, false);
    let u = c.u32t();
    let bt = c.boolt();
    let v2 = c.m.t_vec(u, 2);
    let outs = [c.m.id(), c.m.id()];
    c.locals.extend(outs);
    let zero = c.m.c_u32(0);
    let one = c.m.c_u32(1);
    let n = c.m.c_u32(sites.len() as u32);
    let [entry, head, body, call, cont, exit, next] = [(); 7].map(|_| c.m.id());
    let labels: Vec<_> = sites.iter().map(|_| c.m.id()).collect();
    c.m.emit_void(op::BRANCH, &[entry]);
    c.m.emit_void(op::LABEL, &[entry]);
    c.m.emit_void(op::BRANCH, &[head]);
    c.m.emit_void(op::LABEL, &[head]);
    let index = c.m.emit(op::PHI, u, &[zero, entry, next, cont]);
    c.m.emit_void(op::LOOP_MERGE, &[exit, cont, 2]);
    c.m.emit_void(op::BRANCH, &[body]);
    c.m.emit_void(op::LABEL, &[body]);
    c.m.emit_void(op::SELECTION_MERGE, &[call, 0]);
    let mut selector = vec![index, labels[labels.len() - 1]];
    for (k, &label) in labels[..labels.len() - 1].iter().enumerate() {
        selector.extend([k as u32, label]);
    }
    c.m.emit_void(op::SWITCH, &selector);
    let store = |c: &mut Ctx, d| {
        if d != 255 {
            for (k, p) in outs.into_iter().enumerate() {
                let v = c.m.emit(op::LOAD, u, &[p]);
                c.store_reg(d + k as u8, v);
            }
        }
    };
    let mut incoming = vec![Vec::with_capacity(2 * sites.len()); na + nb + 2];
    let mut start = range.start;
    for (k, (&(at, [_, a, b, acc]), &label)) in sites.iter().zip(&labels).enumerate() {
        c.m.emit_void(op::LABEL, &[label]);
        if k != 0 {
            c.pc = 16 * sites[k - 1].0 as u64;
            store(c, sites[k - 1].1[0]);
        }
        for (pc, i) in insts.iter().enumerate().take(at).skip(start) {
            c.guarded(i, 16 * pc as u64)?;
        }
        start = at + 1;
        c.pc = 16 * at as u64;
        let end = c.m.block();
        for (values, (base, offset)) in incoming.iter_mut().zip(
            (0..na)
                .map(|j| (a, j))
                .chain((0..nb).map(|j| (b, j)))
                .chain((0..2).map(|j| (acc, j))),
        ) {
            let v = if base == 255 {
                zero
            } else {
                c.load_reg(base + offset as u8)
            };
            values.extend([v, end]);
        }
        c.m.emit_void(op::BRANCH, &[call]);
    }
    c.m.emit_void(op::LABEL, &[call]);
    let mut args = vec![helper];
    args.extend(incoming.iter().map(|edges| c.m.emit(op::PHI, u, edges)));
    let value = c.m.emit(FUNCTION_CALL, v2, &args);
    for (k, p) in outs.into_iter().enumerate() {
        let v = c.m.emit(op::COMPOSITE_EXTRACT, u, &[value, k as u32]);
        c.m.emit_void(op::STORE, &[p, v]);
    }
    c.m.emit_void(op::BRANCH, &[cont]);
    c.m.emit_void(op::LABEL, &[cont]);
    c.m.emit_void(op::I_ADD, &[u, next, index, one]);
    let more = c.m.emit(op::U_LESS_THAN, bt, &[next, n]);
    c.m.emit_void(op::BRANCH_CONDITIONAL, &[more, head, exit]);
    c.m.emit_void(op::LABEL, &[exit]);
    let (at, regs) = sites[sites.len() - 1];
    c.pc = 16 * at as u64;
    store(c, regs[0]);
    for (pc, i) in insts.iter().enumerate().take(range.end).skip(start) {
        c.guarded(i, 16 * pc as u64)?;
    }
    Ok(true)
}

fn hmma(c: &mut Ctx, i: &Inst) -> Res<()> {
    let mut k16 = false;
    let mut fp32 = false;
    let native =
        c.host.rdna_wmma && c.stage == Stage::Compute && c.iface.host.warp == WarpPath::Subgroup;
    for m in &i.mods {
        match *m {
            "16816" => k16 = true,
            "F32" if native => fp32 = true,
            "1688" | "F16" => {}
            m => return bad(format!("HMMA.{m}")),
        }
    }
    if i.ops.len() != 4 {
        return bad("HMMA operands");
    }
    if let (Some(bank), Some(args)) = (c.matrix_bank, c.matrix_args) {
        return c.matrix_step(bank, args, k16);
    }
    let d = reg_of(&i.ops[0])?;
    let ra = reg_of(&i.ops[1])?;
    let rb = reg_of(&i.ops[2])?;
    let rc = reg_of(&i.ops[3])?;
    let (na, nb) = if k16 { (4, 2) } else { (2, 1) };
    let load = |c: &mut Ctx, r: u8, k: u8| {
        if r == 255 {
            c.m.c_u32(0)
        } else {
            c.load_reg(r + k)
        }
    };
    let a: Vec<u32> = (0..na).map(|k| load(c, ra, k)).collect();
    let b: Vec<u32> = (0..nb).map(|k| load(c, rb, k)).collect();
    let acc: Vec<u32> = (0..if fp32 { 4 } else { 2 })
        .map(|k| load(c, rc, k))
        .collect();
    let out = if native {
        rdna::record(c, &a, &b, &acc)
    } else if c.hmma_callable() {
        let f = c.hmma_fn(usize::from(na), usize::from(nb), c.coop_hmma_ok());
        let u = c.u32t();
        let v2 = c.m.t_vec(u, 2);
        let mut args = vec![f];
        args.extend_from_slice(&a);
        args.extend_from_slice(&b);
        args.extend_from_slice(&acc);
        let r = c.m.emit(FUNCTION_CALL, v2, &args);
        (0..2)
            .map(|k| c.m.emit(op::COMPOSITE_EXTRACT, u, &[r, k]))
            .collect()
    } else {
        c.hmma_body(&a, &b, &acc)
    };
    if d != 255 {
        for (k, &v) in out.iter().enumerate() {
            c.store_reg(d + k as u8, v);
        }
    }
    Ok(())
}

impl Ctx {
    /// Whether an HMMA is a cooperative matrix multiply-add (see the module
    /// docs): the host's probe passed, the stage is compute and a warp is a
    /// full 32-wide subgroup.
    fn coop_hmma_ok(&self) -> bool {
        self.host.coop_hmma
            && self.stage == Stage::Compute
            && self.iface.host.warp == WarpPath::Subgroup
    }

    /// Whether an HMMA can be a call of [`Ctx::hmma_fn`]: on the paths whose
    /// lane exchange is a subgroup shuffle, which reads nothing of the
    /// caller's function.
    fn hmma_callable(&self) -> bool {
        matches!(
            self.iface.host.warp,
            WarpPath::Subgroup | WarpPath::Cluster | WarpPath::Invariant
        ) && !self.stage.is_mesh_pipeline()
    }

    /// The helper `hmma(a0.., b0.., c0, c1)` of one shape (`na` words of A,
    /// `nb` of B): the whole of an HMMA, returning D's two words, as one
    /// cooperative matrix multiply-add when `coop` holds and otherwise as
    /// its lane exchange and its fused steps. It is called, not inlined
    /// (`DontInline`): a program of hundreds of HMMA inlined made the host
    /// driver compile for tens of seconds.
    fn hmma_fn(&mut self, na: usize, nb: usize, coop: bool) -> u32 {
        let key = HMMA_KEY + na as u32 + if coop { HMMA_COOP_KEY } else { 0 };
        if let Some(&f) = self.builtins.get(&key) {
            return f;
        }
        let saved = std::mem::take(&mut self.m.body);
        let saved_vars = self.m.suspend_vars();
        let u = self.u32t();
        let v2 = self.m.t_vec(u, 2);
        let params = vec![u; na + nb + 2];
        let fnt = self.m.t_fn_args(v2, &params);
        let id = self.m.id();
        self.m.emit_void(op::FUNCTION, &[v2, id, DOT8_CONTROL, fnt]);
        let ps: Vec<u32> = (0..na + nb + 2)
            .map(|_| self.m.emit(FUNCTION_PARAMETER, u, &[]))
            .collect();
        let entry = self.m.id();
        self.m.emit_void(op::LABEL, &[entry]);
        let (a, b, acc) = (&ps[..na], &ps[na..na + nb], &ps[na + nb..]);
        let out = if coop {
            coop_body(self, a, b, acc)
        } else {
            self.hmma_body(a, b, acc)
        };
        let r = self.m.emit(op::COMPOSITE_CONSTRUCT, v2, &out);
        self.m.emit_void(RETURN_VALUE, &[r]);
        self.m.emit_void(op::FUNCTION_END, &[]);
        let body = std::mem::replace(&mut self.m.body, saved);
        self.m.restore_vars(saved_vars);
        self.funcs.extend(body);
        self.builtins.insert(key, id);
        id
    }

    /// An HMMA's D words from its A, B and C words: each lane gathers the A
    /// rows and B columns it needs from the other lanes and runs the fused
    /// steps.
    fn hmma_body(&mut self, a: &[u32], b: &[u32], acc: &[u32]) -> Vec<u32> {
        let c = self;
        let u = c.u32t();
        let nb = b.len() as u8;
        let lane = c.lane_id();
        let k2 = c.m.c_u32(2);
        let k3 = c.m.c_u32(3);
        let g = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lane, k2]);
        let q = c.m.emit(op::BITWISE_AND, u, &[lane, k3]);
        let (arows, bcols) = if c.host.hmma_staged && c.can_stage_quads() {
            let k1 = c.m.c_u32(1);
            let q2 = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[q, k1]);
            let q21 = c.m.emit(op::BITWISE_OR, u, &[q2, k1]);
            let na = a.len();
            let mut reads: Vec<(usize, u32)> = (0..na).map(|i| (i, g)).collect();
            for s in 0..b.len() {
                reads.push((na + s, q2));
                reads.push((na + s, q21));
            }
            let regs: Vec<u32> = a.iter().chain(b).copied().collect();
            let quads = c.stage_quads(&regs, &reads);
            let words = |c: &mut Ctx, v: u32| -> Vec<u32> {
                (0..4)
                    .map(|j| c.m.emit(op::COMPOSITE_EXTRACT, u, &[v, j]))
                    .collect()
            };
            let arows: Vec<Vec<u32>> = quads[..na].iter().map(|&v| words(c, v)).collect();
            let bcols: Vec<Vec<Vec<u32>>> = quads[na..]
                .chunks(2)
                .map(|p| p.iter().map(|&v| words(c, v)).collect())
                .collect();
            (arows, bcols)
        } else {
            let row_lanes: Vec<u32> = (0..4)
                .map(|j| {
                    let base = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[g, k2]);
                    let kj = c.m.c_u32(j);
                    c.m.emit(op::BITWISE_OR, u, &[base, kj])
                })
                .collect();
            let col_lanes: Vec<Vec<u32>> = (0..2)
                .map(|h| {
                    let k1 = c.m.c_u32(1);
                    let n2 = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[q, k1]);
                    let kh = c.m.c_u32(h);
                    let n = c.m.emit(op::BITWISE_OR, u, &[n2, kh]);
                    let base = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[n, k2]);
                    (0..4)
                        .map(|j| {
                            let kj = c.m.c_u32(j);
                            c.m.emit(op::BITWISE_OR, u, &[base, kj])
                        })
                        .collect()
                })
                .collect();
            let arows: Vec<Vec<u32>> = a.iter().map(|&v| c.shuffle_set(v, &row_lanes)).collect();
            let bcols: Vec<Vec<Vec<u32>>> = b
                .iter()
                .map(|&v| col_lanes.iter().map(|ls| c.shuffle_set(v, ls)).collect())
                .collect();
            (arows, bcols)
        };
        // A driver may inline even DontInline. Keep a single, branchless
        // dot in the loop: the integer model also handles every NaN and
        // infinity, with no second (finite-only) path for the driver to clone.
        if c.collecting() {
            return Vec::new();
        }
        let looped = c.loop_hmma && (c.hmma_callable() || c.matrix_args.is_some());
        let dot = if c.host.native_f16 && !looped {
            c.dot8_float_fn()
        } else {
            c.dot8_fn()
        };
        if looped {
            return c.loop_dots(dot, &arows, &bcols, acc);
        }
        let k16c = c.m.c_u32(16);
        let mut out = Vec::new();
        for (half_row, &accw) in acc.iter().enumerate() {
            let mut halves = Vec::new();
            for (h, bh) in bcols[0].iter().enumerate() {
                let off = c.m.c_u32(16 * h as u32);
                let mut r = c.m.emit(op::BIT_FIELD_U_EXTRACT, u, &[accw, off, k16c]);
                for step in 0..nb {
                    let aw = &arows[half_row + 2 * usize::from(step)];
                    let bw = if step == 0 { bh } else { &bcols[1][h] };
                    let mut args = vec![dot, r];
                    args.extend_from_slice(aw);
                    args.extend_from_slice(bw);
                    r = c.m.emit(FUNCTION_CALL, u, &args);
                }
                halves.push(r);
            }
            let hi = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[halves[1], k16c]);
            out.push(c.m.emit(op::BITWISE_OR, u, &[halves[0], hi]));
        }
        out
    }
    /// Emit one dot site, even after a driver inlines all the helpers. The
    /// uniform loop visits (row, half, K step) in that order. In particular
    /// the second K step reads the *rounded* half written by the first.
    fn loop_dots(
        &mut self,
        dot: u32,
        a: &[Vec<u32>],
        b: &[Vec<Vec<u32>>],
        acc: &[u32],
    ) -> Vec<u32> {
        let u = self.u32t();
        let steps = b.len() as u32;
        let zero = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let width = self.m.c_u32(16);
        let entry = self.m.id();
        let header = self.m.id();
        let body = self.m.id();
        let cont = self.m.id();
        let merge = self.m.id();
        let next = self.m.id();
        let result = [self.m.id(), self.m.id()];
        self.m.emit_void(op::BRANCH, &[entry]);
        self.m.emit_void(op::LABEL, &[entry]);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        let i = self.m.emit(op::PHI, u, &[zero, entry, next, cont]);
        let words = [0, 1].map(|r| self.m.emit(op::PHI, u, &[acc[r], entry, result[r], cont]));
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 2]); // DontUnroll
        self.m.emit_void(op::BRANCH, &[body]);
        self.m.emit_void(op::LABEL, &[body]);
        let row = self.mbk(op::U_GREATER_THAN_EQUAL, i, 2 * steps);
        let half_bit = self.mk(op::BITWISE_AND, i, steps);
        let high = self.mbk(op::I_NOT_EQUAL, half_bit, 0);
        let step_bit = self.mk(op::BITWISE_AND, i, steps - 1);
        let second = self.mbk(op::I_NOT_EQUAL, step_bit, 0);
        let word = self.msel(row, words[1], words[0]);
        let offset = self.msel(high, width, zero);
        let half = self
            .m
            .emit(op::BIT_FIELD_U_EXTRACT, u, &[word, offset, width]);
        let mut args = vec![dot, half];
        for (j, (&a0, &a1)) in a[0][..4].iter().zip(&a[1][..4]).enumerate() {
            let lo = self.msel(row, a1, a0);
            args.push(if steps == 2 {
                let hi = self.msel(row, a[3][j], a[2][j]);
                self.msel(second, hi, lo)
            } else {
                lo
            });
        }
        for (j, (&b0, &b1)) in b[0][0][..4].iter().zip(&b[0][1][..4]).enumerate() {
            let lo = self.msel(high, b1, b0);
            args.push(if steps == 2 {
                let hi = self.msel(high, b[1][1][j], b[1][0][j]);
                self.msel(second, hi, lo)
            } else {
                lo
            });
        }
        let r = self.m.emit(FUNCTION_CALL, u, &args);
        let updated = self
            .m
            .emit(op::BIT_FIELD_INSERT, u, &[word, r, offset, width]);
        self.m
            .emit_void(op::SELECT, &[u, result[0], row, words[0], updated]);
        self.m
            .emit_void(op::SELECT, &[u, result[1], row, updated, words[1]]);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        self.m.emit_void(op::I_ADD, &[u, next, i, one]);
        let more = self.mbk(op::U_LESS_THAN, next, 4 * steps);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[more, header, merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        result.to_vec()
    }

    /// The helper `dot8(acc, a0..a3, b0..b3)`: one fused step of eight
    /// half-precision products (the halves of the packed words, low first)
    /// added to the half-precision `acc`, returned as half-precision bits.
    fn dot8_fn(&mut self) -> u32 {
        if let Some(&f) = self.builtins.get(&DOT8_KEY) {
            return f;
        }
        let saved = std::mem::take(&mut self.m.body);
        let saved_vars = self.m.suspend_vars();
        let u = self.u32t();
        let fnt = self.m.t_fn_args(u, &[u; 9]);
        let id = self.m.id();
        self.m.emit_void(op::FUNCTION, &[u, id, DOT8_CONTROL, fnt]);
        let ps: Vec<u32> = (0..9)
            .map(|_| self.m.emit(FUNCTION_PARAMETER, u, &[]))
            .collect();
        let entry = self.m.id();
        self.m.emit_void(op::LABEL, &[entry]);
        let r = if self.loop_hmma && self.host.native_f16 && self.host.signed_zero_inf_nan_preserve
        {
            self.use_native_f16();
            self.dot8_float_body(ps[0], &ps[1..5], &ps[5..9], true)
        } else {
            self.dot8_body(ps[0], &ps[1..5], &ps[5..9])
        };
        self.m.emit_void(RETURN_VALUE, &[r]);
        self.m.emit_void(op::FUNCTION_END, &[]);
        let body = std::mem::replace(&mut self.m.body, saved);
        self.m.restore_vars(saved_vars);
        self.funcs.extend(body);
        self.builtins.insert(DOT8_KEY, id);
        id
    }

    fn mu(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let u = self.u32t();
        self.m.emit(opc, u, &[a, b])
    }

    fn mk(&mut self, opc: u16, a: u32, k: u32) -> u32 {
        let kk = self.m.c_u32(k);
        self.mu(opc, a, kk)
    }

    fn mb(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let t = self.boolt();
        self.m.emit(opc, t, &[a, b])
    }

    fn mbk(&mut self, opc: u16, a: u32, k: u32) -> u32 {
        let kk = self.m.c_u32(k);
        self.mb(opc, a, kk)
    }

    fn msel(&mut self, p: u32, a: u32, b: u32) -> u32 {
        let u = self.u32t();
        self.select(u, p, a, b)
    }

    fn mlog(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let t = self.boolt();
        self.m.emit(opc, t, &[a, b])
    }

    /// Sign bit, biased exponent (1 for denormals), significand with the
    /// implicit bit, and the NaN, infinity and zero flags of half `h`.
    fn half_parts(&mut self, h: u32) -> [u32; 6] {
        let sign = self.mk(op::SHIFT_RIGHT_LOGICAL, h, 15);
        let e = self.mk(op::SHIFT_RIGHT_LOGICAL, h, 10);
        let e = self.mk(op::BITWISE_AND, e, 31);
        let m = self.mk(op::BITWISE_AND, h, 1023);
        let sub = self.mbk(op::I_EQUAL, e, 0);
        let one = self.m.c_u32(1);
        let ex = self.msel(sub, one, e);
        let im = self.mk(op::BITWISE_OR, m, 1024);
        let sig = self.msel(sub, m, im);
        let special = self.mbk(op::I_EQUAL, e, 31);
        let mz = self.mbk(op::I_EQUAL, m, 0);
        let mnz = self.mbk(op::I_NOT_EQUAL, m, 0);
        let nan = self.mlog(op::LOGICAL_AND, special, mnz);
        let inf = self.mlog(op::LOGICAL_AND, special, mz);
        let mag = self.mk(op::BITWISE_AND, h, 0x7fff);
        let zero = self.mbk(op::I_EQUAL, mag, 0);
        [sign, ex, sig, nan, inf, zero]
    }

    fn dot8_body(&mut self, acc: u32, a: &[u32], b: &[u32]) -> u32 {
        let u = self.u32t();
        let k16 = self.m.c_u32(16);
        let z = self.m.c_u32(0);
        let fls = self.m.c_bool(false);
        let half = |c: &mut Ctx, w: &[u32], k: usize| {
            let off = c.m.c_u32(16 * (k as u32 & 1));
            c.m.emit(op::BIT_FIELD_U_EXTRACT, u, &[w[k / 2], off, k16])
        };
        let mut terms = Vec::new();
        let mut nan = fls;
        let mut pos = fls;
        let mut neg = fls;
        let none = self.m.c_u32(NO_EXP);
        let mut big = none;
        for k in 0..8 {
            let ha = half(self, a, k);
            let hb = half(self, b, k);
            let [sa, ea, ma, na, ia, za] = self.half_parts(ha);
            let [sb, eb, mb, nb, ib, zb] = self.half_parts(hb);
            let s = self.mu(op::BITWISE_XOR, sa, sb);
            let e = self.mu(op::I_ADD, ea, eb);
            let e = self.mk(op::I_SUB, e, 15);
            let m = self.mu(op::I_MUL, ma, mb);
            let n1 = self.mlog(op::LOGICAL_OR, na, nb);
            let n2 = self.mlog(op::LOGICAL_AND, ia, zb);
            let n3 = self.mlog(op::LOGICAL_AND, za, ib);
            let n12 = self.mlog(op::LOGICAL_OR, n1, n2);
            let pn = self.mlog(op::LOGICAL_OR, n12, n3);
            nan = self.mlog(op::LOGICAL_OR, nan, pn);
            let any_inf = self.mlog(op::LOGICAL_OR, ia, ib);
            let t = self.boolt();
            let not_nan = self.m.emit(op::LOGICAL_NOT, t, &[pn]);
            let pi = self.mlog(op::LOGICAL_AND, any_inf, not_nan);
            let sneg = self.mbk(op::I_NOT_EQUAL, s, 0);
            let spos = self.m.emit(op::LOGICAL_NOT, t, &[sneg]);
            let p_pos = self.mlog(op::LOGICAL_AND, pi, spos);
            let p_neg = self.mlog(op::LOGICAL_AND, pi, sneg);
            pos = self.mlog(op::LOGICAL_OR, pos, p_pos);
            neg = self.mlog(op::LOGICAL_OR, neg, p_neg);
            let nz = self.mbk(op::I_NOT_EQUAL, m, 0);
            let ek = self.msel(nz, e, none);
            big = self.ext(u, glsl::S_MAX, &[big, ek]);
            terms.push((sneg, e, m, 4));
        }
        let [sc, ec, mc, ncn, ic, _] = self.half_parts(acc);
        nan = self.mlog(op::LOGICAL_OR, nan, ncn);
        let scn = self.mbk(op::I_NOT_EQUAL, sc, 0);
        let t = self.boolt();
        let scp = self.m.emit(op::LOGICAL_NOT, t, &[scn]);
        let c_pos = self.mlog(op::LOGICAL_AND, ic, scp);
        let c_neg = self.mlog(op::LOGICAL_AND, ic, scn);
        pos = self.mlog(op::LOGICAL_OR, pos, c_pos);
        neg = self.mlog(op::LOGICAL_OR, neg, c_neg);
        let both = self.mlog(op::LOGICAL_AND, pos, neg);
        nan = self.mlog(op::LOGICAL_OR, nan, both);
        let cnz = self.mbk(op::I_NOT_EQUAL, mc, 0);
        let eck = self.msel(cnz, ec, none);
        big = self.ext(u, glsl::S_MAX, &[big, eck]);
        terms.push((scn, ec, mc, 14));
        let mut sum = z;
        for (sneg, e, m, lead) in terms {
            let d = self.mu(op::I_SUB, big, e);
            let left = self.mk(op::I_SUB, d, lead);
            let left = self.m.emit(op::S_NEGATE, u, &[left]);
            let lpos = self.mbk(op::S_GREATER_THAN, left, 0);
            let k31 = self.m.c_u32(31);
            let lsh = self.ext(u, glsl::U_MIN, &[left, k31]);
            let up = self.mu(op::SHIFT_LEFT_LOGICAL, m, lsh);
            let right = self.m.emit(op::S_NEGATE, u, &[left]);
            let far = self.mbk(op::U_GREATER_THAN_EQUAL, right, 32);
            let rsh = self.ext(u, glsl::U_MIN, &[right, k31]);
            let down = self.mu(op::SHIFT_RIGHT_LOGICAL, m, rsh);
            let down = self.msel(far, z, down);
            let v = self.msel(lpos, up, down);
            let nv = self.m.emit(op::S_NEGATE, u, &[v]);
            let v = self.msel(sneg, nv, v);
            sum = self.mu(op::I_ADD, sum, v);
        }
        let r = self.dot8_round(sum, big);
        let pinf = self.m.c_u32(0x7c00);
        let ninf = self.m.c_u32(0xfc00);
        let qnan = self.m.c_u32(0x7fff);
        let r = self.msel(pos, pinf, r);
        let r = self.msel(neg, ninf, r);
        self.msel(nan, qnan, r)
    }

    /// The exact sum `sum` of a step's terms on the grid of `big` (see the
    /// module documentation) rounded to half precision to nearest even, a
    /// zero being `+0`.
    fn dot8_round(&mut self, sum: u32, big: u32) -> u32 {
        let u = self.u32t();
        let z = self.m.c_u32(0);
        let sneg = self.mbk(op::S_LESS_THAN, sum, 0);
        let nsum = self.m.emit(op::S_NEGATE, u, &[sum]);
        let mag = self.msel(sneg, nsum, sum);
        let l = self.ext(u, glsl::FIND_U_MSB, &[mag]);
        let ev = self.mu(op::I_ADD, l, big);
        let ev = self.mk(op::I_SUB, ev, 24);
        let k1 = self.m.c_u32(1);
        let eq = self.ext(u, glsl::S_MAX, &[ev, k1]);
        let sh = self.mu(op::I_SUB, eq, big);
        let sh = self.mk(op::I_ADD, sh, 14);
        let shp = self.mbk(op::S_GREATER_THAN, sh, 0);
        let k31 = self.m.c_u32(31);
        let rs = self.ext(u, glsl::U_MIN, &[sh, k31]);
        let ls = self.m.emit(op::S_NEGATE, u, &[sh]);
        let ls = self.ext(u, glsl::U_MIN, &[ls, k31]);
        let qd = self.mu(op::SHIFT_RIGHT_LOGICAL, mag, rs);
        let one_sh = self.mu(op::SHIFT_LEFT_LOGICAL, k1, rs);
        let low = self.mk(op::I_SUB, one_sh, 1);
        let rem = self.mu(op::BITWISE_AND, mag, low);
        let halfv = self.mk(op::SHIFT_RIGHT_LOGICAL, one_sh, 1);
        let gt = self.mb(op::U_GREATER_THAN, rem, halfv);
        let eqh = self.mb(op::I_EQUAL, rem, halfv);
        let odd = self.mk(op::BITWISE_AND, qd, 1);
        let oddb = self.mbk(op::I_NOT_EQUAL, odd, 0);
        let tie = self.mlog(op::LOGICAL_AND, eqh, oddb);
        let rup = self.mlog(op::LOGICAL_OR, gt, tie);
        let inc = self.msel(rup, k1, z);
        let qr = self.mu(op::I_ADD, qd, inc);
        let ql = self.mu(op::SHIFT_LEFT_LOGICAL, mag, ls);
        let q = self.msel(shp, qr, ql);
        let eb = self.mk(op::I_SUB, eq, 1);
        let eb = self.mk(op::SHIFT_LEFT_LOGICAL, eb, 10);
        let bits = self.mu(op::I_ADD, eb, q);
        let k7c = self.m.c_u32(0x7c00);
        let bits = self.ext(u, glsl::U_MIN, &[bits, k7c]);
        let qz = self.mbk(op::I_EQUAL, q, 0);
        let bits = self.msel(qz, z, bits);
        let sbit = self.mk(op::BITWISE_OR, bits, 0x8000);
        let r = self.msel(sneg, sbit, bits);
        self.msel(qz, z, r)
    }

    /// `dot8` as [`Ctx::dot8_fn`] gives it, by single-precision arithmetic
    /// where no input is an infinity or a NaN (see the module
    /// documentation); other steps call the decoded function.
    fn dot8_float_fn(&mut self) -> u32 {
        if let Some(&f) = self.builtins.get(&DOT8_FLOAT_KEY) {
            return f;
        }
        let exact = self.dot8_fn();
        self.use_native_f16();
        let saved = std::mem::take(&mut self.m.body);
        let saved_vars = self.m.suspend_vars();
        let u = self.u32t();
        let fnt = self.m.t_fn_args(u, &[u; 9]);
        let id = self.m.id();
        self.m.emit_void(op::FUNCTION, &[u, id, DOT8_CONTROL, fnt]);
        let ps: Vec<u32> = (0..9)
            .map(|_| self.m.emit(FUNCTION_PARAMETER, u, &[]))
            .collect();
        let entry = self.m.id();
        self.m.emit_void(op::LABEL, &[entry]);
        let mut special = self.m.c_bool(false);
        for (k, &w) in ps.iter().enumerate() {
            for mask in if k == 0 {
                &[0x7c00][..]
            } else {
                &[0x7c00, 0x7c00_0000][..]
            } {
                let e = self.mk(op::BITWISE_AND, w, *mask);
                let s = self.mbk(op::I_EQUAL, e, *mask);
                special = self.mlog(op::LOGICAL_OR, special, s);
            }
        }
        let slow = self.m.id();
        let fast = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[special, slow, fast]);
        self.m.emit_void(op::LABEL, &[slow]);
        let mut args = vec![exact];
        args.extend_from_slice(&ps);
        let rs = self.m.emit(FUNCTION_CALL, u, &args);
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[fast]);
        let rf = self.dot8_float_body(ps[0], &ps[1..5], &ps[5..9], false);
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        let r = self.m.emit(op::PHI, u, &[rs, slow, rf, fast]);
        self.m.emit_void(RETURN_VALUE, &[r]);
        self.m.emit_void(op::FUNCTION_END, &[]);
        let body = std::mem::replace(&mut self.m.body, saved);
        self.m.restore_vars(saved_vars);
        self.funcs.extend(body);
        self.builtins.insert(DOT8_FLOAT_KEY, id);
        id
    }

    /// Two biased exponent fields, each floored at one. Clearing the
    /// mantissas first maps NaNs to infinity and denormals to zero, so
    /// a packed half maximum with the smallest normal suffices.
    fn packed_exps(&mut self, w: u32) -> u32 {
        let u = self.u32t();
        let h = self.m.t_f16();
        let pair = self.m.t_vec(h, 2);
        let min = self.m.c_f16(0x0400);
        let floor = self.m.c_composite(pair, &[min, min]);
        let bits = self.mk(op::BITWISE_AND, w, 0x7c00_7c00);
        let exps = self.m.emit(op::BITCAST, pair, &[bits]);
        let clamped = self.ext(pair, glsl::N_MAX, &[exps, floor]);
        self.m.emit(op::BITCAST, u, &[clamped])
    }

    /// One step of [`Ctx::dot8_fn`], optionally handling special values inline.
    fn dot8_float_body(&mut self, acc: u32, a: &[u32], b: &[u32], specials: bool) -> u32 {
        let u = self.u32t();
        let i = self.i32t();
        let f = self.f32t();
        let v2f = self.m.t_vec(f, 2);
        let hf = self.m.t_f16();
        let v2h = self.m.t_vec(hf, 2);
        let widen = |c: &mut Ctx, w: u32| {
            let h = c.m.emit(op::BITCAST, v2h, &[w]);
            c.m.emit(op::F_CONVERT, v2f, &[h])
        };
        let zero = self.m.c_f32(0);
        let none = self.m.c_u32(NO_EXP);
        let mut big = none;
        let mut prods = Vec::new();
        for k in 0..4 {
            let fa = widen(self, a[k]);
            let fb = widen(self, b[k]);
            let p = self.m.emit(op::F_MUL, v2f, &[fa, fb]);
            self.m.deco(p, 42, &[]);
            // Each sum fits in six bits (at most 31 + 31), including
            // the old sign bit, so the low half cannot carry into the high.
            let ea = self.packed_exps(a[k]);
            let eb = self.packed_exps(b[k]);
            let pair = self.mu(op::I_ADD, ea, eb);
            let lo = self.mk(op::SHIFT_RIGHT_LOGICAL, pair, 10);
            let lo = self.mk(op::BITWISE_AND, lo, 63);
            let hi = self.mk(op::SHIFT_RIGHT_LOGICAL, pair, 26);
            for (l, e) in [lo, hi].into_iter().enumerate() {
                let pl = self.m.emit(op::COMPOSITE_EXTRACT, f, &[p, l as u32]);
                let e = self.mk(op::I_SUB, e, 15);
                let t = self.boolt();
                let nz = self.m.emit(op::F_UNORD_NOT_EQUAL, t, &[pl, zero]);
                let ek = self.msel(nz, e, none);
                big = self.ext(u, glsl::S_MAX, &[big, ek]);
                prods.push(pl);
            }
        }
        let hc = self.m.emit(op::BITCAST, v2h, &[acc]);
        let hc = self.m.emit(op::COMPOSITE_EXTRACT, hf, &[hc, 0]);
        let fc = self.m.emit(op::F_CONVERT, f, &[hc]);
        let ec = self.mk(op::SHIFT_RIGHT_LOGICAL, acc, 10);
        let ec = self.mk(op::BITWISE_AND, ec, 31);
        let one = self.m.c_u32(1);
        let ec = self.ext(u, glsl::U_MAX, &[ec, one]);
        let mag = self.mk(op::BITWISE_AND, acc, 0x7fff);
        let cnz = self.mbk(op::I_NOT_EQUAL, mag, 0);
        let eck = self.msel(cnz, ec, none);
        big = self.ext(u, glsl::S_MAX, &[big, eck]);
        let k = self.m.c_u32(39 + 127);
        let sexp = self.mu(op::I_SUB, k, big);
        let sbits = self.mk(op::SHIFT_LEFT_LOGICAL, sexp, 23);
        let scale = self.m.emit(op::BITCAST, f, &[sbits]);
        prods.push(fc);
        // An ordinary f32 reduction is used ONLY to classify the result. No
        // finite product exceeds 2^32, so only input specials can give an
        // infinity or NaN. This includes 0 * infinity and opposing infinities.
        // A nonfinite reduction makes the grid sum irrelevant; zero its scale
        // inputs before conversion to avoid out-of-range float-to-int casts.
        let exceptional = specials.then(|| {
            let mut class = fc;
            for &p in &prods[..8] {
                class = self.m.emit(op::F_ADD, f, &[class, p]);
                self.m.deco(class, 42, &[]);
            }
            let bt = self.boolt();
            let nan = self.m.emit(op::IS_NAN, bt, &[class]);
            let inf = self.m.emit(op::IS_INF, bt, &[class]);
            let special = self.mlog(op::LOGICAL_OR, nan, inf);
            let bits = self.m.emit(op::BITCAST, u, &[class]);
            let sign = self.mk(op::SHIFT_RIGHT_LOGICAL, bits, 16);
            let signed_inf = self.mk(op::BITWISE_AND, sign, 0xfc00);
            let qnan = self.m.c_u32(0x7fff);
            (special, self.msel(nan, qnan, signed_inf))
        });
        let mut sum = self.m.c_u32(0);
        for t in prods {
            let t = if let Some((special, _)) = exceptional {
                self.select(f, special, zero, t)
            } else {
                t
            };
            let v = self.m.emit(op::F_MUL, f, &[t, scale]);
            self.m.deco(v, 42, &[]);
            let n = self.m.emit(op::CONVERT_F_TO_S, i, &[v]);
            let n = self.m.emit(op::BITCAST, u, &[n]);
            sum = self.mu(op::I_ADD, sum, n);
        }
        let rounded = self.dot8_round(sum, big);
        if let Some((special, bits)) = exceptional {
            self.msel(special, bits, rounded)
        } else {
            rounded
        }
    }
}

/// D of one HMMA as a cooperative matrix multiply-add of matrices built
/// from the lanes' A, B and C registers (see the module docs).
fn coop_body(c: &mut Ctx, a: &[u32], b: &[u32], acc: &[u32]) -> Vec<u32> {
    c.cap(CAP_COOPERATIVE_MATRIX);
    c.cap(CAP_FLOAT16);
    c.exts.insert("SPV_KHR_cooperative_matrix");
    let u = c.u32t();
    let h = c.m.t_f16();
    let v2h = c.m.t_vec(h, 2);
    let k = if b.len() == 2 { 16 } else { 8 };
    let ta = c.m.t_coop_matrix(h, 16, k, USE_A);
    let tb = c.m.t_coop_matrix(h, k, 8, USE_B);
    let tc = c.m.t_coop_matrix(h, 16, 8, USE_ACCUMULATOR);
    let build = |c: &mut Ctx, t: u32, words: &[u32]| {
        let z = c.m.c_u32(0);
        let zh = c.m.emit(op::BITCAST, v2h, &[z]);
        let zh = c.m.emit(op::COMPOSITE_EXTRACT, h, &[zh, 0]);
        let mut m = c.m.emit(op::COMPOSITE_CONSTRUCT, t, &[zh]);
        for (n, &w) in words.iter().enumerate() {
            let p = c.m.emit(op::BITCAST, v2h, &[w]);
            for j in 0..2u32 {
                let e = c.m.emit(op::COMPOSITE_EXTRACT, h, &[p, j]);
                m = c.m.emit(COMPOSITE_INSERT, t, &[e, m, 2 * n as u32 + j]);
            }
        }
        m
    };
    let a_order: Vec<u32> = if k == 16 {
        vec![a[0], a[2], a[1], a[3]]
    } else {
        a.to_vec()
    };
    let ma = build(c, ta, &a_order);
    let mb = build(c, tb, b);
    let mc = build(c, tc, acc);
    let md = c.m.emit(op::COOPERATIVE_MATRIX_MUL_ADD, tc, &[ma, mb, mc]);
    (0..acc.len() as u32)
        .map(|n| {
            let lo = c.m.emit(op::COMPOSITE_EXTRACT, h, &[md, 2 * n]);
            let hi = c.m.emit(op::COMPOSITE_EXTRACT, h, &[md, 2 * n + 1]);
            let p = c.m.emit(op::COMPOSITE_CONSTRUCT, v2h, &[lo, hi]);
            c.m.emit(op::BITCAST, u, &[p])
        })
        .collect()
}
