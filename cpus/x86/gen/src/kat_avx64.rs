//! Known-answer vectors for the AVX and AVX2 templates in 64-bit mode,
//! from this machine's CPU through `kat/runner64-avx.c` (XRSTOR in, FXSAVE
//! and XSAVE out). The forms are those of `kat_avx.rs`, with the memory
//! operand `[disp32]` written with a SIB byte (ModR/M.rm 101b alone is
//! RIP-relative here), and each form again with VEX.R, VEX.B and the top
//! bit of VEX.vvvv set, so registers 8 to 15 are read and written. The
//! files are `cpus/x86/tests/kat64-avx/<class>.txt`, one line a vector:
//!
//! ```text
//! code r0..r15 rflags mxcsr xmm ymmh mem -> r0..r15 rflags signal mxcsr xmm ymmh mem
//! ```
//!
//! `xmm` and `ymmh` are the sixteen registers' low and high 128 bits,
//! comma-separated; after the arrow they and `mem` are `=` when unchanged.

use std::fmt::Write as _;
use std::io::Write as _;
use std::process::Stdio;

use crate::kat_avx::{self, MEM, MEM_BASE};

/// The runner's record size for memory.
const RUNNER_MEM: usize = 64;
/// Vectors per form.
const PER_FORM: usize = 4;

/// A small deterministic generator (xorshift64*).
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }

    fn byte(&mut self) -> u8 {
        match self.next() % 8 {
            0 => 0,
            1 => 0xFF,
            2 => 0x80,
            3 => 0x7F,
            4 => 1,
            5 => (self.next() % 40) as u8,
            _ => self.next() as u8,
        }
    }

    fn vec(&mut self) -> u128 {
        let mut v = 0u128;
        for k in 0..16 {
            v |= u128::from(self.byte()) << (8 * k);
        }
        v
    }

    fn value(&mut self) -> u64 {
        match self.next() % 6 {
            0 => 0,
            1 => u64::MAX,
            2 => 0x8000_0000_0000_0000,
            3 => self.next() & 0xFFFF,
            _ => self.next(),
        }
    }
}

/// The form `b` (a VEX instruction of IA-32 code) as 64-bit code: a
/// `[disp32]` memory operand takes a SIB byte; with `high`, VEX.R, VEX.B
/// and the top bit of vvvv name registers 8 to 15.
fn to_long(b: &[u8], high: bool) -> Vec<u8> {
    let mut b = b.to_vec();
    if b[0] != 0xC4 && b[0] != 0xC5 {
        let pre = b.iter().take_while(|x| **x == 0x66).count();
        let modrm_at = match b[pre] {
            0x0F => pre + 3,
            _ => pre + 1,
        };
        if b[modrm_at] & 0xC7 == 0x05 {
            b[modrm_at] = (b[modrm_at] & 0x38) | 0x04;
            b.insert(modrm_at + 1, 0x25);
        }
        if high {
            let rex = if b[modrm_at] & 0xC0 == 0xC0 {
                0x45
            } else {
                0x44
            };
            b.insert(pre, rex);
        }
        return b;
    }
    let c4 = b[0] == 0xC4;
    let op_at = if c4 { 3 } else { 2 };
    let modrm_at = op_at + 1;
    if b.len() > modrm_at && b[modrm_at] & 0xC7 == 0x05 {
        b[modrm_at] = (b[modrm_at] & 0x38) | 0x04;
        b.insert(modrm_at + 1, 0x25);
    }
    if high {
        let p = if c4 { 2 } else { 1 };
        b[1] &= !0x80;
        if c4 {
            b[1] &= !0x20;
        }
        b[p] &= !0x40;
    }
    b
}

/// The 64-bit mode forms of class `class`.
fn forms(class: &str) -> Option<Vec<(Vec<u8>, usize)>> {
    let mut out = Vec::new();
    for f in kat_avx::forms(class)? {
        let (bytes, imm) = f.parts();
        for high in [false, true] {
            out.push((to_long(bytes, high), imm));
        }
    }
    Some(out)
}

fn list(v: &[u128]) -> String {
    v.iter()
        .map(|x| format!("{x:x}"))
        .collect::<Vec<_>>()
        .join(",")
}

