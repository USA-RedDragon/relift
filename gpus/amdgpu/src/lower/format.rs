//! Data formats (ISA §8.2.8) that BUFFER_LOAD_FORMAT_* and the image
//! instructions read and write: the 8-bit UNORM, SNORM, UINT and SINT
//! formats with one, two and four channels, 16-bit UINT and SINT with one,
//! two and four, and 32-bit UINT, SINT and FLOAT with one to four. A
//! UNORM or SNORM channel reads as the single nearest its value
//! ([`relift_gpu_nv::spirv::norm_f32`]); channels the format lacks read
//! as 0, and alpha as 1 (1.0 for a float or normalized format). The
//! destination select (DST_SEL_X..W, 0 zero, 1 one, 4..7 R, G, B, A)
//! then picks the four results. Stores take only integer and 32-bit float
//! formats: a value its channel cannot hold is a fault, not a clamp.
//! Frozen and Wave64 compute MTBUF reads also support 16-bit NORM and
//! both packed 10/10/10/2 orders (integer and normalized).

use super::fault;
use super::tx::Tx;
use relift_gpu_nv::spirv::{glsl, norm_f32, op};

const UNORM: u32 = 1;
const SNORM: u32 = 2;
const UINT: u32 = 3;
const SINT: u32 = 4;
const FLOAT: u32 = 5;
const ONE_F32: u32 = 0x3f80_0000;

/// RDNA 2 Table 47. Widths are in RGBA order from the least significant bit.
const FORMATS: &[(u32, [u32; 4], u32)] = &[
    (1, [8, 0, 0, 0], UNORM),
    (2, [8, 0, 0, 0], SNORM),
    (5, [8, 0, 0, 0], UINT),
    (6, [8, 0, 0, 0], SINT),
    (7, [16, 0, 0, 0], UNORM),
    (8, [16, 0, 0, 0], SNORM),
    (11, [16, 0, 0, 0], UINT),
    (12, [16, 0, 0, 0], SINT),
    (14, [8, 8, 0, 0], UNORM),
    (15, [8, 8, 0, 0], SNORM),
    (18, [8, 8, 0, 0], UINT),
    (19, [8, 8, 0, 0], SINT),
    (20, [32, 0, 0, 0], UINT),
    (21, [32, 0, 0, 0], SINT),
    (22, [32, 0, 0, 0], FLOAT),
    (23, [16, 16, 0, 0], UNORM),
    (24, [16, 16, 0, 0], SNORM),
    (27, [16, 16, 0, 0], UINT),
    (28, [16, 16, 0, 0], SINT),
    (44, [2, 10, 10, 10], UNORM),
    (45, [2, 10, 10, 10], SNORM),
    (48, [2, 10, 10, 10], UINT),
    (49, [2, 10, 10, 10], SINT),
    (50, [10, 10, 10, 2], UNORM),
    (51, [10, 10, 10, 2], SNORM),
    (54, [10, 10, 10, 2], UINT),
    (55, [10, 10, 10, 2], SINT),
    (56, [8, 8, 8, 8], UNORM),
    (57, [8, 8, 8, 8], SNORM),
    (60, [8, 8, 8, 8], UINT),
    (61, [8, 8, 8, 8], SINT),
    (62, [32, 32, 0, 0], UINT),
    (63, [32, 32, 0, 0], SINT),
    (64, [32, 32, 0, 0], FLOAT),
    (65, [16, 16, 16, 16], UNORM),
    (66, [16, 16, 16, 16], SNORM),
    (69, [16, 16, 16, 16], UINT),
    (70, [16, 16, 16, 16], SINT),
    (72, [32, 32, 32, 0], UINT),
    (73, [32, 32, 32, 0], SINT),
    (74, [32, 32, 32, 0], FLOAT),
    (75, [32, 32, 32, 32], UINT),
    (76, [32, 32, 32, 32], SINT),
    (77, [32, 32, 32, 32], FLOAT),
];

/// Legacy emitted formats use uniform byte-addressable fields and normalize only bytes.
fn legacy_format(widths: [u32; 4], kind: u32) -> bool {
    let bits = widths[0];
    matches!(bits, 8 | 16 | 32)
        && widths.iter().all(|&b| b == 0 || b == bits)
        && (bits == 8 || !matches!(kind, UNORM | SNORM))
}

