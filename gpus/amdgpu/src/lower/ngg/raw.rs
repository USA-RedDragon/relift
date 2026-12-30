//! Immutable V# inputs: constructed raw descriptors or complete merged user quads.
//! The draw reconstructs the bounded window from unmodified user data.

use super::{Inst, LowerError, Res, ops, unsupported};

/// One-based USER_DATA indices and shifts for a 48-bit base and u32 byte count.
#[derive(Clone, Copy, Debug, Default, Eq, Ord, PartialEq, PartialOrd)]
pub struct RawWindow {
    pub pair: u32,
    pub base_lshift: u32,
    pub size_word: u32,
    pub size_rshift: u32,
    pub size_lshift: u32,
    pub user_quads: u32,
    pub formatted: bool,
    pub wide: [u32; 7],
    pub typed_end: [u16; 8],
    pub extra: [[u32; 5]; 7],
}

pub(super) fn direct(p: &[Inst], users: u32, constructed: &mut u32) -> Res<Option<RawWindow>> {
    let mut mask = 0u32;
    let mut formatted = None;
    let mut scratch = 0u32;
    let mut typed_end = [0; 8];
    for i in p
        .iter()
        .filter(|i| i.name().starts_with("BUFFER_LOAD_") || i.encoding().name == "ENC_MTBUF")
    {
        let Some(q) = i.field("SRSRC") else {
            return unsupported(i, "NGG missing V# register");
        };
        let mtbuf = i.encoding().name == "ENC_MTBUF";
        let typed = mtbuf || i.name().starts_with("BUFFER_LOAD_FORMAT_");
        if formatted.replace(typed).is_some_and(|old| old != typed) {
            return unsupported(i, "NGG mixed raw and formatted fetch");
        }
        if !typed && (q < 2 || (q <= 25 && 4 * (q + 1) > 8 + users)) {
            scratch |= 1 << q;
            if scratch.count_ones() > 8 {
                return unsupported(i, "NGG constructed V# window count");
            }
            continue;
        }
        if q < 2 || 4 * (q - 1) > users {
            return unsupported(i, "NGG V# outside merged user data");
        }
        let bit = 1 << (q - 2);
        let span = &mut typed_end[(q - 2) as usize];
        if mask & bit != 0 && (*span != 0) != mtbuf {
            return unsupported(i, "NGG mixed instruction and descriptor format for one V#");
        }
        if mtbuf {
            let Some(end) = ops::typed_end(i) else {
                return unsupported(i, "NGG typed format or address controls");
            };
            *span = (*span).max(end);
        }
        mask |= bit;
    }
    if mask == 0 {
        *constructed = scratch.max(1);
        return Ok(None);
    }
    if scratch != 0 {
        return Err(LowerError::Unsupported(
            "NGG mixed constructed and direct V#".into(),
        ));
    }
    let first = mask.trailing_zeros() * 4;
    Ok(Some(RawWindow {
        pair: first + 1,
        size_word: first + 3,
        user_quads: mask,
        formatted: formatted == Some(true),
        typed_end,
        ..RawWindow::default()
    }))
}

#[derive(Default)]
struct Builder {
    window: RawWindow,
    high: Option<u32>,
    stride: bool,
    zero: bool,
    bytes: bool,
    policy: bool,
}

