//! The bytes code and constants come from: the platform's code image and
//! the proven copies to RAM.

use std::collections::HashSet;

use relift_cpu_arm32::decode::{self, Profile};
use relift_cpu_arm32::lift::{self, LiftError, Lifted, VecMode};

use crate::config::Options;
use crate::loc::Loc;
use crate::platform::{Kind, Platform};
use crate::report::{CopyKind, RamCopy};

#[derive(Clone)]
pub(crate) struct Image<'a> {
    pub platform: &'a dyn Platform,
    pub options: Options,
    pub copies: Vec<RamCopy>,
    pub copyable_code: Option<std::ops::Range<u32>>,
    /// The image bytes discovered code stores to at constant addresses:
    /// variables, whose image bytes are only their first values.
    pub written: HashSet<u32>,
    /// Seeds that open no stack frame: candidates that become entries as
    /// code addresses taken do, once their own run checks out.
    pub seeds: Vec<Loc>,
}

fn le(b: &[u8]) -> u32 {
    b.iter()
        .rev()
        .fold(0u32, |acc, x| (acc << 8) | u32::from(*x))
}

impl<'a> Image<'a> {
    pub(crate) fn new(platform: &'a dyn Platform, options: Options) -> Image<'a> {
        Image {
            platform,
            options,
            copies: Vec::new(),
            copyable_code: platform.copyable_code(),
            written: HashSet::new(),
            seeds: Vec::new(),
        }
    }

    /// Whether Thumb code has 32-bit instructions (ARMv7 Thumb-2).
    pub(crate) fn wide_thumb(&self) -> bool {
        self.platform.profile() == Profile::V7
    }

    /// The length in bytes of the instruction at `loc`: 4 in ARM state
    /// and for a 32-bit Thumb instruction, else 2.
    pub(crate) fn ilen(&self, loc: Loc) -> u32 {
        if loc.thumb
            && self.wide_thumb()
            && self
                .read(loc.copy, loc.addr, 2)
                .is_some_and(|h| decode::is_t32(h as u16))
        {
            4
        } else {
            loc.size()
        }
    }

    /// The location of the instruction after the one at `loc`.
    pub(crate) fn next(&self, loc: Loc) -> Loc {
        Loc {
            addr: loc.addr.wrapping_add(self.ilen(loc)),
            ..loc
        }
    }

    /// The IT state the Thumb instruction at `loc` runs in on ARMv7: that
    /// of the nearest `IT` before it (a halfword `0xBFxy` with a mask `y`
    /// other than zero, up to four instructions back) whose block, walked
    /// forward by instruction lengths, reaches `loc` while the state is
    /// still set; 0 outside an IT block. It is read from the bytes alone,
    /// so it does not depend on the order code is lifted in.
    pub(crate) fn it_at(&self, loc: Loc) -> u8 {
        if !loc.thumb || !self.wide_thumb() {
            return 0;
        }
        for back in 1..=8u32 {
            let Some(at) = loc.addr.checked_sub(2 * back) else {
                break;
            };
            let Some(h) = self.read(loc.copy, at, 2) else {
                break;
            };
            if h & 0xFF00 != 0xBF00 || h & 0xF == 0 {
                continue;
            }
            let mut st = (h & 0xFF) as u8;
            let mut a = at.wrapping_add(2);
            while st != 0 && a < loc.addr {
                a = a.wrapping_add(self.ilen(Loc { addr: a, ..loc }));
                st = lift::t32::advance(st);
            }
            if a == loc.addr && st != 0 {
                return st;
            }
        }
        0
    }

    /// Lifts `word`, the instruction fetched at `loc` ([`Image::fetch`]),
    /// on the platform's profile: a Thumb instruction on ARMv7 in the IT
    /// state [`Image::it_at`] gives. An
    /// instruction the profile does not lift is lifted from the
    /// platform's stand-in.
    pub(crate) fn lift(&self, loc: Loc, word: u32) -> Result<Lifted, LiftError> {
        let profile = self.platform.profile();
        let one = |w: u32| {
            if loc.thumb && self.wide_thumb() {
                let t =
                    lift::t32::lift_thumb(w, loc.addr, profile, VecMode::SCALAR, self.it_at(loc))?;
                Ok(t.lifted)
            } else {
                lift::lift_for(w, loc.addr, loc.thumb, profile)
            }
        };
        one(word).or_else(|e| {
            let w = self.platform.stand_in(word, loc.thumb).ok_or(e)?;
            one(w)
        })
    }

    /// Whether code stores to one of the image bytes `addr..addr + n`.
    pub(crate) fn variable(&self, addr: u32, n: u32) -> bool {
        self.platform.image_writable()
            || (0..n).any(|i| self.written.contains(&addr.wrapping_add(i)))
    }

    /// What `addr` holds.
    pub(crate) fn kind(&self, addr: u32) -> Kind {
        self.platform.kind(addr)
    }

    /// Whether `addr` is in work RAM.
    pub(crate) fn is_ram(&self, addr: u32) -> bool {
        self.kind(addr) == Kind::Ram
    }

    pub(crate) fn is_copyable_image(&self, addr: u32) -> bool {
        self.copyable_code
            .as_ref()
            .is_some_and(|r| r.contains(&addr))
            && self.kind(addr) == Kind::Image
    }

    /// The image bytes at `addr`.
    pub(crate) fn rom_bytes(&self, addr: u32, n: u32) -> Option<&'a [u8]> {
        self.platform.image(addr, n)
    }

