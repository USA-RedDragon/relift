//! The register save and restore helper families of Xbox 360 code
//! (`__savegprlr_N` and `__restgprlr_N`, `__savefpr_N` and `__restfpr_N`,
//! `__savevmx_N` and `__restvmx_N` for N from 14 to 31), found by their
//! fixed word patterns. Each family is one run of straight-line code with
//! an entry per register: a prologue calls the entry of the first register
//! it saves and falls through the rest, and an epilogue branches to the
//! restore entry instead of returning. The entries are discovery roots with
//! their names and are lifted as normal code; the patterns are checked
//! against the Sail model's decoder by this module's tests.

use relift_xbox360_formats::{Image, SectionKind};

/// The first register a helper family saves or restores.
pub const FIRST: u8 = 14;
/// How many registers a family covers (14 to 31).
pub const COUNT: usize = 18;

/// One family of helpers.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Family {
    /// `__savegprlr_N`: stores r14..r31 below r1 and LR (in r12) at -8.
    SaveGprLr,
    /// `__restgprlr_N`: loads r14..r31 and LR, and returns to it.
    RestGprLr,
    /// `__savefpr_N`: stores f14..f31 below r12.
    SaveFpr,
    /// `__restfpr_N`: loads f14..f31 from below r12.
    RestFpr,
    /// `__savevmx_N`: stores v14..v31 below r12, through r11.
    SaveVmx,
    /// `__restvmx_N`: loads v14..v31 from below r12, through r11.
    RestVmx,
}

impl Family {
    /// Every family.
    pub const ALL: [Family; 6] = [
        Family::SaveGprLr,
        Family::RestGprLr,
        Family::SaveFpr,
        Family::RestFpr,
        Family::SaveVmx,
        Family::RestVmx,
    ];

    /// The name prefix of the family's entries.
    pub fn prefix(self) -> &'static str {
        match self {
            Family::SaveGprLr => "__savegprlr",
            Family::RestGprLr => "__restgprlr",
            Family::SaveFpr => "__savefpr",
            Family::RestFpr => "__restfpr",
            Family::SaveVmx => "__savevmx",
            Family::RestVmx => "__restvmx",
        }
    }

    /// The words of one register's step.
    pub fn stride(self) -> usize {
        match self {
            Family::SaveVmx | Family::RestVmx => 2,
            _ => 1,
        }
    }

    /// The words of the step for register `n` (14 to 31).
    fn step(self, n: u8) -> Vec<u32> {
        let r = u32::from(n);
        let below = 32 - r;
        let d = |off: u32| (off.wrapping_neg()) & 0xFFFF;
        match self {
            Family::SaveGprLr => vec![dform(62, r, 1, d(8 * below + 8))],
            Family::RestGprLr => vec![dform(58, r, 1, d(8 * below + 8))],
            Family::SaveFpr => vec![dform(54, r, 12, d(8 * below))],
            Family::RestFpr => vec![dform(50, r, 12, d(8 * below))],
            Family::SaveVmx => vec![dform(14, 11, 0, d(16 * below)), xform(r, 11, 12, 231)],
            Family::RestVmx => vec![dform(14, 11, 0, d(16 * below)), xform(r, 11, 12, 103)],
        }
    }

    /// The words after the last step.
    fn tail(self) -> Vec<u32> {
        match self {
            Family::SaveGprLr => vec![dform(36, 12, 1, 0xFFF8), BLR],
            Family::RestGprLr => vec![dform(32, 12, 1, 0xFFF8), MTLR_R12, BLR],
            _ => vec![BLR],
        }
    }

    /// The whole run of words, the step of r14 first.
    pub fn words(self) -> Vec<u32> {
        let mut w: Vec<u32> = (FIRST..FIRST + COUNT as u8)
            .flat_map(|n| self.step(n))
            .collect();
        w.extend(self.tail());
        w
    }
}

const BLR: u32 = 0x4E80_0020;
const MTLR_R12: u32 = 0x7D88_03A6;

fn dform(op: u32, rt: u32, ra: u32, d: u32) -> u32 {
    op << 26 | rt << 21 | ra << 16 | d
}

fn xform(rt: u32, ra: u32, rb: u32, xo: u32) -> u32 {
    31 << 26 | rt << 21 | ra << 16 | rb << 11 | xo << 1
}

/// One helper entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Helper {
    /// Its family.
    pub family: Family,
    /// The first register it handles (14 to 31).
    pub reg: u8,
    /// Its address.
    pub addr: u32,
}

impl Helper {
    /// The entry's name, such as `__savegprlr_28`.
    pub fn name(&self) -> String {
        format!("{}_{}", self.family.prefix(), self.reg)
    }
}

/// Every helper entry in the code sections of `image`, by address.
pub fn find(image: &Image) -> Vec<Helper> {
    let mut out = Vec::new();
    for s in image
        .sections
        .iter()
        .filter(|s| s.exec || s.kind == SectionKind::Code)
    {
        let Some(bytes) = image.bytes(s.addr, s.size as usize) else {
            continue;
        };
        let words: Vec<u32> = bytes
            .as_chunks::<4>()
            .0
            .iter()
            .map(|w| u32::from_be_bytes(*w))
            .collect();
        for family in Family::ALL {
            let pat = family.words();
            let mut i = 0;
            while i + pat.len() <= words.len() {
                if words[i..i + pat.len()] == pat[..] {
                    for k in 0..COUNT {
                        out.push(Helper {
                            family,
                            reg: FIRST + k as u8,
                            addr: s.addr + 4 * (i + k * family.stride()) as u32,
                        });
                    }
                    i += pat.len();
                } else {
                    i += 1;
                }
            }
        }
    }
    out.sort_by_key(|h| h.addr);
    out
}