/// Shared frozen and instruction-formatted element layout, including selection.
#[derive(Clone, Copy)]
pub(super) struct BufferElement {
    widths: [u32; 4],
    kind: u32,
    select: [u32; 4],
}

impl BufferElement {
    pub(super) fn typed(number: u32) -> Option<Self> {
        let &(_, widths, kind) = FORMATS.iter().find(|row| row.0 == number)?;
        let select = std::array::from_fn(|c| if widths[c] == 0 { 0 } else { 4 + c as u32 });
        Some(Self {
            widths,
            kind,
            select,
        })
    }

    pub(super) fn new(typed: Option<u32>, policy: u32) -> Result<Self, &'static str> {
        let resource = policy >> 12 & 127;
        let mut element =
            Self::typed(typed.unwrap_or(resource)).ok_or("NGG buffer unsupported format")?;
        if typed.is_some() {
            if resource == 0 {
                return Err("NGG MTBUF unbound descriptor");
            }
        } else {
            element.select = std::array::from_fn(|c| policy >> (3 * c) & 7);
            if element.select.iter().any(|&s| matches!(s, 2 | 3)) {
                return Err("NGG buffer reserved selector");
            }
        }
        Ok(element)
    }

    pub(super) fn bytes(self) -> u64 {
        u64::from(self.widths.iter().sum::<u32>() / 8)
    }

    /// Apply one layout to concrete words or SPIR-V ids. A missing element
    /// zeros RGBA before selection, not the explicit MUBUF constant one.
    fn decode(
        self,
        zero: u32,
        one: u32,
        present: bool,
        mut read: impl FnMut(u32, u32, bool, bool) -> u32,
    ) -> [u32; 4] {
        let signed = matches!(self.kind, SINT | SNORM);
        let normalized = matches!(self.kind, UNORM | SNORM);
        let mut rgba = [zero; 4];
        if present {
            rgba[3] = one;
            let mut offset = 0;
            for (value, bits) in rgba.iter_mut().zip(self.widths) {
                if bits == 0 {
                    break;
                }
                *value = read(offset, bits, signed, normalized);
                offset += bits;
            }
        }
        self.select.map(|s| match s {
            0 => zero,
            1 => one,
            _ => rgba[(s - 4) as usize],
        })
    }

    pub(super) fn unpack(self, data: Option<u128>) -> [u32; 4] {
        let one = if matches!(self.kind, UINT | SINT) {
            1
        } else {
            ONE_F32
        };
        self.decode(
            0,
            one,
            data.is_some(),
            |offset, bits, signed, normalized| {
                let shift = 32 - bits;
                let raw = (data.expect("present element") >> offset) as u32 & (u32::MAX >> shift);
                if normalized {
                    norm_f32(raw, bits, signed)
                } else if signed {
                    (((raw << shift) as i32) >> shift) as u32
                } else {
                    raw
                }
            },
        )
    }
}

impl Tx {
    /// Validate the entire element before touching its first word. Every
    /// field in FORMATS fits in one dword, including either packed order.
    pub(super) fn load_typed(&mut self, addr: u32, element: BufferElement, valid: u32) -> [u32; 4] {
        let bytes = element.bytes();
        let zero = self.cu(0);
        let mut words = [zero; 4];
        if bytes < 4 {
            words[0] = self.mem_load(addr, bytes as u32, valid);
        } else {
            let align = self.cu(4);
            let size = self.cu64(bytes);
            let (ok, first) = self.checked_range(addr, align, size, valid);
            for (k, word) in words.iter_mut().take(bytes as usize / 4).enumerate() {
                let index = self.opk(op::I_ADD, first, k as u32);
                *word = self.window_load(index, ok);
            }
        }
        self.decode_typed(element, words)
    }

    pub(super) fn decode_typed(&mut self, element: BufferElement, words: [u32; 4]) -> [u32; 4] {
        let zero = self.cu(0);
        let one = self.cu(1);
        element.decode(zero, one, true, |offset, bits, signed, normalized| {
            let word = words[(offset / 32) as usize];
            let shift = 32 - bits;
            let left = self.opk(op::SHIFT_LEFT_LOGICAL, word, shift - offset % 32);
            let right = if signed {
                op::SHIFT_RIGHT_ARITHMETIC
            } else {
                op::SHIFT_RIGHT_LOGICAL
            };
            let raw = self.opk(right, left, shift);
            if normalized {
                self.normalized_field(raw, bits, signed)
            } else {
                raw
            }
        })
    }

