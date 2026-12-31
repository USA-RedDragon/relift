//! Paired byte loads that install an indirect transfer vector.

/// A word table and the RAM vector receiving the selected word.
#[derive(Clone, Copy, Debug)]
pub struct Table {
    /// The address of the low byte of the installed vector.
    pub slot: u16,
    low: u16,
    mask: u8,
}

fn store(bytes: &[u8]) -> Option<u16> {
    match *bytes {
        [0x85, zp] => Some(zp.into()),
        [0x8d, lo, hi] => Some(u16::from_le_bytes([lo, hi])),
        _ => None,
    }
}

/// Follow one uninterrupted definition pair to its exact JMP. The path
/// enters direct callees instead of assuming a return preserves memory.
/// A return, an unknown effect, or an alias ends the proof. Only stack
/// pushes and direct zero-page writes disjoint from the pair are allowed.
pub fn callback<'a>(pc: u16, at: impl Fn(u16) -> Option<&'a [u8]>) -> Option<(u16, u16, u16)> {
    let [0xa9, lo] = *at(pc)? else {
        return None;
    };
    let first = at(pc.wrapping_add(2))?;
    let slot = store(first)?;
    if slot >= 0xff {
        return None;
    }
    let pc = pc.wrapping_add(2 + first.len() as u16);
    let [0xa9, hi] = *at(pc)? else {
        return None;
    };
    let last = at(pc.wrapping_add(2))?;
    if store(last)? != slot.checked_add(1)? {
        return None;
    }
    let mut pc = pc.wrapping_add(2 + last.len() as u16);
    for _ in 0..64 {
        let ins = at(pc)?;
        match *ins {
            [0x6c, l, h] if u16::from_le_bytes([l, h]) == slot => {
                return Some((slot, u16::from_le_bytes([lo, hi]), pc));
            }
            [0x20 | 0x4c, l, h] => pc = u16::from_le_bytes([l, h]),
            [0x80, rel] => pc = pc.wrapping_add(2).wrapping_add_signed(rel as i8 as i16),
            [0x64 | 0x84..=0x86, z] if !(slot..=slot + 1).contains(&u16::from(z)) => {
                pc = pc.wrapping_add(2)
            }
            [
                0x08 | 0x18 | 0x38 | 0x48 | 0x5a | 0x68 | 0x7a | 0x8a | 0x98 | 0xa8 | 0xaa | 0xda
                | 0xea | 0xfa | 0x1a | 0x3a,
            ] => pc = pc.wrapping_add(1),
            [
                0x10
                | 0x30
                | 0x50
                | 0x70
                | 0x90
                | 0xb0
                | 0xd0
                | 0xf0
                | 0x65
                | 0x69
                | 0xa0
                | 0xa2
                | 0xa4..=0xa6
                | 0xa9
                | 0xb2,
                _,
            ] => pc = pc.wrapping_add(2),
            _ => return None,
        }
    }
    None
}

fn jsr(b: &[u8]) -> Option<u16> {
    let [0x20, lo, hi] = *b else { return None };
    Some(u16::from_le_bytes([lo, hi]))
}

impl Table {
    /// Recognize a doubled A index added to a base passed in X:Y. The
    /// helper returns X:Y and a zero-page pair. Its caller either jumps
    /// through that pair or copies the result into a callback vector.
    pub fn helper<'a>(
        pc: u16,
        at: impl Fn(u16) -> Option<&'a [u8]>,
        read: impl Fn(u16) -> Option<u8>,
    ) -> Option<Self> {
        let [0xa2, high] = *at(pc)? else { return None };
        let [0xa0, low] = *at(pc.wrapping_add(2))? else {
            return None;
        };
        let call = jsr(at(pc.wrapping_add(4))?)?;
        let wrapper = jsr(at(call)?);
        let mut pos = wrapper.unwrap_or(call);
        let carry = pos.wrapping_add(5);
        let mut take = || {
            let ins = if pos == carry && read(pos) == Some(0xe8) {
                &[0xe8][..]
            } else {
                at(pos)?
            };
            pos = pos.wrapping_add(ins.len() as u16);
            Some(ins)
        };
        if take()? != [0x0a] {
            return None;
        }
        let [0x85, z] = *take()? else { return None };
        let h = z.checked_add(1)?;
        for expected in [
            &[0x90, 1][..],
            &[0xe8],
            &[0x98],
            &[0x18],
            &[0x65, z],
            &[0x85, z],
            &[0x8a],
            &[0x69, 0],
            &[0x85, h],
            &[0xa0, 1],
            &[0xb1, z],
            &[0xaa],
            &[0xb2, z],
            &[0xa8],
            &[0x85, z],
            &[0x86, h],
            &[0x60],
        ] {
            if take()? != expected {
                return None;
            }
        }
        let slot = if wrapper.is_some() {
            let end = call.wrapping_add(3);
            if at(end)? != [0x6c, z, 0] {
                return None;
            }
            u16::from(z)
        } else {
            let [0x8e, a, b] = *at(pc.wrapping_add(7))? else {
                return None;
            };
            let [0x8c, c, d] = *at(pc.wrapping_add(10))? else {
                return None;
            };
            let slot = u16::from_le_bytes([c, d]);
            if slot.checked_add(1)? != u16::from_le_bytes([a, b]) {
                return None;
            }
            slot
        };
        let low = u16::from_le_bytes([low, high]);
        let mask = match at(pc.wrapping_sub(2)) {
            Some([0x29, m]) => *m,
            _ => u8::MAX,
        };
        Some(Self { slot, low, mask })
    }

    /// Require a bounded index or a code boundary at the first entry.
    /// Reject the whole vector when any selected destination fails to decode.
    pub fn targets(
        &self,
        read: impl Fn(u16) -> Option<u8>,
        code: impl Fn(u16) -> bool,
    ) -> Option<Vec<u16>> {
        let word = |addr: u16| {
            Some(u16::from_le_bytes([
                read(addr)?,
                read(addr.checked_add(1)?)?,
            ]))
        };
        let first = word(self.low)?;
        let bound = 2 * (u16::from(self.mask) + 1);
        let extent = match first.checked_sub(self.low) {
            Some(n) if n > 0 && n % 2 == 0 && n <= bound => n,
            _ => bound,
        };
        let mut targets = Vec::new();
        for i in 0..extent / 2 {
            if i as u8 & !self.mask != 0 {
                continue;
            }
            let t = word(self.low.checked_add(i * 2)?)?;
            if !code(t) || (self.low..self.low.checked_add(extent)?).contains(&t) {
                return None;
            }
            targets.push(t);
        }
        Some(targets)
    }
}