/// Runs class `class` through `runner` and gives the vector file.
///
/// # Errors
///
/// The runner fails or answers short, or the class is unknown.
pub fn run(
    runner: &str,
    class: &str,
    len_of: &dyn Fn(&[u8]) -> Option<usize>,
) -> Result<String, String> {
    let forms = forms(class).ok_or_else(|| format!("no class {class}"))?;
    let mut rng = Rng(0x5851_F42D_4C95_7F2D
        ^ class
            .bytes()
            .fold(0u64, |a, b| a.rotate_left(5) ^ u64::from(b)));
    let mut recs = Vec::new();
    let mut input = Vec::new();
    for (bytes, imm) in &forms {
        for _ in 0..PER_FORM {
            let mut code = bytes.clone();
            for _ in 0..*imm {
                code.push(rng.next() as u8);
            }
            if let Some(len) = len_of(&code)
                && len != code.len()
            {
                return Err(format!("{code:02x?}: the lifter says {len} bytes"));
            }
            let mut regs = [0u64; 16];
            for r in &mut regs {
                *r = rng.value();
            }
            regs[4] = u64::from(MEM_BASE) + 0x20;
            let flags = (rng.next() & 0x8D5) | 0x202;
            let mut xmm = [0u128; 16];
            let mut ymmh = [0u128; 16];
            for k in 0..16 {
                xmm[k] = rng.vec();
                ymmh[k] = rng.vec();
            }
            let mut mem = [0u8; MEM];
            for b in &mut mem {
                *b = rng.byte();
            }
            let mut mx = 0x1F80u32;
            match class {
                "avx-fma" => {
                    let mut nx = || rng.next();
                    for k in 0..16 {
                        xmm[k] = kat_avx::fp_vec(&mut nx);
                        ymmh[k] = kat_avx::fp_vec(&mut nx);
                    }
                    for c in mem.chunks_mut(16) {
                        c.copy_from_slice(&kat_avx::fp_vec(&mut nx).to_le_bytes());
                    }
                    mx = kat_avx::MXCSRS[(nx() % kat_avx::MXCSRS.len() as u64) as usize];
                }
                "sse42-str" => {
                    let mut nx = || rng.next();
                    for lane in &mut xmm {
                        *lane = kat_avx::str_vec(&mut nx);
                    }
                    for c in mem.chunks_mut(16) {
                        c.copy_from_slice(&kat_avx::str_vec(&mut nx).to_le_bytes());
                    }
                    regs[0] = u64::from(kat_avx::str_len(&mut nx));
                    regs[2] = u64::from(kat_avx::str_len(&mut nx));
                }
                _ => {}
            }
            let mut fx = [0u8; 512];
            fx[0..2].copy_from_slice(&0x037Fu16.to_le_bytes());
            fx[24..28].copy_from_slice(&mx.to_le_bytes());
            fx[28..32].copy_from_slice(&0xFFFFu32.to_le_bytes());
            for (k, x) in xmm.iter().enumerate() {
                fx[160 + 16 * k..176 + 16 * k].copy_from_slice(&x.to_le_bytes());
            }
            let mut c16 = [0u8; 16];
            c16[..code.len()].copy_from_slice(&code);
            input.extend_from_slice(&c16);
            input.extend_from_slice(&(code.len() as u64).to_le_bytes());
            for r in regs {
                input.extend_from_slice(&r.to_le_bytes());
            }
            input.extend_from_slice(&flags.to_le_bytes());
            input.extend_from_slice(&fx);
            for h in ymmh {
                input.extend_from_slice(&h.to_le_bytes());
            }
            input.extend_from_slice(&mem);
            recs.push((code, regs, flags, mx, xmm, ymmh, mem));
        }
    }
    let mut child = relift_proc::command(runner)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|e| format!("{runner}: {e}"))?;
    let mut stdin = child.stdin.take().ok_or("no stdin")?;
    let writer = std::thread::spawn(move || stdin.write_all(&input));
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    let _ = writer.join();
    let rec = 8 * 18 + 512 + 256 + RUNNER_MEM;
    if out.stdout.len() != recs.len() * rec {
        return Err(format!(
            "{} answers for {} records ({})",
            out.stdout.len() / rec,
            recs.len(),
            out.status
        ));
    }
    let mut text = format!(
        "# {class}: {} vectors from {}, 64-bit mode (relift-cpu-x86-gen kat-avx64)\n",
        recs.len(),
        crate::runner_cpu()
    );
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    let at = |s: &[u8], o: usize| {
        let mut x = [0u8; 16];
        x.copy_from_slice(&s[o..o + 16]);
        u128::from_le_bytes(x)
    };
    for (i, (code, regs, flags, mx_in, xmm, ymmh, mem)) in recs.iter().enumerate() {
        let o = &out.stdout[i * rec..(i + 1) * rec];
        let q = |k: usize| {
            let mut x = [0u8; 8];
            x.copy_from_slice(&o[8 * k..8 * k + 8]);
            u64::from_le_bytes(x)
        };
        let fx = &o[144..656];
        let h = &o[656..912];
        let after = &o[912..912 + MEM];
        let oxmm: Vec<u128> = (0..16).map(|k| at(fx, 160 + 16 * k)).collect();
        let oymmh: Vec<u128> = (0..16).map(|k| at(h, 16 * k)).collect();
        let mx = u32::from_le_bytes([fx[24], fx[25], fx[26], fx[27]]);
        let _ = write!(text, "{} ", hex(code));
        for r in regs {
            let _ = write!(text, "{r:x} ");
        }
        let _ = write!(
            text,
            "{flags:x} {mx_in:x} {} {} {} ->",
            list(xmm),
            list(ymmh),
            hex(mem)
        );
        for k in 0..16 {
            let _ = write!(text, " {:x}", q(k));
        }
        let same = |a: &[u128], b: &[u128]| if a == b { "=".to_string() } else { list(a) };
        let m = if after == &mem[..] {
            "=".to_string()
        } else {
            hex(after)
        };
        let _ = writeln!(
            text,
            " {:x} {:x} {mx:x} {} {} {m}",
            q(16),
            q(17),
            same(&oxmm, xmm),
            same(&oymmh, ymmh)
        );
    }
    Ok(text)
}
