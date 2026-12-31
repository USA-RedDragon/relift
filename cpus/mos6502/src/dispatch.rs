//! Paired byte loads that install an indirect transfer vector.

/// A word table and the RAM vector receiving the selected word.
#[derive(Clone, Copy, Debug)]
pub struct Table {
    /// The address of the low byte of the installed vector.
    pub slot: u16,
    low: u16,
    mask: u8,
    last: u8,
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
    let jump = consume(pc.wrapping_add(2 + last.len() as u16), slot, at, |_| false)?;
    Some((slot, u16::from_le_bytes([lo, hi]), jump))
}

fn consume<'a>(
    mut pc: u16,
    slot: u16,
    at: impl Fn(u16) -> Option<&'a [u8]>,
    ram: impl Fn(u16) -> bool,
) -> Option<u16> {
    if (0xff..=0x1ff).contains(&slot) {
        return None;
    }
    for _ in 0..128 {
        let ins = at(pc)?;
        match *ins {
            [0x6c, l, h] if u16::from_le_bytes([l, h]) == slot => {
                return Some(pc);
            }
            [0x20 | 0x4c, l, h] => pc = u16::from_le_bytes([l, h]),
            [0x80, rel] => pc = pc.wrapping_add(2).wrapping_add_signed(rel as i8 as i16),
            [0x9c, l, h]
                if !(slot..=slot + 1).contains(&u16::from_le_bytes([l, h]))
                    && ram(u16::from_le_bytes([l, h])) =>
            {
                pc = pc.wrapping_add(3)
            }
            [0xbd | 0xbc | 0xb9 | 0x7d, _, _] => pc = pc.wrapping_add(3),
            [0x06 | 0x26 | 0xe6 | 0x64 | 0x84..=0x86, z]
                if !(slot..=slot + 1).contains(&u16::from(z)) =>
            {
                pc = pc.wrapping_add(2)
            }
            [
                0x0a | 0x4a | 0x88 | 0xc8 | 0x08 | 0x18 | 0x38 | 0x48 | 0x5a | 0x68 | 0x7a | 0x8a
                | 0x98 | 0xa8 | 0xaa | 0xda | 0xea | 0xfa | 0x1a | 0x3a,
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
                | 0x49
                | 0x29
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
        ram: impl Fn(u16) -> bool,
    ) -> Option<(Self, Option<u16>)> {
        let (pc, selector) = match *at(pc)? {
            [0xa9, value] => {
                let [0x20 | 0x4c, lo, hi] = *at(pc.checked_add(2)?)? else {
                    return None;
                };
                let mut entry = u16::from_le_bytes([lo, hi]);
                for _ in 0..3 {
                    match *at(entry)? {
                        [0x48] => entry = entry.checked_add(1)?,
                        [0x8c | 0x8e, l, h] if ram(u16::from_le_bytes([l, h])) => {
                            entry = entry.checked_add(3)?
                        }
                        _ => break,
                    }
                }
                (entry, Some(value))
            }
            _ => (pc, None),
        };
        let [0xa2, high] = *at(pc)? else { return None };
        let [0xa0, low] = *at(pc.wrapping_add(2))? else {
            return None;
        };
        let next = pc.checked_add(4)?;
        let reload = matches!(at(next)?, [0xad, _, _]);
        let call = jsr(at(if reload { next.checked_add(3)? } else { next })?)?;
        let wrapper = jsr(at(call)?);
        if reload && (selector.is_some() || wrapper.is_none()) {
            return None;
        }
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
        if let Some(index) = selector {
            return Some((
                Self {
                    slot,
                    low: low.checked_add(u16::from(index) * 2)?,
                    mask: 0,
                    last: 0,
                },
                None,
            ));
        }
        let mask = match at(pc.wrapping_sub(2)) {
            Some([0x29, m]) if !reload => *m,
            _ => u8::MAX,
        };
        Some((
            Self {
                slot,
                low,
                mask,
                last: mask,
            },
            reload.then_some(call.wrapping_add(3)),
        ))
    }

    fn parallel_last<'a>(
        pc: u16,
        low: u16,
        at: impl Fn(u16) -> Option<&'a [u8]>,
        boundary: impl Fn(u16) -> bool,
    ) -> Option<u8> {
        (10..=128)
            .filter_map(|back| pc.checked_sub(back))
            .find_map(|base| {
                if at(base)? != [0x0a] || at(base + 1)? != [0x48] || at(base + 2)? != [0xa8] {
                    return None;
                }
                let [0xb9, l, h] = *at(base + 3)? else {
                    return None;
                };
                let [0xbe, x, y] = *at(base + 6)? else {
                    return None;
                };
                let end = u16::from_le_bytes([l, h]);
                let size = end.checked_sub(low)?;
                if !boundary(end)
                    || end.checked_add(1)? != u16::from_le_bytes([x, y])
                    || size % 2 != 0
                    || !(2..=256).contains(&size)
                {
                    return None;
                }
                let mut next = base + 9;
                while next < pc - 1 {
                    let ins = at(next)?;
                    next = next.checked_add(ins.len() as u16)?;
                    match *ins {
                        [0x20 | 0xad | 0xae | 0xbd | 0xcd | 0xdd, _, _]
                        | [0xa5 | 0xa6 | 0xc9, _] => (),
                        [0x90 | 0xb0 | 0xd0 | 0xf0, delta]
                            if next.checked_add_signed(i16::from(delta as i8)) == Some(pc - 1) =>
                        {
                            next = pc - 1
                        }
                        _ => return None,
                    }
                }
                (next == pc - 1).then_some((size / 2 - 1) as u8)
            })
    }

    /// Follow a doubled index used by two adjacent ROM loads. Accept
    /// only the consuming transfer, not another user of the same slot.
    pub fn indexed<'a>(
        pc: u16,
        at: impl Fn(u16) -> Option<&'a [u8]>,
        ram: impl Fn(u16) -> bool,
        boundary: impl Fn(u16) -> bool,
    ) -> Option<(Self, u16)> {
        let [op @ (0xbd | 0xb9), l, h] = *at(pc)? else {
            return None;
        };
        let low = u16::from_le_bytes([l, h]);
        let (transfer, inc) = if op == 0xbd {
            (0xaa, 0xe8)
        } else {
            (0xa8, 0xc8)
        };
        let opcode = matches!(at(pc.checked_sub(4)?), Some([0xa9, 0x4c]))
            && matches!(at(pc.checked_sub(2)?), Some([0x85, _]));
        let index = if opcode { pc.checked_sub(4)? } else { pc };
        let previous = at(index.checked_sub(1)?)?;
        let parallel = if previous == [0x7a] && op == 0xb9 && !opcode {
            Some(Self::parallel_last(pc, low, &at, boundary)?)
        } else if previous == [transfer] && at(index.checked_sub(2)?)? == [0x0a] {
            None
        } else {
            return None;
        };
        let mask = match at(index.checked_sub(4)?) {
            _ if parallel.is_some() => 127,
            Some([0x29, m]) => m & 127,
            _ => 127,
        };
        let mut compare_end = index.checked_sub(2)?;
        if matches!(at(compare_end.checked_sub(2)?), Some([0x64, _])) {
            compare_end = compare_end.checked_sub(2)?;
        }
        let last = match (
            compare_end.checked_sub(4).and_then(&at),
            compare_end.checked_sub(2).and_then(&at),
        ) {
            (Some([0xc9, n]), Some([0xb0, offset])) if *n > 0 && (*offset as i8) < -4 => {
                mask.min(n - 1)
            }
            _ => mask,
        };
        let first = at(pc.checked_add(3)?)?;
        let slot = store(first)?;
        if !ram(slot) || !ram(slot.checked_add(1)?) {
            return None;
        }
        let mut pos = pc.checked_add(3 + first.len() as u16)?;
        let advance = at(pos)? == [inc];
        pos = pos.checked_add(u16::from(advance))?;
        let [next, x, y] = *at(pos)? else { return None };
        if next != op
            || u16::from_le_bytes([x, y]).checked_add(u16::from(advance))? != low.checked_add(1)?
        {
            return None;
        }
        let second = at(pos.checked_add(3)?)?;
        if store(second)? != slot.checked_add(1)? {
            return None;
        }
        pos = pos.checked_add(3 + second.len() as u16)?;
        let jump = if opcode {
            let installed = store(at(pc.checked_sub(2)?)?)?;
            if installed.checked_add(1)? != slot || jsr(at(pos)?)? != installed {
                return None;
            }
            pos
        } else {
            consume(pos, slot, at, ram)?
        };
        Some((
            Self {
                slot,
                low,
                mask,
                last: parallel.unwrap_or(last),
            },
            jump,
        ))
    }

    /// Check whether this indexed load belongs to a flag-gated inline table.
    /// A zero flag returns. A nonzero flag reloads the same selector and
    /// doubles it. The gap between the arrays gives the number of selectors.
    pub fn flagged<'a>(&self, pc: u16, at: impl Fn(u16) -> Option<&'a [u8]>) -> Option<Flagged> {
        let start = pc.checked_sub(12)?;
        let [0xa6, selector] = *at(start)? else {
            return None;
        };
        let [0xbd, l, h] = *at(start + 2)? else {
            return None;
        };
        let flags = u16::from_le_bytes([l, h]);
        let count = self.low.checked_sub(flags)?;
        let end = self.low.checked_add(count.checked_mul(2)?)?;
        if !(1..=128).contains(&count)
            || pc.checked_add(13)? != flags
            || at(start + 5)? != [0xd0, 1]
            || at(start + 7)? != [0x60]
            || at(start + 8)? != [0xa5, selector]
            || at(start + 10)? != [0x0a]
            || at(start + 11)? != [0xaa]
            || !matches!(at(pc)?, [0xbd, _, _])
            || !matches!(at(pc + 3)?, [0x85, _])
            || !matches!(at(pc + 5)?, [0xbd, _, _])
            || !matches!(at(pc + 8)?, [0x85, _])
            || !matches!(at(pc + 10)?, [0x6c, _, _])
        {
            return None;
        }
        Some(Flagged {
            start,
            flags,
            words: self.low,
            end,
        })
    }

    /// A zero selector branches to the return directly after the words.
    /// The last vector names that return and the first names its successor.
    /// Both endpoints must agree with the branch before adding any roots.
    pub fn return_targets<'a>(
        &self,
        pc: u16,
        jump: u16,
        at: impl Fn(u16) -> Option<&'a [u8]>,
        read: impl Fn(u16) -> Option<u8>,
        code: impl Fn(u16) -> bool,
        boundary: impl Fn(u16) -> bool,
    ) -> Option<Vec<u16>> {
        let [0xf0, offset] = *at(pc.checked_sub(4)?)? else {
            return None;
        };
        let end = (pc - 2).checked_add_signed(i16::from(offset as i8))?;
        if self.last != 127
            || at(pc - 2)? != [0x0a]
            || !matches!(at(pc - 1)?, [0xaa | 0xa8])
            || jump.checked_add(3)? != self.low
            || !matches!(at(jump)?, [0x6c, _, _])
            || at(end)? != [0x60]
        {
            return None;
        }
        let targets = inline_words(
            self.low,
            end,
            read,
            boundary,
            |_| Some(true),
            |p| p >= end && code(p),
        )?;
        (targets.first() == Some(&end.checked_add(1)?) && targets.last() == Some(&end))
            .then_some(targets)
    }

    /// An already reached return separates a run of possible stubs from the
    /// vector. This form uses the indexed load base, not the first pointer.
    fn stub_region<'a>(&self, jump: u16, at: impl Fn(u16) -> Option<&'a [u8]>) -> bool {
        matches!(at(jump), Some([0x6c, _, _]))
            && matches!(self.low.checked_sub(jump), Some(6..=772))
            && at(self.low - 1) == Some(&[0x60][..])
    }

    /// Tile the gap up to the reached RTS before looking at any table word.
    /// Each stub is an optional direct call followed by an unconditional
    /// transfer. The first reached start or direct callee above the array
    /// must agree with its size, and the words must permute the stub starts.
    pub fn stub_targets<'a>(
        &self,
        jump: u16,
        at: impl Fn(u16) -> Option<&'a [u8]>,
        read: impl Fn(u16) -> Option<u8>,
        code: impl Fn(u16) -> bool,
        boundary: impl Fn(u16) -> bool,
    ) -> Option<Vec<u16>> {
        if self.last != 127 || !self.stub_region(jump, &at) {
            return None;
        }
        let first = jump + 3;
        let stop = self.low - 1;
        let word = |p: u16| Some(u16::from_le_bytes([read(p)?, read(p.checked_add(1)?)?]));
        let mut pc = first;
        let mut starts = Vec::new();
        let mut calls = Vec::new();
        let mut exits = Vec::new();
        while pc < stop {
            if starts.len() == 128 {
                return None;
            }
            starts.push(pc);
            if read(pc)? == 0x20 {
                calls.push(word(pc + 1)?);
                pc = pc.checked_add(3)?;
            }
            let (size, dest) = match read(pc)? {
                0x4c => (3, word(pc.checked_add(1)?)?),
                0x80 => (
                    2,
                    pc.checked_add(2)?
                        .checked_add_signed(i16::from(read(pc + 1)? as i8))?,
                ),
                _ => return None,
            };
            exits.push(dest);
            pc = pc.checked_add(size)?;
        }
        if pc != stop {
            return None;
        }
        let end = self.low.checked_add(2 * starts.len() as u16)?;
        if (self.low..end).any(|p| at(p).is_some())
            || (at(end).is_none() && !calls.contains(&end))
            || calls.iter().chain(&exits).any(|&p| {
                (self.low..end).contains(&p)
                    || ((first..stop).contains(&p) && starts.binary_search(&p).is_err())
                    || !code(p)
            })
        {
            return None;
        }
        let mut targets = inline_words(self.low, end, read, boundary, |_| Some(true), code)?;
        targets.sort_unstable();
        (targets == starts).then_some(targets)
    }

    /// Require a bounded index or a code boundary at the first entry.
    /// Reject the whole vector when any selected destination fails to decode.
    pub fn targets(
        &self,
        read: impl Fn(u16) -> Option<u8>,
        code: impl Fn(u16) -> bool,
        boundary: impl Fn(u16) -> bool,
    ) -> Option<Vec<u16>> {
        let word = |addr: u16| {
            Some(u16::from_le_bytes([
                read(addr)?,
                read(addr.checked_add(1)?)?,
            ]))
        };
        let first = word(self.low)?;
        let bound = 2 * (u16::from(self.last) + 1);
        let extent = match first.checked_sub(self.low) {
            Some(n) if n > 0 && n % 2 == 0 && n <= bound => n,
            _ => bound,
        };
        let mut targets = Vec::new();
        for i in 0..extent / 2 {
            if i as u8 & !self.mask != 0 {
                continue;
            }
            let address = self.low.checked_add(i * 2)?;
            if i != 0 && boundary(address) {
                break;
            }
            let t = word(address)?;
            if !code(t) || (self.low..=address).contains(&t) {
                return None;
            }
            targets.push(t);
        }
        let bytes = targets.len() as u16 * 2;
        if targets
            .iter()
            .any(|t| (self.low..self.low.saturating_add(bytes)).contains(t))
        {
            return None;
        }
        Some(targets)
    }
}

