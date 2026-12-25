//! The known-answer module: the register file and memory window in the
//! storage buffer, the helpers every instruction class uses, the lane loop
//! and the program counter's dispatch loop over basic blocks.

use super::{
    KAT_BINDING, KAT_FAULT, KAT_MEMORY, KAT_MEMORY_BYTES, KAT_SCC, KAT_SGPR, KAT_VGPR, KAT_WORDS,
    LowerError, Options, Stage, fault,
};
use crate::Inst;
use relift_gpu_nv::spirv::{Module, inst, op, str_words};

const STORAGE_FUNCTION: u32 = 7;
const STORAGE_BUFFER: u32 = 12;
const DECO_BLOCK: u32 = 2;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_BINDING: u32 = 33;
const DECO_DESCRIPTOR_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const DECO_NO_CONTRACTION: u32 = 42;
const CAP_SHADER: u32 = 1;
const CAP_INT64: u32 = 11;
const CAP_DENORM_PRESERVE: u32 = 4464;
const CAP_SZINP: u32 = 4466;
const CAP_RTE: u32 = 4467;
const MODE_LOCAL_SIZE: u32 = 17;
const MODE_DENORM_PRESERVE: u32 = 4459;
const MODE_SZINP: u32 = 4461;
const MODE_RTE: u32 = 4462;
const MODEL_GL_COMPUTE: u32 = 5;

/// The `NULL` scalar operand: reads zero, writes are dropped.
pub(super) const NULL: u32 = 125;
pub(super) const VCC_LO: u32 = 106;
pub(super) const EXEC_LO: u32 = 126;

pub(super) type Res<T> = Result<T, LowerError>;

/// [`LowerError::Unsupported`] naming `i` and why.
pub(super) fn unsupported<T>(i: &Inst, why: &str) -> Res<T> {
    Err(LowerError::Unsupported(format!("{} ({why})", i.name())))
}

pub(super) struct Tx {
    pub m: Module,
    glsl: u32,
    pub u32t: u32,
    pub i32t: u32,
    pub u64t: u32,
    pub f32t: u32,
    pub boolt: u32,
    buf: u32,
    pword: u32,
    prologue: Vec<u32>,
    inits: Vec<(u32, u32)>,
    lane_var: Option<u32>,
    pub ieee: bool,
}

/// How a basic block ends.
enum End {
    Next,
    Stop,
    RanOff,
    Jump(usize),
    Cond(u32, usize),
}

impl Tx {
    fn new(o: &Options) -> Tx {
        let mut m = Module::new();
        let glsl = m.id();
        let u32t = m.t_u32();
        let i32t = m.t_i32();
        let u64t = m.t_u64();
        let f32t = m.t_f32();
        let boolt = m.t_bool();
        let len = m.c_u32(KAT_WORDS);
        let arr = m.id();
        inst(&mut m.types, op::TYPE_ARRAY, &[arr, u32t, len]);
        m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = m.t_struct_unique(&[arr]);
        m.deco(st, DECO_BLOCK, &[]);
        m.member_deco(st, 0, DECO_OFFSET, &[0]);
        let pt = m.t_ptr(STORAGE_BUFFER, st);
        let buf = m.global(pt, STORAGE_BUFFER);
        m.deco(buf, DECO_DESCRIPTOR_SET, &[0]);
        m.deco(buf, DECO_BINDING, &[KAT_BINDING]);
        let pword = m.t_ptr(STORAGE_BUFFER, u32t);
        Tx {
            m,
            glsl,
            u32t,
            i32t,
            u64t,
            f32t,
            boolt,
            buf,
            pword,
            prologue: Vec::new(),
            inits: Vec::new(),
            lane_var: None,
            ieee: o.ieee,
        }
    }

    pub fn cu(&mut self, v: u32) -> u32 {
        self.m.c_u32(v)
    }

    pub fn cu64(&mut self, v: u64) -> u32 {
        self.m.c_u64(v)
    }