    /// Exact binary32 magnitude m/(2^n-1). For nonzero m with top bit k,
    /// scale by 2^(23+n-k) and round the integer quotient. The denominator
    /// is odd, so there is no tie. Adding the implicit bit to the biased
    /// exponent also handles a carry at m = 2^n-1 (exactly one).
    fn normalized_field(&mut self, raw: u32, bits: u32, signed: bool) -> u32 {
        let n = bits - u32::from(signed);
        let max = (1u32 << n) - 1;
        let zero = self.cu(0);
        let (mag, sign) = if signed {
            let sign = self.opk(op::BITWISE_AND, raw, 0x8000_0000);
            let negative = self.nz(sign);
            let negated = self.op(op::I_SUB, zero, raw);
            let abs = self.sel(negative, negated, raw);
            let limit = self.cu(max);
            (self.ext(self.u32t, glsl::U_MIN, &[abs, limit]), sign)
        } else {
            (raw, zero)
        };
        let nonzero = self.nz(mag);
        let one = self.cu(1);
        let safe = self.sel(nonzero, mag, one);
        let k = self.ext(self.u32t, glsl::FIND_U_MSB, &[safe]);
        let bias = self.cu(23 + n);
        let shift = self.op(op::I_SUB, bias, k);
        let shift = self.zext(shift);
        let wide = self.zext(mag);
        let numerator = self.op64(op::SHIFT_LEFT_LOGICAL, wide, shift);
        let rounded = self.opk64(op::I_ADD, numerator, u64::from(max / 2));
        let quotient = self.opk64(op::U_DIV, rounded, u64::from(max));
        let mantissa = self.lo(quotient);
        let exp = self.opk(op::I_ADD, k, 126 - n);
        let exp = self.opk(op::SHIFT_LEFT_LOGICAL, exp, 23);
        let value = self.op(op::I_ADD, exp, mantissa);
        let value = self.op(op::BITWISE_OR, value, sign);
        self.sel(nonzero, value, zero)
    }
}

/// A format's fields as `u32` values, and whether it is supported.
#[derive(Clone, Copy)]
pub(super) struct Fmt {
    pub comps: u32,
    pub bits: u32,
    pub kind: u32,
    pub valid: u32,
}

impl Tx {
    pub(super) fn table(&mut self, name: &'static str, vals: impl FnOnce() -> Vec<u32>) -> u32 {
        if let Some(&t) = self.tables.get(name) {
            return t;
        }
        let t = self.m.private_table(&vals());
        self.tables.insert(name, t);
        t
    }

    /// The fields of format number `f` (a `u32` value).
    pub(super) fn format(&mut self, f: u32) -> Fmt {
        let table = self.table("formats", || {
            let mut t = vec![0u32; 128];
            for &(n, widths, kind) in FORMATS {
                if legacy_format(widths, kind) {
                    let count = widths.iter().filter(|&&b| b != 0).count() as u32;
                    t[n as usize] = count | widths[0] << 3 | kind << 9;
                }
            }
            t
        });
        let small = self.testk(op::U_LESS_THAN, f, 128);
        let z = self.cu(0);
        let idx = self.sel(small, f, z);
        let e = self.m.table_load(table, idx);
        let comps = self.opk(op::BITWISE_AND, e, 7);
        let bits = self.opk(op::SHIFT_RIGHT_LOGICAL, e, 3);
        let bits = self.opk(op::BITWISE_AND, bits, 63);
        let kind = self.opk(op::SHIFT_RIGHT_LOGICAL, e, 9);
        let valid = self.nz(e);
        Fmt {
            comps,
            bits,
            kind,
            valid,
        }
    }

    /// Bytes per element of `f`.
    pub(super) fn format_bytes(&mut self, f: Fmt) -> u32 {
        let b = self.op(op::I_MUL, f.comps, f.bits);
        self.opk(op::SHIFT_RIGHT_LOGICAL, b, 3)
    }