/// Track dependencies independently of the scheduling of base, bounds and vertex defaults.
pub(super) fn descriptor(
    p: &[Inst],
    users: u32,
    reads: &mut Reads,
    defined: &mut [bool; 256],
) -> Res<(RawWindow, usize)> {
    let mut builders = std::collections::BTreeMap::new();
    let quads = reads.constructed;
    let mut ready = 0u32;
    let mut count = None;
    let user = |r| (8..8 + users).contains(&r);
    let mut written = 0u128;
    for (n, i) in p.iter().enumerate() {
        let w = i.raw[0];
        let a = w & 255;
        let b = w >> 8 & 255;
        let dst = w >> 16 & 127;
        let shift = b & 31;
        let original = |r| user(r) && written & (1 << r) == 0;
        if i.name().starts_with("BUFFER_LOAD_") || i.name() == "S_WAITCNT" {
            if i.name() != "S_WAITCNT" && ready & (1 << (i.raw[1] >> 16 & 31)) == 0 {
                return unsupported(i, "NGG load before raw V# completion");
            }
            if !reads.consume(i, defined)? {
                return unsupported(i, "NGG raw V# construction load or wait");
            }
            continue;
        }
        if matches!(
            i.name(),
            "V_MOV_B32" | "V_LSHLREV_B32" | "V_AND_B32" | "V_ADD_NC_U32"
        ) {
            if reads.vector_pending((w >> 17 & 255) as usize)
                || (i.name() != "V_MOV_B32" && reads.vector_pending((w >> 9 & 255) as usize))
            {
                return unsupported(i, "NGG missing memory wait during raw V# construction");
            }
            super::vector(i, defined, true)?;
            continue;
        }
        if i.name() == "S_LSHR_B32" && quads & (1 << (dst / 4)) == 0 {
            if dst >= 104
                || !dst.is_multiple_of(2)
                || user(dst)
                || !original(a)
                || !(130..=159).contains(&b)
                || count.is_some()
            {
                return unsupported(i, "NGG raw V# temporary count source or shift");
            }
            count = Some((dst, a - 7, shift, false));
            continue;
        }
        if let Some((reg, _, _, zero)) = &mut count
            && dst / 2 == *reg / 2
        {
            if w == (0xbe810380 | *reg << 16) && !*zero {
                *zero = true;
                continue;
            }
            return unsupported(i, "NGG raw V# temporary count clobber");
        }
        let target = if i.name() == "S_AND_B32" && matches!(dst, 106 | 107) {
            if builders
                .values()
                .any(|v: &Builder| !v.stride && v.high == Some(dst))
            {
                return unsupported(i, "NGG raw V# high word clobber");
            }
            if a == 255 { b } else { a }
        } else {
            dst
        };
        let quad = target / 4;
        if quad > 25 || (quads & !ready) & (1 << quad) == 0 {
            return unsupported(i, "NGG raw V# provenance, stride or bounds policy");
        }
        let base = quad * 4;
        let Builder {
            window,
            high,
            stride,
            zero,
            bytes,
            policy,
        } = builders.entry(quad).or_default();
        match i.name() {
            "S_LSHL_B64"
                if dst == base
                    && window.pair == 0
                    && original(a)
                    && original(a + 1)
                    && a.is_multiple_of(2)
                    && (130..=144).contains(&b) =>
            {
                window.pair = a - 7;
                window.base_lshift = shift;
            }
            "S_LSHR_B32"
                if dst == base + 2
                    && original(a)
                    && (130..=159).contains(&b)
                    && window.size_word == 0 =>
            {
                window.size_word = a - 7;
                window.size_rshift = shift;
            }
            "S_MOV_B32" if w == (0xbe830380 | base << 16) && !*policy => *zero = true,
            "S_LSHL_B64" if dst == base + 2 && a != dst => {
                let Some((reg, word, right, true)) = count.take() else {
                    return unsupported(i, "NGG raw V# unproved temporary count pair");
                };
                if reg != a
                    || !(130..=159).contains(&b)
                    || shift > right
                    || window.size_word != 0
                    || *policy
                {
                    return unsupported(i, "NGG raw V# temporary count source or shift");
                }
                window.size_word = word;
                window.size_rshift = right;
                window.size_lshift = shift;
                *bytes = true;
            }
            "S_LSHL_B32" | "S_LSHL_B64"
                if a == base + 2
                    && dst == base + 2
                    && (130..=159).contains(&b)
                    && shift <= window.size_rshift
                    && !*bytes
                    && (i.name() == "S_LSHL_B32" || (*zero && !*policy)) =>
            {
                window.size_lshift = shift;
                *bytes = true;
            }
            "S_AND_B32"
                if window.pair != 0
                    && high.is_none()
                    && (dst == base + 1 || matches!(dst, 106 | 107))
                    && ((a, b) == (base + 1, 255) || (a, b) == (255, base + 1))
                    && i.raw[1] == 65535 =>
            {
                *high = Some(dst)
            }
            "S_OR_B32"
                if !*stride
                    && dst == base + 1
                    && Some(a) == *high
                    && b == 255
                    && i.raw[1] == 65536 =>
            {
                *stride = true
            }
            "S_MOV_B32"
                if w == (0xbe8303ff | base << 16) && i.raw[1] & 0xfff80000 == 0x30000000 =>
            {
                *policy = true
            }
            _ => return unsupported(i, "NGG raw V# provenance, stride or bounds policy"),
        }
        written |= if i.name() == "S_LSHL_B64" { 3 } else { 1 } << dst;
        if *bytes && *policy && *stride {
            ready |= 1 << quad;
            if ready == quads {
                if count.is_some() {
                    return unsupported(i, "NGG raw V# unused temporary count");
                }
                let mut windows = builders.into_values().map(|v| v.window);
                let mut first = windows.next().expect("completed descriptor");
                for (slot, w) in first.extra.iter_mut().zip(windows) {
                    *slot = [
                        w.pair,
                        w.base_lshift,
                        w.size_word,
                        w.size_rshift,
                        w.size_lshift,
                    ];
                }
                return Ok((first, n + 1));
            }
        }
    }
    Err(LowerError::Unsupported(
        "NGG incomplete raw descriptor".into(),
    ))
}

