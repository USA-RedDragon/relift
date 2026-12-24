//! A decrypted cartridge set, from loose files or a container.

use crate::error::{Error, Refusal, Result};
use crate::porder::{ByteOrder, swap_words};

/// A ROM role in a set.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Role {
    /// Program ROM number n (1-based); several are concatenated in order.
    P(u8),
    /// The fix layer ROM.
    S,
    /// The Z80 program ROM.
    M1,
    /// Voice ROM number n (1-based).
    V(u8),
    /// Sprite ROM number n (1-based); odd and even numbers form a pair.
    C(u8),
}

impl Role {
    /// The role a name says: `p1`, `s1`, `m1`, `v2`, `c3`, case-insensitive,
    /// as the whole name, as its extension or as the part after the last
    /// `-` of its stem.
    ///
    /// # Errors
    ///
    /// The name says no role.
    pub fn from_name(name: &str) -> Result<Role> {
        let lower = name.to_ascii_lowercase();
        let (stem, ext) = match lower.rsplit_once('.') {
            Some((s, e)) => (s.to_string(), Some(e.to_string())),
            None => (lower.clone(), None),
        };
        let tail = stem.rsplit('-').next().unwrap_or("").to_string();
        let tries = ext.into_iter().chain([tail, stem]);
        for t in tries {
            if let Some(r) = Role::word(&t) {
                return Ok(r);
            }
        }
        Err(Error::BadRole(name.to_string()))
    }

    fn word(w: &str) -> Option<Role> {
        let (head, num) = w.split_at(w.find(|c: char| c.is_ascii_digit())?);
        let n: u8 = num.parse().ok().filter(|&n| n >= 1)?;
        match head {
            "p" => Some(Role::P(n)),
            "s" if n == 1 => Some(Role::S),
            "m" if n == 1 => Some(Role::M1),
            "v" => Some(Role::V(n)),
            "c" => Some(Role::C(n)),
            _ => None,
        }
    }
}

/// What the caller knows about how the set was dumped; each flag is a
/// reason to refuse it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Declared {
    /// The C ROMs (and the fix data in them) are CMC-encrypted.
    pub cmc: bool,
    /// The M1 ROM is encrypted.
    pub m1_encrypted: bool,
    /// The V ROMs are PCM2-encrypted.
    pub pcm2: bool,
    /// The P ROM is SMA-protected.
    pub sma: bool,
    /// The P ROM is PVC-protected.
    pub pvc: bool,
}

impl Declared {
    /// The first flag set, as the text of the refusal.
    #[must_use]
    pub fn refusal(&self) -> Option<Refusal> {
        let kinds = [
            (self.cmc, "CMC-encrypted"),
            (self.m1_encrypted, "to have an encrypted M1"),
            (self.pcm2, "PCM2-encrypted"),
            (self.sma, "SMA-protected"),
            (self.pvc, "PVC-protected"),
        ];
        kinds
            .into_iter()
            .find(|(on, _)| *on)
            .map(|(_, k)| Refusal::Declared(k))
    }
}

/// Facts read from the P ROM header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ProgramInfo {
    /// The initial stack pointer at 0.
    pub stack: u32,
    /// The initial program counter at 4.
    pub entry: u32,
    /// The NGH word at `$108`.
    pub ngh: u16,
}

impl ProgramInfo {
    /// Read the vectors and the NGH word of a native-order P ROM.
    #[must_use]
    pub fn of(p: &[u8]) -> Option<ProgramInfo> {
        let be32 = |o: usize| {
            p.get(o..o + 4)
                .map(|b| u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
        };
        let ngh = p
            .get(0x108..0x10A)
            .map(|b| u16::from_be_bytes([b[0], b[1]]))?;
        Some(ProgramInfo {
            stack: be32(0)?,
            entry: be32(4)?,
            ngh,
        })
    }
}

/// Where a set came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// A TerraOnion `.neo` container.
    Neo,
    /// Loose files.
    Loose,
}

impl Source {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Neo => "neo",
            Source::Loose => "loose",
        }
    }
}

/// A validated, decrypted set.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Set {
    /// Where it came from.
    pub source: Source,
    /// The P ROM in native (68000) byte order.
    pub p: Vec<u8>,
    /// The byte order the P ROM was stored in.
    pub p_order: ByteOrder,
    /// The fix ROM.
    pub s: Vec<u8>,
    /// The Z80 ROM; may be empty.
    pub m1: Vec<u8>,
    /// The voice ROMs, in order.
    pub v: Vec<Vec<u8>>,
    /// The sprite ROM, the pairs interleaved: the odd-numbered ROM of a
    /// pair supplies the even bytes, the even-numbered the odd bytes.
    pub c: Vec<u8>,
    /// Facts from the P ROM header.
    pub program: ProgramInfo,
}

