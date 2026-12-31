//! Wave64 FAST slot emission, independent of entry dispatch and publication.
use crate::lower::Options;
use relift_gpu_nv::spirv::{Module, inst, op};

const SENDER: u32 = 1 << 24;
const PACKING: u32 = 1 << 25;
const EARLY: u32 = 1 << 26;
const VISIBILITY: u32 = 1 << 27;
const DUPLICATE: u32 = 1 << 28;
const COVERAGE: u32 = 1 << 29;
const FLAGS: u32 = 1 << 30;
const INDEX: u32 = 1 << 31;
const SENT: u32 = 4;
const VERTICES: u32 = 6;
const PRIMITIVES: u32 = 8;
const HEADER: u32 = 16;
const STRIDE: u32 = 5;
const PLANE: u32 = 128 * STRIDE;
pub(super) const LEGACY_PARAMS: u32 = 9;

/// V1 and v2 always reserve twelve planes, including the POS1 gap.
pub(super) fn scratch_words(params: u32) -> u32 {
    HEADER + (3 + params.max(LEGACY_PARAMS)) * PLANE
}

#[derive(Clone, Copy)]
struct Plane {
    base: u32,
    mask: u32,
    sources: [u8; 4],
}

/// Checked EXP words in program order. The physical plane numbers
/// are fixed even when POS1 is absent. Limits are in slots, not index words.
pub struct Layout {
    limits: [u32; 2],
    planes: Vec<Plane>,
    waves: u32,
}

impl Options {
    /// Build a slot emitter, not a translation. Require exact PRIM.X, POS0,
    /// optional POS1 in either order and consecutive uncompressed parameters. The caller
    /// verifies graph/site identity, register readiness and EXP hazards.
    pub fn fast_slots(
        waves: u32,
        declared: [u32; 2],
        reserved: [u32; 2],
        writer_and_send: [u32; 2],
        exports: &[[u32; 2]],
    ) -> Result<Layout, &'static str> {
        let bad = "FAST slot layout";
        if !matches!(waves, 1 | 2) {
            return Err("FAST slot waves");
        }
        let [writer, send] = writer_and_send;
        if writer & 0xffff0000 != 0x887c0000 || send != 0xbf900009 {
            return Err("FAST slot request");
        }
        let (parameters, first) = match exports {
            [[0xf8000941, ..], [0xf80008cf, ..], rest @ ..] => (rest, 2),
            [[0xf8000941, ..], [a, ..], [b, ..], rest @ ..]
                if crate::lower::fast_aot::clip_pair(*a, *b).is_some() =>
            {
                (rest, 3)
            }
            _ => return Err(bad),
        };
        if parameters.len() > crate::lower::fast_aot::MAX_PARAMS {
            return Err(bad);
        }
        for (n, [word, ..]) in parameters.iter().copied().enumerate() {
            if word & !15 != (0xf8000200 | ((n as u32) << 4)) || word & 15 == 0 {
                return Err(bad);
            }
        }
        let planes = exports
            .iter()
            .enumerate()
            .map(|(n, [word, source])| {
                let physical = match n {
                    0 => 0,
                    _ if n < first => ((word >> 4) & 63) as usize - 11,
                    _ => n - first + 3,
                };
                Plane {
                    base: HEADER + physical as u32 * PLANE,
                    mask: word & 15,
                    sources: source.to_le_bytes(),
                }
            })
            .collect();
        let limits = std::array::from_fn(|i| declared[i].min(reserved[i]).min(waves * 64));
        Ok(Layout {
            limits,
            planes,
            waves,
        })
    }
}

impl Layout {
    pub(super) fn site(&self, target: u32) -> Option<usize> {
        let physical = match target {
            20 => 0,
            12 | 13 => target - 11,
            32..=63 => target - 29,
            _ => return None,
        };
        self.planes
            .iter()
            .position(|p| p.base == HEADER + physical * PLANE)
    }

    /// Minimum zero-initialized binding 3 length in u32 words.
    pub fn words(&self) -> u32 {
        self.planes
            .last()
            .map_or(0, |p| p.base + PLANE)
            .max(scratch_words(0))
    }

    /// Bind validated entry IDs: disjoint scratch SSBO, logical wave index
    /// and the worker's Function u32 sticky fault pointer, respectively.
    pub fn bind(&self, scratch: u32, wave: u32, fault: u32) -> Slots<'_> {
        Slots {
            layout: self,
            scratch,
            wave,
            fault,
        }
    }
}