    /// A `u32` function variable starting at the constant `init`.
    pub fn var(&mut self, init: u32) -> u32 {
        let pt = self.m.t_ptr(STORAGE_FUNCTION, self.u32t);
        let v = self.m.id();
        inst(&mut self.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
        let c = self.cu(init);
        self.inits.push((v, c));
        v
    }

    pub fn ld(&mut self, var: u32) -> u32 {
        self.m.emit(op::LOAD, self.u32t, &[var])
    }

    pub fn st(&mut self, var: u32, val: u32) {
        self.m.emit_void(op::STORE, &[var, val]);
    }

    fn ptr(&mut self, index: u32) -> u32 {
        let z = self.cu(0);
        self.m
            .emit(op::ACCESS_CHAIN, self.pword, &[self.buf, z, index])
    }

    /// The buffer word at the `u32` value `index`.
    pub fn load_at(&mut self, index: u32) -> u32 {
        let p = self.ptr(index);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    pub fn store_at(&mut self, index: u32, val: u32) {
        let p = self.ptr(index);
        self.m.emit_void(op::STORE, &[p, val]);
    }

    pub fn load_word(&mut self, k: u32) -> u32 {
        let i = self.cu(k);
        self.load_at(i)
    }

    pub fn store_word(&mut self, k: u32, val: u32) {
        let i = self.cu(k);
        self.store_at(i, val);
    }

    pub fn op(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.u32t, &[a, b])
    }

    pub fn opk(&mut self, o: u16, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.op(o, a, k)
    }

    pub fn op64(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.u64t, &[a, b])
    }

    pub fn opk64(&mut self, o: u16, a: u32, k: u64) -> u32 {
        let k = self.cu64(k);
        self.op64(o, a, k)
    }

    pub fn not(&mut self, a: u32) -> u32 {
        self.m.emit(op::NOT, self.u32t, &[a])
    }

    pub fn not64(&mut self, a: u32) -> u32 {
        self.m.emit(op::NOT, self.u64t, &[a])
    }

    pub fn un(&mut self, o: u16, a: u32) -> u32 {
        self.m.emit(o, self.u32t, &[a])
    }

    /// A comparison or logical operation (a `bool`).
    pub fn test(&mut self, o: u16, a: u32, b: u32) -> u32 {
        self.m.emit(o, self.boolt, &[a, b])
    }

    pub fn testk(&mut self, o: u16, a: u32, k: u32) -> u32 {
        let k = self.cu(k);
        self.test(o, a, k)
    }

    pub fn testk64(&mut self, o: u16, a: u32, k: u64) -> u32 {
        let k = self.cu64(k);
        self.test(o, a, k)
    }

    pub fn and_b(&mut self, a: u32, b: u32) -> u32 {
        self.test(op::LOGICAL_AND, a, b)
    }

    pub fn or_b(&mut self, a: u32, b: u32) -> u32 {
        self.test(op::LOGICAL_OR, a, b)
    }

    pub fn not_b(&mut self, a: u32) -> u32 {
        self.m.emit(op::LOGICAL_NOT, self.boolt, &[a])
    }