    /// The value 1 in `f`'s kind.
    pub(super) fn format_one(&mut self, f: Fmt) -> u32 {
        let int = self.testk(op::U_GREATER_THAN_EQUAL, f.kind, UINT);
        let not_float = self.testk(op::I_NOT_EQUAL, f.kind, FLOAT);
        let int = self.and_b(int, not_float);
        self.selk(int, 1, ONE_F32)
    }

    /// The low `bits` bits set, for 8, 16 or 32.
    fn low_mask(&mut self, bits: u32) -> u32 {
        let one = self.cu(1);
        let m = self.op(op::SHIFT_LEFT_LOGICAL, one, bits);
        let m = self.opk(op::I_SUB, m, 1);
        let full = self.testk(op::I_EQUAL, bits, 32);
        let all = self.cu(u32::MAX);
        self.sel(full, all, m)
    }

    /// The `bits`-bit channel at the `u64` address `addr`, zero where
    /// `valid` does not hold or the access faults.
    fn load_channel(&mut self, addr: u32, bits: u32, valid: u32) -> u32 {
        let bytes = self.opk(op::SHIFT_RIGHT_LOGICAL, bits, 3);
        let size = self.zext(bytes);
        let (ok, word) = self.checked_range(addr, bytes, size, valid);
        let w = self.window_load(word, ok);
        let a = self.lo(addr);
        let sh = self.opk(op::BITWISE_AND, a, 3);
        let sh = self.opk(op::SHIFT_LEFT_LOGICAL, sh, 3);
        let v = self.op(op::SHIFT_RIGHT_LOGICAL, w, sh);
        let m = self.low_mask(bits);
        self.op(op::BITWISE_AND, v, m)
    }

    /// Writes the `bits`-bit channel `v` at `addr` where `valid` holds and
    /// the access does not fault.
    fn store_channel(&mut self, addr: u32, bits: u32, v: u32, valid: u32) {
        let bytes = self.opk(op::SHIFT_RIGHT_LOGICAL, bits, 3);
        let size = self.zext(bytes);
        let (ok, word) = self.checked_range(addr, bytes, size, valid);
        let a = self.lo(addr);
        let sh = self.opk(op::BITWISE_AND, a, 3);
        let sh = self.opk(op::SHIFT_LEFT_LOGICAL, sh, 3);
        let m = self.low_mask(bits);
        let m = self.op(op::SHIFT_LEFT_LOGICAL, m, sh);
        let v = self.op(op::SHIFT_LEFT_LOGICAL, v, sh);
        self.window_store(word, v, Some(m), ok);
    }

    /// The raw channel `raw` of `f` as the shader reads it.
    pub(super) fn decode(&mut self, raw: u32, f: Fmt) -> u32 {
        let un = self.table("unorm8", || {
            (0..256).map(|r| norm_f32(r, 8, false)).collect()
        });
        let sn = self.table("snorm8", || {
            (0..256).map(|r| norm_f32(r, 8, true)).collect()
        });
        let idx = self.opk(op::BITWISE_AND, raw, 255);
        let u = self.m.table_load(un, idx);
        let s = self.m.table_load(sn, idx);
        let n = self.cu(32);
        let sh = self.op(op::I_SUB, n, f.bits);
        let l = self.op(op::SHIFT_LEFT_LOGICAL, raw, sh);
        let si = self.op(op::SHIFT_RIGHT_ARITHMETIC, l, sh);
        let is_un = self.testk(op::I_EQUAL, f.kind, UNORM);
        let is_sn = self.testk(op::I_EQUAL, f.kind, SNORM);
        let is_si = self.testk(op::I_EQUAL, f.kind, SINT);
        let r = self.sel(is_si, si, raw);
        let r = self.sel(is_sn, s, r);
        self.sel(is_un, u, r)
    }

    /// The four channels of the element of `f` at `addr` in RGBA order,
    /// missing ones 0 and alpha 1; all zero where `valid` does not hold.
    pub(super) fn load_element(&mut self, addr: u32, f: Fmt, valid: u32) -> [u32; 4] {
        let one = self.format_one(f);
        let z = self.cu(0);
        let mut out = [z; 4];
        for (k, o) in out.iter_mut().enumerate() {
            let k = k as u32;
            let present = self.testk(op::U_GREATER_THAN, f.comps, k);
            let ok = self.and_b(present, valid);
            let off = self.opk(op::I_MUL, f.bits, k);
            let off = self.opk(op::SHIFT_RIGHT_LOGICAL, off, 3);
            let off = self.zext(off);
            let a = self.op64(op::I_ADD, addr, off);
            let raw = self.load_channel(a, f.bits, ok);
            let v = self.decode(raw, f);
            let missing = if k == 3 { one } else { z };
            let v = self.sel(present, v, missing);
            *o = self.sel(valid, v, z);
        }
        out
    }