/// One worker. Arguments carrying emitted values are SPIR-V IDs.
pub struct Slots<'a> {
    layout: &'a Layout,
    scratch: u32,
    wave: u32,
    fault: u32,
}

/// Access to the module while the source callback retains its register file.
pub trait Source {
    fn module(&mut self) -> &mut Module;
}

impl Source for Module {
    fn module(&mut self) -> &mut Module {
        self
    }
}

impl Source for super::Tx {
    fn module(&mut self) -> &mut Module {
        &mut self.m
    }
}

fn when<S: Source>(s: &mut S, condition: u32, body: impl FnOnce(&mut S)) {
    let m = s.module();
    let yes = m.id();
    let done = m.id();
    m.emit_void(op::SELECTION_MERGE, &[done, 0]);
    m.emit_void(op::BRANCH_CONDITIONAL, &[condition, yes, done]);
    m.emit_void(op::LABEL, &[yes]);
    body(s);
    let m = s.module();
    m.emit_void(op::BRANCH, &[done]);
    m.emit_void(op::LABEL, &[done]);
}

fn each<S: Source>(s: &mut S, count: u32, body: impl FnOnce(&mut S, u32)) {
    let m = s.module();
    let uint = m.t_u32();
    let boolean = m.t_bool();
    let zero = m.c_u32(0);
    let one = m.c_u32(1);
    let end = m.c_u32(count);
    let head = m.id();
    let run = m.id();
    let step = m.id();
    let done = m.id();
    let next = m.id();
    let from = m.block();
    m.emit_void(op::BRANCH, &[head]);
    m.emit_void(op::LABEL, &[head]);
    let index = m.emit(op::PHI, uint, &[zero, from, next, step]);
    let more = m.emit(op::U_LESS_THAN, boolean, &[index, end]);
    m.emit_void(op::LOOP_MERGE, &[done, step, 0]);
    m.emit_void(op::BRANCH_CONDITIONAL, &[more, run, done]);
    m.emit_void(op::LABEL, &[run]);
    body(s, index);
    let m = s.module();
    m.emit_void(op::BRANCH, &[step]);
    m.emit_void(op::LABEL, &[step]);
    inst(&mut m.body, op::I_ADD, &[uint, next, index, one]);
    m.emit_void(op::BRANCH, &[head]);
    m.emit_void(op::LABEL, &[done]);
}

fn binary(m: &mut Module, code: u16, a: u32, b: u32) -> u32 {
    let uint = m.t_u32();
    m.emit(code, uint, &[a, b])
}

fn test(m: &mut Module, code: u16, a: u32, b: u32) -> u32 {
    let boolean = m.t_bool();
    m.emit(code, boolean, &[a, b])
}

fn with_constant(m: &mut Module, code: u16, a: u32, value: u32) -> u32 {
    let b = m.c_u32(value);
    binary(m, code, a, b)
}

fn field(m: &mut Module, word: u32, offset: u32, mask: u32) -> u32 {
    let shifted = with_constant(m, op::SHIFT_RIGHT_LOGICAL, word, offset);
    with_constant(m, op::BITWISE_AND, shifted, mask)
}