impl Set {
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn build(
        source: Source,
        p: Vec<u8>,
        order: Option<ByteOrder>,
        s: Vec<u8>,
        m1: Vec<u8>,
        v: Vec<Vec<u8>>,
        c: Vec<u8>,
        declared: &Declared,
    ) -> Result<Set> {
        if let Some(r) = declared.refusal() {
            return Err(Error::Refused(r));
        }
        if p.is_empty() {
            return Err(Error::Missing("P"));
        }
        if !p.len().is_multiple_of(2) {
            return Err(Error::BadSize(format!("P ROM of {} bytes is odd", p.len())));
        }
        if s.is_empty() && !c.is_empty() {
            return Err(Error::Refused(Refusal::FixInGraphics));
        }
        if s.is_empty() {
            return Err(Error::Missing("S"));
        }
        let found = ByteOrder::detect(&p);
        let p_order = match (order, found) {
            (Some(o), _) if o.matches(&p) => o,
            (Some(_), _) | (None, None) => {
                return Err(Error::Refused(Refusal::NoProgramSignature));
            }
            (None, Some(o)) => o,
        };
        let p = if p_order == ByteOrder::WordSwapped {
            swap_words(&p)
        } else {
            p
        };
        let program = ProgramInfo::of(&p).ok_or(Error::Truncated("P ROM header"))?;
        Ok(Set {
            source,
            p,
            p_order,
            s,
            m1,
            v,
            c,
            program,
        })
    }
}

/// A set being assembled from loose files, by role.
#[derive(Clone, Debug, Default)]
pub struct LooseSet {
    files: Vec<(Role, Vec<u8>)>,
    /// How the set was dumped.
    pub declared: Declared,
    /// The P ROM byte order, when known; detected when `None`.
    pub p_order: Option<ByteOrder>,
}

impl LooseSet {
    /// An empty set.
    #[must_use]
    pub fn new() -> LooseSet {
        LooseSet::default()
    }

    /// Add a ROM in a role; a second file in a role is added after the
    /// first by its number.
    pub fn add(&mut self, role: Role, bytes: Vec<u8>) {
        self.files.push((role, bytes));
    }

    fn all(&self, pick: impl Fn(Role) -> Option<u8>) -> Vec<&[u8]> {
        let mut v: Vec<(u8, &[u8])> = self
            .files
            .iter()
            .filter_map(|(r, b)| pick(*r).map(|n| (n, b.as_slice())))
            .collect();
        v.sort_by_key(|(n, _)| *n);
        v.into_iter().map(|(_, b)| b).collect()
    }

    /// Validate the set and assemble it.
    ///
    /// # Errors
    ///
    /// The set is declared encrypted, is refused for its data, lacks a ROM
    /// or has C ROMs that do not pair up.
    pub fn build(&self) -> Result<Set> {
        let p = self
            .all(|r| if let Role::P(n) = r { Some(n) } else { None })
            .concat();
        let s = self
            .all(|r| if r == Role::S { Some(1) } else { None })
            .concat();
        let m1 = self
            .all(|r| if r == Role::M1 { Some(1) } else { None })
            .concat();
        let v: Vec<Vec<u8>> = self
            .all(|r| if let Role::V(n) = r { Some(n) } else { None })
            .into_iter()
            .map(<[u8]>::to_vec)
            .collect();
        let cs = self.all(|r| if let Role::C(n) = r { Some(n) } else { None });
        let c = interleave(&cs)?;
        Set::build(Source::Loose, p, self.p_order, s, m1, v, c, &self.declared)
    }
}

/// Interleave C ROMs given in order c1, c2, c3, c4, ...: each pair gives
/// its first ROM's bytes at even and its second's at odd addresses.
///
/// # Errors
///
/// The count is odd or the ROMs of a pair differ in size.
pub fn interleave(c: &[&[u8]]) -> Result<Vec<u8>> {
    if !c.len().is_multiple_of(2) {
        return Err(Error::BadSize(format!(
            "{} C ROMs do not form pairs",
            c.len()
        )));
    }
    let mut out = Vec::new();
    for (i, pair) in c.as_chunks::<2>().0.iter().enumerate() {
        if pair[0].len() != pair[1].len() {
            return Err(Error::BadSize(format!(
                "C ROMs {} and {} differ in size ({} and {} bytes)",
                2 * i + 1,
                2 * i + 2,
                pair[0].len(),
                pair[1].len()
            )));
        }
        for (a, b) in pair[0].iter().zip(pair[1]) {
            out.push(*a);
            out.push(*b);
        }
    }
    Ok(out)
}