    /// The four results DST_SEL_X..W (word 3 bits 11:0 of a V# or T#)
    /// pick from `canon`; a reserved select sets `bad`.
    pub(super) fn dst_sel(&mut self, w3: u32, canon: [u32; 4], f: Fmt) -> ([u32; 4], u32) {
        let one = self.format_one(f);
        let z = self.cu(0);
        let mut bad = self.m.c_bool(false);
        let mut out = [z; 4];
        for (j, o) in out.iter_mut().enumerate() {
            let s = self.opk(op::SHIFT_RIGHT_LOGICAL, w3, 3 * j as u32);
            let s = self.opk(op::BITWISE_AND, s, 7);
            let mut v = z;
            for (k, &c) in canon.iter().enumerate() {
                let is = self.testk(op::I_EQUAL, s, 4 + k as u32);
                v = self.sel(is, c, v);
            }
            let is1 = self.testk(op::I_EQUAL, s, 1);
            *o = self.sel(is1, one, v);
            let lo = self.testk(op::U_GREATER_THAN_EQUAL, s, 2);
            let hi = self.testk(op::U_LESS_THAN, s, 4);
            let r = self.and_b(lo, hi);
            bad = self.or_b(bad, r);
        }
        (out, bad)
    }

    /// Writes channels `vals` (RGBA order) of an element of `f` at `addr`
    /// where `valid` holds, all or none: a value its channel cannot hold,
    /// or a normalized format, drops the element and sets the image fault.
    pub(super) fn store_element(&mut self, addr: u32, f: Fmt, vals: [u32; 4], valid: u32) {
        let mut fits = self.m.c_bool(true);
        let mut enc = Vec::new();
        for (k, &v) in vals.iter().enumerate() {
            let present = self.testk(op::U_GREATER_THAN, f.comps, k as u32);
            let m = self.low_mask(f.bits);
            let bits = self.op(op::BITWISE_AND, v, m);
            let n = self.cu(32);
            let sh = self.op(op::I_SUB, n, f.bits);
            let l = self.op(op::SHIFT_LEFT_LOGICAL, v, sh);
            let se = self.op(op::SHIFT_RIGHT_ARITHMETIC, l, sh);
            let u_ok = self.test(op::I_EQUAL, bits, v);
            let s_ok = self.test(op::I_EQUAL, se, v);
            let is_u = self.testk(op::I_EQUAL, f.kind, UINT);
            let is_s = self.testk(op::I_EQUAL, f.kind, SINT);
            let is_f = self.testk(op::I_EQUAL, f.kind, FLOAT);
            let a = self.and_b(is_u, u_ok);
            let b = self.and_b(is_s, s_ok);
            let ok = self.or_b(a, b);
            let ok = self.or_b(ok, is_f);
            let absent = self.not_b(present);
            let ok = self.or_b(ok, absent);
            fits = self.and_b(fits, ok);
            enc.push((present, bits));
        }
        let bad = self.not_b(fits);
        let report = self.and_b(bad, valid);
        let k = self.cu(fault::IMAGE);
        let z = self.cu(0);
        let flag = self.sel(report, k, z);
        self.fault(flag);
        let go = self.and_b(valid, fits);
        for (k, (present, bits)) in enc.into_iter().enumerate() {
            let ok = self.and_b(go, present);
            let off = self.opk(op::I_MUL, f.bits, k as u32);
            let off = self.opk(op::SHIFT_RIGHT_LOGICAL, off, 3);
            let off = self.zext(off);
            let a = self.op64(op::I_ADD, addr, off);
            self.store_channel(a, f.bits, bits, ok);
        }
    }

    /// ORs `bits` into the fault word where the bool `c` holds.
    pub(super) fn fault_if(&mut self, c: u32, bits: u32) {
        let k = self.cu(bits);
        let z = self.cu(0);
        let f = self.sel(c, k, z);
        self.fault(f);
    }
}