#[derive(Clone, Default)]
pub(super) struct Reads {
    pub window: Option<RawWindow>,
    pub constructed: u32,
    pub formatted_users: u32,
    scalar: Option<u32>,
    uniform: [bool; 2],
    temps: u128,
    pending: u128,
    unordered: bool,
    outstanding: Vec<std::ops::Range<usize>>,
    vector: bool,
}

impl Reads {
    fn known(&self, reg: u32) -> bool {
        matches!(reg, 106 | 107) && self.uniform[(reg - 106) as usize]
    }
    pub(super) fn vector_pending(&self, reg: usize) -> bool {
        self.outstanding.iter().any(|range| range.contains(&reg))
    }

    pub(super) fn join_pending(&mut self, other: &Self) {
        self.pending |= other.pending;
        self.unordered |= other.unordered || self.outstanding != other.outstanding;
        for dst in &other.outstanding {
            if !self.outstanding.contains(dst) {
                self.outstanding.push(dst.clone());
            }
        }
    }

    pub(super) fn scalar_pending(&self, reg: u8) -> bool {
        self.pending & (1 << reg) != 0
    }

    pub(super) fn push_scalar(&mut self, dst: std::ops::Range<u8>) {
        for reg in dst {
            self.pending |= 1 << reg;
        }
    }

    pub fn ready(&self) -> bool {
        self.vector && self.pending == 0 && self.outstanding.is_empty()
    }

    pub fn wait_packed(&mut self, i: &Inst) -> Res<()> {
        let Some(vm) = crate::cfg::vmem_wait_count(i) else {
            return unsupported(i, "NGG packed wait reserved bit");
        };
        if vm == 0 || !self.unordered {
            let complete = self.outstanding.len().saturating_sub(vm);
            self.outstanding.drain(..complete);
            self.unordered = false;
        }
        if i.raw[0] & 0x3f00 == 0 {
            self.pending = 0;
        }
        Ok(())
    }

    pub fn push_vector(&mut self, dst: std::ops::Range<usize>) {
        self.outstanding.push(dst);
        self.vector = true;
    }

    pub fn check_export(&self, i: &Inst) -> Res<()> {
        for (c, reg) in i.raw[1].to_le_bytes().into_iter().enumerate() {
            if i.raw[0] & (1 << c) != 0 && self.vector_pending(usize::from(reg)) {
                return unsupported(i, "NGG missing memory wait for export source");
            }
        }
        Ok(())
    }
    /// SCC comes only from uniform, awaited scalar reads. The skipped
    /// path retains its defaults, so no new definitions escape the arm.
    pub fn guarded(&mut self, p: &[Inst], defined: &[bool; 256]) -> Res<usize> {
        let cmp = &p[0];
        let Some(branch) = p.get(1) else {
            return unsupported(cmp, "NGG missing branch");
        };
        if self.pending != 0
            || !self.known(cmp.raw[0] >> 8 & 255)
            || !(128..=208).contains(&(cmp.raw[0] & 255))
            || branch.name() != "S_CBRANCH_SCC1"
        {
            return unsupported(cmp, "NGG uniform branch predicate");
        }
        let mut left = i32::from(branch.raw[0] as u16 as i16);
        let mut local = *defined;
        let before = self.uniform;
        for (n, i) in p.iter().enumerate().skip(2) {
            left -= i.words() as i32;
            if left < 0
                || !(ops::integer(i.name())
                    || matches!(
                        i.name(),
                        "S_AND_B32"
                            | "S_LSHR_B32"
                            | "V_MUL_LO_U32"
                            | "BUFFER_LOAD_DWORDX2"
                            | "BUFFER_LOAD_DWORDX3"
                            | "BUFFER_LOAD_DWORDX4"
                    ))
                || !self.consume(i, &mut local)?
            {
                return unsupported(i, "NGG conditional fetch arm");
            }
            if i.name().starts_with("BUFFER_") {
                if left != 0 {
                    return unsupported(i, "NGG conditional fetch target");
                }
                self.uniform = before;
                return Ok(n + 1);
            }
        }
        unsupported(branch, "NGG missing conditional fetch")
    }
    fn source(&self, i: &Inst, src: u32, defined: &[bool; 256]) -> Res<()> {
        match src {
            128..=208 | 240..=248 => Ok(()),
            255 if i.field("LITERAL").is_some() => Ok(()),
            256..=511 => {
                let reg = (src - 256) as usize;
                if !defined[reg] || self.vector_pending(reg) {
                    return unsupported(i, "NGG undefined or pending VGPR");
                }
                Ok(())
            }
            0..=107
                if !self.scalar_pending(src as u8)
                    && (self.known(src)
                        || self.scalar == Some(src)
                        || self.temps & (1 << src) != 0
                        || (8..8 + self.formatted_users).contains(&src)) =>
            {
                Ok(())
            }
            _ => unsupported(i, "NGG unproved scalar or special source"),
        }
    }