/// Adjacent flag and word arrays immediately following an indirect jump.
#[derive(Clone, Copy, Debug)]
pub struct Flagged {
    start: u16,
    flags: u16,
    words: u16,
    end: u16,
}

impl Flagged {
    /// Each edge must be the only incoming edge at its destination.
    pub fn edges(&self) -> impl Iterator<Item = (u16, u16)> {
        let mut prev = self.start;
        [2, 5, 8, 10, 11, 12, 15, 17, 20, 22]
            .into_iter()
            .map(move |offset| {
                let next = self.start + offset;
                (std::mem::replace(&mut prev, next), next)
            })
    }

    /// Only enabled words are pointers. An enabled handler must independently
    /// confirm the end of the table, even when the first handler is elsewhere.
    pub fn targets(
        &self,
        read: impl Fn(u16) -> Option<u8>,
        code: impl Fn(u16) -> bool,
        boundary: impl Fn(u16) -> bool,
    ) -> Option<Vec<u16>> {
        let targets = inline_words(
            self.words,
            self.end,
            &read,
            &boundary,
            |i| {
                if i != 0 && boundary(self.flags + i) {
                    return None;
                }
                Some(read(self.flags + i)? != 0)
            },
            |target| !(self.start..self.words).contains(&target) && code(target),
        )?;
        targets.contains(&self.end).then_some(targets)
    }
}

/// A separately established end delimits a contiguous array selected by a
/// doubled byte. Reject the entire layout if any enabled word fails.
fn inline_words(
    base: u16,
    end: u16,
    read: impl Fn(u16) -> Option<u8>,
    boundary: impl Fn(u16) -> bool,
    enabled: impl Fn(u16) -> Option<bool>,
    code: impl Fn(u16) -> bool,
) -> Option<Vec<u16>> {
    let bytes = end.checked_sub(base)?;
    if !(2..=256).contains(&bytes) || bytes % 2 != 0 {
        return None;
    }
    let mut targets = Vec::new();
    for i in 0..bytes / 2 {
        let addr = base + i * 2;
        if i != 0 && (boundary(addr) || boundary(addr + 1)) {
            return None;
        }
        if enabled(i)? {
            let target = u16::from_le_bytes([read(addr)?, read(addr + 1)?]);
            if (base..end).contains(&target) || !code(target) {
                return None;
            }
            targets.push(target);
        }
    }
    Some(targets)
}
