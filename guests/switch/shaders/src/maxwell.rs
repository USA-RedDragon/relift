//! Maxwell (Switch 1) programs in raw bytes: every NVN code header
//! (graphics or dedicated compute magic followed by zeros) that starts a
//! program `relift_gpu_sm53::Program::parse` accepts. A program's bytes
//! are its 0x50-byte SPH (graphics) and its code through the last bundle
//! control reaches.

use relift_gpu_nv::program::Stage;
use relift_gpu_sm53::program::{
    CODE_HEADER_LEN, CODE_MAGIC, COMPUTE_HEADER_LEN, COMPUTE_MAGIC, SPH_LEN,
};
use relift_gpu_sm53::{ParseError, Program};

use crate::carve::{Kind, find_all};

/// The bytes every code header starts with.
fn header() -> [u8; CODE_HEADER_LEN] {
    let mut h = [0u8; CODE_HEADER_LEN];
    h[..4].copy_from_slice(&CODE_MAGIC.to_le_bytes());
    h
}

/// One program found.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Found {
    /// Where its code header starts.
    pub at: usize,
    /// Graphics or compute.
    pub kind: Kind,
    /// The SPH stage (1 VS to 5 PS), 0 for compute.
    pub stage: u8,
    /// The SPH (graphics) and the code.
    pub bytes: Vec<u8>,
    /// Bytes of SPH before the code: 0x50, or 0 for compute.
    pub sph: usize,
}

/// Every program in `b`, and the code headers that start no program with
/// the reason.
pub fn carve(b: &[u8]) -> (Vec<Found>, Vec<(usize, ParseError)>) {
    let h = header();
    let mut found = Vec::new();
    let mut errors = Vec::new();
    let mut compute = [0u8; COMPUTE_HEADER_LEN];
    compute[..4].copy_from_slice(&COMPUTE_MAGIC.to_le_bytes());
    let headers = find_all(b, &h)
        .map(|at| (at, CODE_HEADER_LEN))
        .chain(find_all(b, &compute).map(|at| (at, COMPUTE_HEADER_LEN)));
    for (at, header_len) in headers {
        match Program::parse(&b[at..]) {
            Ok(p) => {
                let stage = match p.stage() {
                    Stage::Vertex => 1,
                    Stage::TessControl => 2,
                    Stage::TessEval => 3,
                    Stage::Geometry => 4,
                    Stage::Fragment => 5,
                    _ => 0,
                };
                let (kind, sph) = if p.sph.is_some() {
                    (Kind::Graphics, SPH_LEN)
                } else {
                    (Kind::Compute, 0)
                };
                let start = at + header_len;
                let mut bytes = b[start..start + sph + p.code.len()].to_vec();
                if let Some(window) = bank_window(b, at, header_len + sph, p.code.len()) {
                    bytes = relift_gpu_sm53::lower::with_bank(&bytes, window);
                }
                found.push(Found {
                    at,
                    kind,
                    stage,
                    bytes,
                    sph,
                });
            }
            Err(e) => errors.push((at, e)),
        }
    }
    (found, errors)
}

/// The top 12 bits of a `BRX`.
const BRX_OP: u64 = 0xe25;

/// The first `BANK_WINDOW` bytes of the constant bank 1 of the program with its code header at `at` in `b`,
/// when the program has a `BRX` (which jumps through that bank) and the bytes are there. The NVN driver puts the
/// bank after the program at the next 0x100 from its header (its control section says where; the runtime keys on
/// the bytes it finds there, so a program for which this rule is wrong is not found loudly, never run wrongly).
fn bank_window(b: &[u8], at: usize, prefix: usize, code_len: usize) -> Option<&[u8]> {
    let code = b.get(at + prefix..at + prefix + code_len)?;
    let has_brx = code.as_chunks::<32>().0.iter().any(|c| {
        (1..4).any(|k| {
            u64::from_le_bytes(c[8 * k..8 * k + 8].try_into().expect("eight")) >> 52 == BRX_OP
        })
    });
    if !has_brx {
        return None;
    }
    let end = prefix + code_len;
    // The reachable span excludes an unreachable BRA self / NOP / NOP
    // bundle. When the span ends exactly on a bank boundary the bundle
    // occupies that boundary, not the jump table. Keep it out of the key.
    let mut off = end.next_multiple_of(0x100);
    if end == off
        && let Some(bundle) = b.get(at + end..at + end + 32)
    {
        const BRA_SELF: u64 = 0xe240_0fff_ff07_000f;
        const NOP: u64 = 0x50b0_0000_0007_0f00;
        if bundle[8..16] == BRA_SELF.to_le_bytes()
            && bundle[16..24] == NOP.to_le_bytes()
            && bundle[24..] == NOP.to_le_bytes()
        {
            off += 0x100;
        }
    }
    b.get(at + off..at + off + relift_gpu_sm53::lower::BANK_WINDOW)
}