    pub fn sel(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, self.u32t, &[c, a, b])
    }

    pub fn selk(&mut self, c: u32, a: u32, b: u32) -> u32 {
        let a = self.cu(a);
        let b = self.cu(b);
        self.sel(c, a, b)
    }

    pub fn sel64(&mut self, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, self.u64t, &[c, a, b])
    }

    /// 1 where `c` holds, else 0.
    pub fn bit(&mut self, c: u32) -> u32 {
        self.selk(c, 1, 0)
    }

    pub fn nz(&mut self, a: u32) -> u32 {
        self.testk(op::I_NOT_EQUAL, a, 0)
    }

    pub fn nz64(&mut self, a: u32) -> u32 {
        self.testk64(op::I_NOT_EQUAL, a, 0)
    }

    pub fn zext(&mut self, a: u32) -> u32 {
        self.m.emit(op::U_CONVERT, self.u64t, &[a])
    }

    pub fn sext(&mut self, a: u32) -> u32 {
        self.m.emit(op::S_CONVERT, self.u64t, &[a])
    }

    pub fn lo(&mut self, a: u32) -> u32 {
        self.m.emit(op::U_CONVERT, self.u32t, &[a])
    }

    pub fn hi(&mut self, a: u32) -> u32 {
        let h = self.opk64(op::SHIFT_RIGHT_LOGICAL, a, 32);
        self.lo(h)
    }

    pub fn pair(&mut self, lo: u32, hi: u32) -> u32 {
        let l = self.zext(lo);
        let h = self.zext(hi);
        let h = self.opk64(op::SHIFT_LEFT_LOGICAL, h, 32);
        self.op64(op::BITWISE_OR, l, h)
    }

    pub fn f(&mut self, bits: u32) -> u32 {
        self.m.emit(op::BITCAST, self.f32t, &[bits])
    }

    pub fn u(&mut self, f: u32) -> u32 {
        self.m.emit(op::BITCAST, self.u32t, &[f])
    }

    pub fn ext(&mut self, ty: u32, e: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, e];
        a.extend_from_slice(args);
        self.m.emit(op::EXT_INST, ty, &a)
    }

    /// A float operation on bits with one rounding and no contraction
    /// into a fused one.
    pub fn farith(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let r = self.m.emit(o, self.f32t, &[fa, fb]);
        self.m.deco(r, DECO_NO_CONTRACTION, &[]);
        self.u(r)
    }

    /// GLSL.std.450 `e` of one float on bits.
    pub fn fext(&mut self, e: u32, a: u32) -> u32 {
        let fa = self.f(a);
        let r = self.ext(self.f32t, e, &[fa]);
        self.u(r)
    }

    /// The fused `a * b + c` on bits.
    pub fn fma(&mut self, a: u32, b: u32, c: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        let fc = self.f(c);
        let r = self.ext(self.f32t, relift_gpu_nv::spirv::glsl::FMA, &[fa, fb, fc]);
        self.u(r)
    }

    /// A float comparison on bits.
    pub fn ftest(&mut self, o: u16, a: u32, b: u32) -> u32 {
        let fa = self.f(a);
        let fb = self.f(b);
        self.test(o, fa, fb)
    }

    /// Whether the bits are a NaN, by their exponent and fraction.
    pub fn is_nan(&mut self, a: u32) -> u32 {
        let m = self.opk(op::BITWISE_AND, a, 0x7fff_ffff);
        self.testk(op::U_GREATER_THAN, m, 0x7f80_0000)
    }

    /// Scalar register `c` (an operand code below 128).
    pub fn sreg(&mut self, c: u32) -> u32 {
        if c == NULL {
            return self.cu(0);
        }
        self.load_word(KAT_SGPR + c)
    }

    pub fn set_sreg(&mut self, c: u32, v: u32) {
        if c != NULL {
            self.store_word(KAT_SGPR + c, v);
        }
    }

    pub fn scc(&mut self) -> u32 {
        self.load_word(KAT_SCC)
    }

    pub fn set_scc(&mut self, c: u32) {
        let v = self.bit(c);
        self.store_word(KAT_SCC, v);
    }

    /// ORs the `u32` value `bits` into the fault word.
    pub fn fault(&mut self, bits: u32) {
        let f = self.load_word(KAT_FAULT);
        let f = self.op(op::BITWISE_OR, f, bits);
        self.store_word(KAT_FAULT, f);
    }

    /// The buffer index of `v[n]` at the `u32` value `lane`.
    pub fn vindex(&mut self, n: u32, lane: u32) -> u32 {
        self.opk(op::I_ADD, lane, KAT_VGPR + 32 * n)
    }

    pub fn vreg(&mut self, n: u32, lane: u32) -> u32 {
        let i = self.vindex(n, lane);
        self.load_at(i)
    }

    pub fn set_vreg(&mut self, n: u32, lane: u32, v: u32) {
        let i = self.vindex(n, lane);
        self.store_at(i, v);
    }

    /// Runs `body` for each lane set in the `u32` mask `exec`, lane 0
    /// first, giving it the lane number.
    pub fn lanes<F: FnOnce(&mut Tx, u32) -> Res<()>>(&mut self, exec: u32, body: F) -> Res<()> {
        let lv = match self.lane_var {
            Some(v) => v,
            None => {
                let v = self.var(0);
                self.lane_var = Some(v);
                v
            }
        };
        let zero = self.cu(0);
        self.st(lv, zero);
        let [header, inner, run, skip, cont, merge] = [(); 6].map(|_| self.m.id());
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        let l = self.ld(lv);
        let go = self.testk(op::U_LESS_THAN, l, 32);
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[go, inner, merge]);
        self.m.emit_void(op::LABEL, &[inner]);
        let sh = self.op(op::SHIFT_RIGHT_LOGICAL, exec, l);
        let b = self.opk(op::BITWISE_AND, sh, 1);
        let on = self.nz(b);
        self.m.emit_void(op::SELECTION_MERGE, &[skip, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[on, run, skip]);
        self.m.emit_void(op::LABEL, &[run]);
        body(self, l)?;
        self.m.emit_void(op::BRANCH, &[skip]);
        self.m.emit_void(op::LABEL, &[skip]);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        let n = self.opk(op::I_ADD, l, 1);
        self.st(lv, n);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }

    /// Memory word `k` (a `u32` value) of the window, or 0 where `ok` does
    /// not hold, without touching memory then.
    fn window_load(&mut self, word: u32, ok: u32) -> u32 {
        let idx = self.opk(op::I_ADD, word, KAT_MEMORY);
        let base = self.cu(KAT_MEMORY);
        let idx = self.sel(ok, idx, base);
        let v = self.load_at(idx);
        let z = self.cu(0);
        self.sel(ok, v, z)
    }

    /// Whether `size` bytes at the `u64` address `addr` are aligned and
    /// inside the window; where `valid` holds and they are not, the fault
    /// word gets the reason.
    fn checked(&mut self, addr: u32, size: u32, valid: u32) -> u32 {
        let a = self.lo(addr);
        let low = self.opk(op::BITWISE_AND, a, size - 1);
        let aligned = self.testk(op::I_EQUAL, low, 0);
        let inside = self.testk64(
            op::U_LESS_THAN_EQUAL,
            addr,
            u64::from(KAT_MEMORY_BYTES - size),
        );
        let mis = self.selk(aligned, 0, fault::MISALIGNED);
        let out = self.selk(inside, 0, fault::OUTSIDE);
        let bits = self.op(op::BITWISE_OR, mis, out);
        let z = self.cu(0);
        let bits = self.sel(valid, bits, z);
        self.fault(bits);
        let ok = self.and_b(aligned, inside);
        self.and_b(ok, valid)
    }

    /// The `size`-byte value at `addr` zero-extended, or 0 where `valid`
    /// does not hold or the access faults.
    pub fn mem_load(&mut self, addr: u32, size: u32, valid: u32) -> u32 {
        let ok = self.checked(addr, size, valid);
        let a = self.lo(addr);
        let word = self.opk(op::SHIFT_RIGHT_LOGICAL, a, 2);
        let w = self.window_load(word, ok);
        if size == 4 {
            return w;
        }
        let byte = self.opk(op::BITWISE_AND, a, 3);
        let sh = self.opk(op::SHIFT_LEFT_LOGICAL, byte, 3);
        let v = self.op(op::SHIFT_RIGHT_LOGICAL, w, sh);
        self.opk(op::BITWISE_AND, v, (1u32 << (8 * size)) - 1)
    }

    /// Writes the low `size` bytes of `val` at `addr` where `valid` holds
    /// and the access does not fault.
    pub fn mem_store(&mut self, addr: u32, size: u32, val: u32, valid: u32) {
        let ok = self.checked(addr, size, valid);
        let a = self.lo(addr);
        let word = self.opk(op::SHIFT_RIGHT_LOGICAL, a, 2);
        let idx = self.opk(op::I_ADD, word, KAT_MEMORY);
        let base = self.cu(KAT_MEMORY);
        let idx = self.sel(ok, idx, base);
        let old = self.load_at(idx);
        let new = if size == 4 {
            val
        } else {
            let mask = (1u32 << (8 * size)) - 1;
            let byte = self.opk(op::BITWISE_AND, a, 3);
            let sh = self.opk(op::SHIFT_LEFT_LOGICAL, byte, 3);
            let k = self.cu(mask);
            let m = self.op(op::SHIFT_LEFT_LOGICAL, k, sh);
            let keep = self.not(m);
            let kept = self.op(op::BITWISE_AND, old, keep);
            let v = self.opk(op::BITWISE_AND, val, mask);
            let v = self.op(op::SHIFT_LEFT_LOGICAL, v, sh);
            self.op(op::BITWISE_OR, kept, v)
        };
        let w = self.sel(ok, new, old);
        self.store_at(idx, w);
    }

    /// One instruction that does not end its block.
    fn inst(&mut self, i: &Inst) -> Res<()> {
        let enc = i.encoding().name;
        match enc {
            "ENC_SOP1" | "SOP1_INST_LITERAL" | "ENC_SOP2" | "SOP2_INST_LITERAL" | "ENC_SOPK"
            | "SOPK_INST_LITERAL" | "ENC_SOPC" | "SOPC_INST_LITERAL" | "ENC_SOPP" => self.salu(i),
            "ENC_VOP1"
            | "VOP1_INST_LITERAL"
            | "ENC_VOP2"
            | "VOP2_INST_LITERAL"
            | "ENC_VOPC"
            | "VOPC_INST_LITERAL"
            | "ENC_VOP3"
            | "VOP3_INST_LITERAL"
            | "VOP3_SDST_ENC"
            | "VOP3_SDST_ENC_INST_LITERAL" => self.valu(i),
            "ENC_MUBUF" | "ENC_FLAT_GLBL" => self.vmem(i),
            _ => unsupported(i, &format!("encoding {enc}")),
        }
    }

    /// The condition of a conditional branch.
    fn branch_cond(&mut self, i: &Inst) -> Res<u32> {
        let name = i.name();
        let (reg, zero) = match name {
            "S_CBRANCH_SCC0" => (KAT_SCC, true),
            "S_CBRANCH_SCC1" => (KAT_SCC, false),
            "S_CBRANCH_VCCZ" => (KAT_SGPR + VCC_LO, true),
            "S_CBRANCH_VCCNZ" => (KAT_SGPR + VCC_LO, false),
            "S_CBRANCH_EXECZ" => (KAT_SGPR + EXEC_LO, true),
            "S_CBRANCH_EXECNZ" => (KAT_SGPR + EXEC_LO, false),
            _ => return unsupported(i, "branch"),
        };
        let v = self.load_word(reg);
        let o = if zero { op::I_EQUAL } else { op::I_NOT_EQUAL };
        Ok(self.testk(o, v, 0))
    }

    fn finish(mut self, main: u32, splice_at: usize) -> Vec<u32> {
        let mut pro = std::mem::take(&mut self.prologue);
        for (v, z) in std::mem::take(&mut self.inits) {
            inst(&mut pro, op::STORE, &[v, z]);
        }
        self.m.body.splice(splice_at..splice_at, pro);
        for c in [
            CAP_SHADER,
            CAP_INT64,
            CAP_DENORM_PRESERVE,
            CAP_SZINP,
            CAP_RTE,
        ] {
            inst(&mut self.m.caps, op::CAPABILITY, &[c]);
        }
        let mut imp = vec![self.glsl];
        imp.extend(str_words("GLSL.std.450"));
        inst(&mut self.m.head, op::EXT_INST_IMPORT, &imp);
        inst(&mut self.m.head, op::MEMORY_MODEL, &[0, 1]);
        let mut ep = vec![MODEL_GL_COMPUTE, main];
        ep.extend(str_words("main"));
        ep.push(self.buf);
        inst(&mut self.m.head, op::ENTRY_POINT, &ep);
        inst(
            &mut self.m.modes,
            op::EXECUTION_MODE,
            &[main, MODE_LOCAL_SIZE, 1, 1, 1],
        );
        for mode in [MODE_DENORM_PRESERVE, MODE_SZINP, MODE_RTE] {
            inst(&mut self.m.modes, op::EXECUTION_MODE, &[main, mode, 32]);
        }
        self.m.finish()
    }
}