    /// Reads `n` bytes (1, 2 or 4) at `addr` as the code of `copy` sees
    /// them, when they are in the image or in that copy.
    pub(crate) fn read(&self, copy: Option<u16>, addr: u32, n: u32) -> Option<u32> {
        if let Some(i) = copy
            && (self.is_ram(addr) || (self.is_copyable_image(addr) && self.holds(i, addr)))
        {
            let c = self.copies.get(usize::from(i))?;
            let off = addr.checked_sub(c.dst)? as usize;
            return c.bytes.get(off..off + n as usize).map(le);
        }
        self.rom_bytes(addr, n).map(le)
    }

    /// The instruction word or halfword at `loc`.
    /// A 32-bit Thumb instruction is its two halfwords, the first in the
    /// low 16 bits.
    pub(crate) fn fetch(&self, loc: Loc) -> Option<u32> {
        if !loc.addr.is_multiple_of(loc.size()) {
            return None;
        }
        let copy = match (self.kind(loc.addr), loc.copy) {
            (Kind::Image, None) => None,
            (Kind::Ram, Some(c)) => Some(c),
            (Kind::Image, Some(c))
                if self.is_copyable_image(loc.addr) && self.holds(c, loc.addr) =>
            {
                Some(c)
            }
            _ => return None,
        };
        let first = self.read(copy, loc.addr, loc.size())?;
        if loc.thumb && self.wide_thumb() && decode::is_t32(first as u16) {
            let second = self.read(copy, loc.addr.wrapping_add(2), 2)?;
            return Some(first | second << 16);
        }
        Some(first)
    }

    /// The copies whose destination holds `addr`, but for rewrites, which
    /// code reaches only from inside them.
    pub(crate) fn copies_at(&self, addr: u32) -> Vec<u16> {
        self.copies
            .iter()
            .enumerate()
            .filter(|(_, c)| {
                addr.wrapping_sub(c.dst) < c.len() && !matches!(c.kind, CopyKind::Rewrite(_))
            })
            .filter_map(|(i, _)| u16::try_from(i).ok())
            .collect()
    }

    /// Whether copy `c` holds `addr`.
    pub(crate) fn holds(&self, c: u16, addr: u32) -> bool {
        self.copies
            .get(usize::from(c))
            .is_some_and(|c| addr.wrapping_sub(c.dst) < c.len())
    }

    /// The copy a rewrite `c` was made from, or `c`.
    /// Whether copy `c` is one function of a table a writer copies
    /// ([`CopyKind::Table`]): an alternative to the other copies at its
    /// address, not a rewrite of them.
    pub(crate) fn is_table(&self, c: u16) -> bool {
        matches!(
            self.copies.get(usize::from(c)).map(|c| c.kind),
            Some(CopyKind::Table(_))
        )
    }

    pub(crate) fn base(&self, c: u16) -> u16 {
        match self.copies.get(usize::from(c)).map(|c| c.kind) {
            Some(CopyKind::Rewrite(b)) => b,
            _ => c,
        }
    }

    /// The bytes a copy can read at `src`: the image, or a loaded image
    /// where the loader put it.
    pub(crate) fn source(&self, src: u32, n: u32) -> Option<&[u8]> {
        if let Some(b) = self.rom_bytes(src, n) {
            return Some(b);
        }
        let c = self.copies.iter().find(|c| c.kind == CopyKind::Load)?;
        let off = src.checked_sub(c.dst)? as usize;
        c.bytes.get(off..off + n as usize)
    }

    /// The `n` bytes at `src` that code copies from there: the image, a
    /// loaded image, or a copy in RAM that holds them (a program that runs
    /// from a copy and copies its own code on).
    pub(crate) fn code_bytes(&self, src: u32, n: u32) -> Option<&[u8]> {
        self.source(src, n).or_else(|| {
            self.copies_at(src).into_iter().find_map(|i| {
                let c = self.copies.get(usize::from(i))?;
                let off = src.checked_sub(c.dst)? as usize;
                c.bytes.get(off..off.checked_add(n as usize)?)
            })
        })
    }

    /// Whether `addr` is in the image or in a loaded image.
    pub(crate) fn is_source(&self, addr: u32) -> bool {
        self.source(addr, 1).is_some()
    }

    /// Whether `addr` is inside the image.
    pub(crate) fn in_image(&self, addr: u32) -> bool {
        self.rom_bytes(addr, 1).is_some()
    }
}