    pub(super) fn alu(&mut self, i: &Inst, defined: &mut [bool; 256]) -> Res<()> {
        if !ops::plain(i) {
            return unsupported(i, "NGG arithmetic controls unproved");
        }
        for op in i.op().operands.iter().filter(|o| o.input) {
            let Some(field) = op.field else {
                return unsupported(i, "NGG implicit input");
            };
            let Some(src) = i.field(field) else {
                return unsupported(i, "NGG missing input");
            };
            match field {
                "SIMM16" | "LITERAL" => (),
                "VSRC1" => self.source(i, 256 + src, defined)?,
                "SRC0" | "SRC1" | "SRC2" | "SSRC0" | "SSRC1" => {
                    self.source(i, src, defined)?;
                    if op.bits == 64 && src < 128 {
                        if src > 104 || !src.is_multiple_of(2) {
                            return unsupported(i, "NGG scalar pair");
                        }
                        self.source(i, src + 1, defined)?;
                    }
                }
                _ => return unsupported(i, "NGG arithmetic operand"),
            }
        }
        if let Some((width, _)) = ops::scalar(i.name()) {
            let dst = i.field("SDST").unwrap_or(128) as usize;
            if dst + width > 106
                || !dst.is_multiple_of(width)
                || (self.window.is_some() && dst < 40)
                || (dst..dst + width).any(|s| self.scalar_pending(s as u8))
            {
                return unsupported(i, "NGG live or pending SGPR destination");
            }
            if i.name() == "S_MULK_I32" {
                self.source(i, dst as u32, defined)?;
            }
            self.temps |= ((1u128 << width) - 1) << dst;
        } else {
            let dst = i.field("VDST").unwrap_or(256) as usize;
            if dst >= 256
                || dst == 8
                || self.vector_pending(dst)
                || (ops::partial(i.name()) && !defined[dst])
            {
                return unsupported(i, "NGG live input or pending destination");
            }
            defined[dst] = true;
        }
        Ok(())
    }