/// The dword offset of each instruction, and the program's length.
fn layout(p: &[Inst]) -> (Vec<usize>, usize) {
    let mut at = 0;
    let starts = p
        .iter()
        .map(|i| {
            let s = at;
            at += i.words();
            s
        })
        .collect();
    (starts, at)
}

fn is_branch(name: &str) -> bool {
    name == "S_BRANCH" || name.starts_with("S_CBRANCH_")
}

fn ends_block(name: &str) -> bool {
    is_branch(name) || name == "S_ENDPGM" || name == "S_CODE_END"
}

/// The instruction index a branch at `k` goes to; `p.len()` is the end.
fn target(p: &[Inst], starts: &[usize], len: usize, k: usize) -> Res<usize> {
    let i = &p[k];
    let simm = i.field("SIMM16").unwrap_or(0) as u16 as i16;
    let to = (starts[k] + i.words()) as i64 + i64::from(simm);
    if to == len as i64 {
        return Ok(p.len());
    }
    match starts.iter().position(|&s| s as i64 == to) {
        Some(t) => Ok(t),
        None => unsupported(
            i,
            "branch target outside the program or inside an instruction",
        ),
    }
}

pub(super) fn lower(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    let form = |why: &str| Err(LowerError::Unsupported(why.to_string()));
    if !o.known_answer {
        return form("gfx10_3: only the known-answer form");
    }
    if o.stage != Stage::Compute {
        return form("gfx10_3: only compute programs");
    }
    if o.wave64 {
        return form("gfx10_3: only wave32");
    }
    if o.float_mode & 3 != 0 || (o.float_mode >> 4) & 3 != 3 {
        return form("gfx10_3: only round to nearest even with single-precision denormals kept");
    }
    let (starts, len) = layout(p);
    let mut leader = vec![false; p.len() + 1];
    leader[0] = true;
    for (k, i) in p.iter().enumerate() {
        let name = i.name();
        if is_branch(name) {
            leader[target(p, &starts, len, k)?] = true;
        }
        if ends_block(name) {
            leader[k + 1] = true;
        }
    }
    let firsts: Vec<usize> = (0..p.len()).filter(|&k| leader[k]).collect();
    let block_of = |k: usize| {
        if k == p.len() {
            firsts.len()
        } else {
            firsts.iter().position(|&f| f == k).unwrap_or(firsts.len())
        }
    };
    let mut t = Tx::new(o);
    let void = t.m.t_void();
    let fnt = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, fnt]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice_at = t.m.body.len();
    let pc = t.var(0);
    let running = t.var(1);
    let [header, body, cont, merge, sw_merge, dflt] = [(); 6].map(|_| t.m.id());
    t.m.emit_void(op::BRANCH, &[header]);
    t.m.emit_void(op::LABEL, &[header]);
    t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
    t.m.emit_void(op::BRANCH, &[body]);
    t.m.emit_void(op::LABEL, &[body]);
    let pcv = t.ld(pc);
    let labels: Vec<u32> = firsts.iter().map(|_| t.m.id()).collect();
    t.m.emit_void(op::SELECTION_MERGE, &[sw_merge, 0]);
    let mut sw = vec![pcv, dflt];
    for (b, l) in labels.iter().enumerate() {
        sw.extend([b as u32, *l]);
    }
    t.m.emit_void(op::SWITCH, &sw);
    for (b, &first) in firsts.iter().enumerate() {
        t.m.emit_void(op::LABEL, &[labels[b]]);
        let last = firsts.get(b + 1).copied().unwrap_or(p.len());
        let mut end = End::Next;
        for k in first..last {
            let i = &p[k];
            let name = i.name();
            end = match name {
                "S_ENDPGM" => End::Stop,
                "S_CODE_END" => End::RanOff,
                "S_BRANCH" => End::Jump(block_of(target(p, &starts, len, k)?)),
                _ if is_branch(name) => {
                    let c = t.branch_cond(i)?;
                    End::Cond(c, block_of(target(p, &starts, len, k)?))
                }
                _ => {
                    t.inst(i)?;
                    End::Next
                }
            };
        }
        match end {
            End::Next => {
                let n = t.cu(b as u32 + 1);
                t.st(pc, n);
            }
            End::Stop => {
                let z = t.cu(0);
                t.st(running, z);
            }
            End::RanOff => {
                let n = t.cu(firsts.len() as u32);
                t.st(pc, n);
            }
            End::Jump(to) => {
                let n = t.cu(to as u32);
                t.st(pc, n);
            }
            End::Cond(c, to) => {
                let n = t.selk(c, to as u32, b as u32 + 1);
                t.st(pc, n);
            }
        }
        t.m.emit_void(op::BRANCH, &[sw_merge]);
    }
    t.m.emit_void(op::LABEL, &[dflt]);
    let bits = t.cu(fault::RAN_OFF);
    t.fault(bits);
    let z = t.cu(0);
    t.st(running, z);
    t.m.emit_void(op::BRANCH, &[sw_merge]);
    t.m.emit_void(op::LABEL, &[sw_merge]);
    t.m.emit_void(op::BRANCH, &[cont]);
    t.m.emit_void(op::LABEL, &[cont]);
    let r = t.ld(running);
    let go = t.nz(r);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[go, header, merge]);
    t.m.emit_void(op::LABEL, &[merge]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(main, splice_at))
}