impl Slots<'_> {
    fn ptr(&self, m: &mut Module, base: u32, offset: u32) -> u32 {
        let uint = m.t_u32();
        let pointer = m.t_ptr(12, uint);
        let zero = m.c_u32(0);
        let index = with_constant(m, op::I_ADD, offset, base);
        m.emit(op::ACCESS_CHAIN, pointer, &[self.scratch, zero, index])
    }

    fn read(&self, m: &mut Module, base: u32, offset: u32) -> u32 {
        let uint = m.t_u32();
        let ptr = self.ptr(m, base, offset);
        m.emit(op::LOAD, uint, &[ptr])
    }

    fn write(&self, m: &mut Module, base: u32, offset: u32, value: u32) {
        let ptr = self.ptr(m, base, offset);
        m.emit_void(op::STORE, &[ptr, value]);
    }

    fn fail(&self, m: &mut Module, bad: u32, bits: u32) {
        let uint = m.t_u32();
        let zero = m.c_u32(0);
        let flag = m.c_u32(bits);
        let selected = m.select(uint, bad, flag, zero);
        let old = m.load_var(uint, self.fault);
        let value = binary(m, op::BITWISE_OR, old, selected);
        m.store_var(self.fault, value);
    }

    fn ok(&self, m: &mut Module) -> u32 {
        let uint = m.t_u32();
        let zero = m.c_u32(0);
        let fault = m.load_var(uint, self.fault);
        test(m, op::I_EQUAL, fault, zero)
    }

    /// At the reached scalar GS_ALLOC_REQ (0xbf900009), irrespective of EXEC.
    /// Supply the actual M0, the reaching S_OR_B32 operands in either order
    /// and a bool proving that definition reached this site with ready inputs.
    pub fn request(&self, m: &mut Module, m0: u32, operands: [u32; 2], ready: u32) {
        let zero = m.c_u32(0);
        let one = m.c_u32(1);
        let sent = self.read(m, SENT, self.wave);
        let wrong = test(m, op::I_NOT_EQUAL, self.wave, zero);
        let again = test(m, op::I_NOT_EQUAL, sent, zero);
        let illegal = test(m, op::LOGICAL_OR, wrong, again);
        self.fail(m, illegal, SENDER);
        let vertices = field(m, m0, 0, 1023);
        let primitives = field(m, m0, 12, 2047);
        let reserved = with_constant(m, op::BITWISE_AND, m0, 0xff800c00);
        let dirty = test(m, op::I_NOT_EQUAL, reserved, zero);
        self.fail(m, dirty, PACKING);
        let shifted = with_constant(m, op::SHIFT_LEFT_LOGICAL, primitives, 12);
        let pair = |m: &mut Module, [a, b]: [u32; 2]| {
            let v = test(m, op::I_EQUAL, a, vertices);
            let p = test(m, op::I_EQUAL, b, shifted);
            test(m, op::LOGICAL_AND, v, p)
        };
        let forward = pair(m, operands);
        let reverse = pair(m, [operands[1], operands[0]]);
        let matches = test(m, op::LOGICAL_OR, forward, reverse);
        let proved = test(m, op::LOGICAL_AND, ready, matches);
        let boolean = m.t_bool();
        let missing = m.emit(op::LOGICAL_NOT, boolean, &[proved]);
        self.fail(m, missing, PACKING);
        let empty_v = test(m, op::I_EQUAL, vertices, zero);
        let empty_p = test(m, op::I_EQUAL, primitives, zero);
        let mixed = test(m, op::LOGICAL_NOT_EQUAL, empty_v, empty_p);
        self.fail(m, mixed, PACKING);
        for (count, limit) in [vertices, primitives].into_iter().zip(self.layout.limits) {
            let max = m.c_u32(limit);
            let excess = test(m, op::U_LESS_THAN, max, count);
            self.fail(m, excess, PACKING);
        }
        let valid = self.ok(m);
        when(m, valid, |m| {
            self.write(m, VERTICES, self.wave, vertices);
            self.write(m, PRIMITIVES, self.wave, primitives);
            self.write(m, SENT, self.wave, one);
        });
    }

    /// Emit one reached EXP using both EXEC words. `site` indexes the checked
    /// export list. `visible` is an independent bool for this send/site pair,
    /// false without evidence. Read VGPR number and lane ID only for enabled
    /// components on active lanes, e.g. `|t, reg, lane| t.vreg(reg, lane)`.
    pub fn export<S: Source>(
        &self,
        source: &mut S,
        site: usize,
        exec: [u32; 2],
        visible: u32,
        mut read: impl FnMut(&mut S, u32, u32) -> u32,
    ) -> Result<(), &'static str> {
        let m = source.module();
        let plane = *self.layout.planes.get(site).ok_or("FAST export site")?;
        let uint = m.t_u32();
        let zero = m.c_u32(0);
        let one = m.c_u32(1);
        let half = m.c_u32(32);
        let leader = test(m, op::I_EQUAL, self.wave, zero);
        let sent = self.read(m, SENT, self.wave);
        let absent = test(m, op::I_NOT_EQUAL, sent, one);
        let early = test(m, op::LOGICAL_AND, leader, absent);
        let ordered = test(m, op::LOGICAL_OR, leader, visible);
        let boolean = m.t_bool();
        let invisible = m.emit(op::LOGICAL_NOT, boolean, &[ordered]);
        let any = binary(m, op::BITWISE_OR, exec[0], exec[1]);
        let active = test(m, op::I_NOT_EQUAL, any, zero);
        let early = test(m, op::LOGICAL_AND, active, early);
        let invisible = test(m, op::LOGICAL_AND, active, invisible);
        self.fail(m, early, EARLY);
        self.fail(m, invisible, VISIBILITY);
        let base = with_constant(m, op::I_MUL, self.wave, 64);
        each(source, 64, |source, lane| {
            let m = source.module();
            let low = test(m, op::U_LESS_THAN, lane, half);
            let mask = m.select(uint, low, exec[0], exec[1]);
            let bit = with_constant(m, op::BITWISE_AND, lane, 31);
            let shifted = binary(m, op::SHIFT_RIGHT_LOGICAL, mask, bit);
            let set = with_constant(m, op::BITWISE_AND, shifted, 1);
            let enabled = test(m, op::I_NOT_EQUAL, set, zero);
            let valid = self.ok(m);
            let issue = test(m, op::LOGICAL_AND, enabled, valid);
            when(source, issue, |source| {
                let m = source.module();
                let slot = binary(m, op::I_ADD, base, lane);
                let offset = with_constant(m, op::I_MUL, slot, STRIDE);
                let old = self.read(m, plane.base, offset);
                let used = test(m, op::I_NOT_EQUAL, old, zero);
                self.fail(m, used, DUPLICATE);
                let fresh = self.ok(m);
                when(source, fresh, |source| {
                    let mut values = [None; 4];
                    for (c, reg) in plane.sources.into_iter().enumerate() {
                        if plane.mask & (1 << c) != 0 {
                            let value = read(source, u32::from(reg), lane);
                            if plane.base == HEADER {
                                let m = source.module();
                                let flags = with_constant(m, op::BITWISE_AND, value, 0xc0000000);
                                let unsupported = test(m, op::I_NOT_EQUAL, flags, zero);
                                self.fail(m, unsupported, FLAGS);
                            }
                            values[c] = Some(value);
                        }
                    }
                    let m = source.module();
                    let valid = self.ok(m);
                    when(m, valid, |m| {
                        for (c, value) in values.into_iter().enumerate() {
                            if let Some(value) = value {
                                self.write(m, plane.base + 1 + c as u32, offset, value);
                            }
                        }
                        let en = m.c_u32(plane.mask);
                        self.write(m, plane.base, offset, en);
                    });
                });
            });
        });
        Ok(())
    }

    /// Leader only, after all worker fault words and slots have reached the
    /// final SSBO rendezvous. OR the verdict into the leader Function fault.
    /// The commit stage must consume this updated value and also check END.
    pub fn validate(&self, m: &mut Module) {
        let uint = m.t_u32();
        let words = m.emit(op::ARRAY_LENGTH, uint, &[self.scratch, 0]);
        let minimum = m.c_u32(self.layout.words());
        let short = test(m, op::U_LESS_THAN, words, minimum);
        self.fail(m, short, COVERAGE);
        let complete = test(m, op::U_GREATER_THAN_EQUAL, words, minimum);
        when(m, complete, |m| self.validate_records(m));
    }

    fn validate_records(&self, m: &mut Module) {
        let uint = m.t_u32();
        let zero = m.c_u32(0);
        let one = m.c_u32(1);
        for wave in 0..self.layout.waves {
            let id = m.c_u32(wave);
            let worker = self.read(m, 0, id);
            let old = m.load_var(uint, self.fault);
            let combined = binary(m, op::BITWISE_OR, old, worker);
            m.store_var(self.fault, combined);
            let sent = self.read(m, SENT, id);
            let wrong = test(m, op::I_NOT_EQUAL, sent, if wave == 0 { one } else { zero });
            self.fail(m, wrong, SENDER);
        }
        let vertices = self.read(m, VERTICES, zero);
        let primitives = self.read(m, PRIMITIVES, zero);
        each(m, 128, |m, slot| {
            let offset = with_constant(m, op::I_MUL, slot, STRIDE);
            for plane in &self.layout.planes {
                let primitive = plane.base == HEADER;
                let count = if primitive { primitives } else { vertices };
                let needed = test(m, op::U_LESS_THAN, slot, count);
                let mask = m.c_u32(plane.mask);
                let expected = m.select(uint, needed, mask, zero);
                let actual = self.read(m, plane.base, offset);
                let wrong = test(m, op::I_NOT_EQUAL, actual, expected);
                self.fail(m, wrong, COVERAGE);
                if primitive {
                    let present = test(m, op::I_EQUAL, actual, one);
                    when(m, present, |m| {
                        let raw = self.read(m, plane.base + 1, offset);
                        let flags = with_constant(m, op::BITWISE_AND, raw, 0xc0000000);
                        let unsupported = test(m, op::I_NOT_EQUAL, flags, zero);
                        self.fail(m, unsupported, FLAGS);
                        for shift in [0, 10, 20] {
                            let index = field(m, raw, shift, 1023);
                            let outside = test(m, op::U_GREATER_THAN_EQUAL, index, vertices);
                            self.fail(m, outside, INDEX);
                        }
                    });
                }
            }
        });
    }
}