    pub fn consume(&mut self, i: &Inst, defined: &mut [bool; 256]) -> Res<bool> {
        let word = i.raw[0];
        let direct = self.window.map_or(0, |w| w.user_quads);
        let scalar_fetch = i.name() == "S_BUFFER_LOAD_DWORD"
            && matches!(word >> 6 & 127, 106 | 107)
            && self.constructed & (1 << (word >> 1 & 31)) != 0;
        let scalar_alu =
            matches!(i.name(), "S_AND_B32" | "S_LSHR_B32") && matches!(word >> 16 & 127, 106 | 107);
        if (direct != 0 || (self.constructed != 1 && !scalar_fetch && !scalar_alu))
            && i.name().starts_with("S_")
            && !matches!(i.name(), "S_WAITCNT" | "S_NOP" | "S_INST_PREFETCH")
        {
            return unsupported(i, "NGG direct V# requires immutable user data");
        }
        let free = |r: usize| !self.outstanding.iter().any(|range| range.contains(&r));
        match i.name() {
            "S_MOV_B32" if word == 0xbe8303ff && i.raw[1] & 0xfff80000 == 0x30000000 => (),
            "V_MOV_B32"
                if matches!(word&511,128..=208|240..=248) && free((word >> 17 & 255) as usize) =>
            {
                super::vector(i, defined, true)?
            }
            "S_BUFFER_LOAD_DWORD"
                if word & !0x1ffe == 0xf4200000
                    && self.constructed & (1 << (word >> 1 & 31)) != 0
                    && i.raw[1] & 0xfff00003 == 0xfa000000 =>
            {
                let dst = (word >> 6) & 127;
                if !(4..=107).contains(&dst) || self.pending != 0 {
                    return unsupported(i, "NGG scalar load destination");
                }
                self.scalar = Some(dst);
                if dst >= 106 {
                    self.uniform[(dst - 106) as usize] = true;
                }
                self.pending = 1 << dst;
            }
            _ if ops::typed_end(i).is_some() => {
                let q = i.field("SRSRC").unwrap_or(0);
                let src = (i.raw[1] & 255) as usize;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                let end = dst + i.op().opcode as usize + 1;
                if q < 2
                    || direct & (1 << (q - 2)) == 0
                    || end > 256
                    || !defined[src]
                    || !free(src)
                    || !(dst..end).all(free)
                {
                    return unsupported(i, "NGG typed descriptor, address or destination");
                }
                defined[dst..end].fill(true);
                self.push_vector(dst..end);
            }
            "BUFFER_LOAD_FORMAT_XY" | "BUFFER_LOAD_FORMAT_XYZ" | "BUFFER_LOAD_FORMAT_XYZW" => {
                let (src, dst) = super::formatted::indexed(i, direct)?;
                if !defined[src] || !free(src) || !dst.clone().all(free) {
                    return unsupported(i, "NGG formatted address or destination");
                }
                defined[dst.clone()].fill(true);
                self.outstanding.push(dst);
                self.vector = true;
            }
            "BUFFER_LOAD_DWORDX2" | "BUFFER_LOAD_DWORDX3" | "BUFFER_LOAD_DWORDX4"
                if word & 0xfc03ffff == 0xe0001000 && i.raw[1] >> 21 == 0x400 =>
            {
                let q = i.raw[1] >> 16 & 31;
                if (direct == 0 && self.constructed & (1 << q) == 0)
                    || (direct != 0 && (q < 2 || direct & (1 << (q - 2)) == 0))
                {
                    return unsupported(i, "NGG mixed constructed and direct V#");
                }
                let src = (i.raw[1] & 255) as usize;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                let count = match i.name() {
                    "BUFFER_LOAD_DWORDX2" => 2,
                    "BUFFER_LOAD_DWORDX3" => 3,
                    _ => 4,
                };
                if !defined[src] || dst + count > 256 || !free(src) || !(dst..dst + count).all(free)
                {
                    return unsupported(i, "NGG vector address or destination");
                }
                defined[dst..dst + count].fill(true);
                self.outstanding.push(dst..dst + count);
                self.vector = true;
            }
            "S_WAITCNT" if matches!(word, 0xbf8c0070 | 0xbf8cc07f | 0xbf8c3f70) => {
                if word != 0xbf8c3f70 {
                    self.pending = 0;
                }
                if word != 0xbf8cc07f {
                    self.outstanding.clear();
                }
            }
            "S_AND_B32" | "S_LSHR_B32"
                if self.pending == 0
                    && self.known(word & 255)
                    && (128..=208).contains(&(word >> 8 & 255))
                    && matches!(word >> 16 & 127, 106 | 107) =>
            {
                self.uniform[((word >> 16 & 127) - 106) as usize] = true;
            }
            name if ops::integer(name) || name == "V_MOV_B32" => self.alu(i, defined)?,
            "V_MUL_LO_U32"
                if self.pending == 0
                    && word & 0xffffff00 == 0xd5690000
                    && matches!(i.raw[1] & 0xfffe0000, 0x02020000 | 0x00020000)
                    && free((i.raw[1] >> 9 & 255) as usize)
                    && free((word & 255) as usize)
                    && self.known(i.raw[1] & 511)
                    && defined[(i.raw[1] >> 9 & 255) as usize]
                    && word & 255 != 8 =>
            {
                defined[(word & 255) as usize] = true;
            }
            _ if !self.outstanding.is_empty()
                || (self.pending != 0 && !i.name().starts_with("V_")) =>
            {
                return unsupported(i, "NGG missing memory wait");
            }
            _ => return Ok(false),
        }
        Ok(true)
    }
}
