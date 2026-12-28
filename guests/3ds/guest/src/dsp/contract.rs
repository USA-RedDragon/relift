//! Proof for bounded DSP1 streams, not a decoder or an execution path.
//! The accepted forms include direct calls, returns and fixed software interrupts from
//! cpus/teak/gen/teak.sail. Reject any other effect before emission.

use relift_3ds_formats::dsp::Component;
use std::collections::BTreeSet;

pub(super) const MIXER: &str = "DSP1 standard handshake with data: mixer parity pending";

type Check = Result<(), &'static str>;

#[derive(Default)]
struct Stream {
    page: Option<u8>,
    literal: Option<u8>,
    replies: usize,
    descriptor: [u8; 5],
    initialized: bool,
    consumed: bool,
    slot: Option<u8>,
    enabled: bool,
    vector: Option<u16>,
    triggered: bool,
    samples: usize,
    frames: usize,
}

impl Stream {
    fn store(&mut self, offset: u8, count: usize) -> Check {
        let value = self.literal.ok_or("DSP1 unknown store value")?;
        let page = self.page.ok_or("DSP1 unknown memory page")?;
        let addr = u16::from_be_bytes([page, offset]);
        if count > 1 && addr != 0x82c6 {
            return Err("DSP1 repeated non-audio store");
        }
        if self.replies < 4 {
            match addr {
                0x80c0 | 0x80c4 | 0x80c8
                    if self.replies < 3
                        && value == 1
                        && usize::from(offset) == 0xc0 + self.replies * 4 =>
                {
                    self.replies += 1
                }
                0x34..=0x38 if value < 128 && !self.initialized => {
                    self.descriptor[usize::from(addr - 0x34)] = value;
                }
                0x80c8 if self.replies == 3 && value == 0x20 => {
                    let [base, capacity, read, write, slot] = self.descriptor;
                    if base < 0x60 || read > write || write >= capacity || slot != 4 {
                        return Err("DSP1 pipe 2 descriptor");
                    }
                    self.replies += 1;
                }
                _ => return Err("DSP1 startup register or pipe base"),
            }
            return Ok(());
        }
        match addr {
            0x82be if value == 1 => self.enabled = true,
            0x82c6 => return self.audio(count),
            0x80c8 if value == 4 && self.slot.is_none() => self.slot = Some(value),
            0x80cc if value >= 128 && self.slot == Some(4) && self.samples == 320 => {
                self.slot = None;
                self.samples = 0;
                self.frames += 1;
            }
            0x8020..=0x803f => return Err("DSP1 timer mode or clock not proven"),
            0x80e0..=0x80f2 | 0x8180..=0x81ff => return Err("DSP1 DMA range not proven"),
            0x8200..=0x8250 => return Err("DSP1 interrupt route not proven"),
            0x80cc => return Err("DSP1 incomplete stereo frame or notification"),
            _ => return Err("DSP1 unsupported data or MMIO store"),
        }
        Ok(())
    }

    /// Teakra timer.cpp TickEvent and mmio.cpp: event mode, manual reload,
    /// visible count and only nonzero software pulses. Never reach the IRQ.
    fn events(&mut self, offset: u8, words: &mut impl Iterator<Item = u16>) -> Check {
        let Some(start @ 2..=127) = self.literal else {
            return Err("DSP1 timer start not bounded");
        };
        let base = u16::from(offset) - 4;
        if self.replies != 4
            || !self.enabled
            || words.next() != Some(0x5e1f)
            || words.next() != Some(0x060c)
            || words.next() != Some(0x7d00 + base)
            || words.next() != Some(0x0501)
        {
            return Err("DSP1 timer requires visible event mode");
        }
        let mut pulses = 0;
        let mut next = words.next();
        while next == Some(0x7d02 + base) {
            pulses += 1;
            if pulses >= start {
                return Err("DSP1 timer reaches interrupt");
            }
            next = words.next();
        }
        if pulses == 0 || next != Some(0x6d08 + base) || words.next() != Some(0x0482) {
            return Err("DSP1 timer requires matching readback");
        }
        self.page = Some(0x82);
        self.literal = None;
        let count = match words.next() {
            Some(0x7dc6) => 1,
            Some(rep @ 0x0c00..=0x0cff) if words.next() == Some(0x7dc6) => {
                usize::from(rep & 255) + 1
            }
            _ => return Err("DSP1 timer readback must feed audio"),
        };
        self.audio(count)
    }

    fn pcm_literal(&mut self, words: &mut impl Iterator<Item = u16>) -> Check {
        words.next().ok_or("DSP1 missing signed PCM operand")?;
        let count = match words.next() {
            Some(0x7dc6) => 1,
            Some(rep @ 0x0c00..=0x0cff) if words.next() == Some(0x7dc6) => {
                usize::from(rep & 255) + 1
            }
            _ => return Err("DSP1 signed PCM literal must feed audio"),
        };
        self.literal = None;
        self.audio(count)
    }

    fn audio(&mut self, count: usize) -> Check {
        if !self.enabled || self.samples + count > 320 {
            return Err("DSP1 incomplete stereo frame or notification");
        }
        self.samples += count;
        Ok(())
    }

    /// Forward direct calls only. With reset SP zero, a depth of eight
    /// reserves fff0..ffff in bank zero. Stores cannot alias that interval.
    fn block(&mut self, graph: &mut Graph<'_>, start: usize, depth: usize) -> Check {
        if depth > 8 {
            return Err("DSP1 call depth exceeds reserved stack");
        }
        graph.visited.insert(start);
        let end = graph
            .entries
            .range(start + 1..)
            .next()
            .copied()
            .unwrap_or(graph.code.len());
        let block = &graph.code[start..end];
        let body = if depth == 0 {
            let block = block
                .strip_suffix(&[0x57f0])
                .ok_or("DSP1 missing idle loop")?;
            if block.last() != Some(&0x7dcc) {
                return Err("DSP1 missing frame boundary");
            }
            block
        } else {
            block.strip_suffix(&[0x4580]).ok_or("DSP1 missing return")?
        };
        graph.budget = graph
            .budget
            .checked_sub(block.len())
            .ok_or("DSP1 expanded call budget")?;
        let mut words = body.iter().copied();
        while let Some(word) = words.next() {
            let [op, arg] = word.to_be_bytes();
            match op {
                0x41 if arg == 0xc0 => {
                    let target = usize::from(words.next().ok_or("DSP1 missing call target")?);
                    if target < end || !graph.entries.contains(&target) {
                        return Err("DSP1 recursive or invalid call");
                    }
                    self.block(graph, target, depth + 1)?;
                }
                0x00 if arg == 0x37 && !self.triggered && depth == 0 => {
                    let line = self.vector.ok_or("DSP1 missing interrupt vector")?;
                    if self.replies != 4
                        || self.page != Some(0x82)
                        || self.literal != Some(1)
                        || words.next() != Some(0x80 | (0x100 << line))
                        || words.next() != Some(0x7d06 + 2 * line)
                        || words.next() != Some(0x7d04)
                        || words.next() != Some(0x0482)
                    {
                        return Err("DSP1 unproved fixed interrupt source or route");
                    }
                    self.triggered = true;
                    self.store(0xbe, 1)?;
                }
                0x04 => self.page = Some(arg),
                0x05 => self.literal = Some(arg),
                0x5e if arg == 0x1f && self.page == Some(0x82) && self.replies == 4 => {
                    self.pcm_literal(&mut words)?;
                }
                0x7d if matches!(arg, 0x24 | 0x34) && self.page == Some(0x80) => {
                    self.events(arg, &mut words)?;
                }
                0x6d if arg == 0xca
                    && self.initialized
                    && self.page == Some(0x80)
                    && self.replies == 4
                    && self.samples == 0
                    && self.slot.is_none() =>
                {
                    self.literal = None;
                    self.consumed = true;
                }
                0x7d => self.store(arg, 1)?,
                0x0c if words.next() == Some(0x7dc6) => self.store(0xc6, usize::from(arg) + 1)?,
                0x0c | 0x0d | 0x5c | 0x5d => return Err("DSP1 unproved repeat body or count"),
                _ => return Err("DSP1 unsupported control or data flow"),
            }
        }
        Ok(())
    }

    fn check(&mut self, code: &[u16], mask: u8) -> Check {
        let mut graph = Graph {
            code,
            entries: BTreeSet::new(),
            visited: BTreeSet::new(),
            budget: 32768,
        };
        let mut words = code.iter().copied();
        while let Some(word) = words.next() {
            if word == 0x5e1f {
                words.next().ok_or("DSP1 missing signed PCM operand")?;
            } else if word == 0x41c0 {
                let target = usize::from(words.next().ok_or("DSP1 missing call target")?);
                if target >= code.len() {
                    return Err("DSP1 call outside program");
                }
                graph.entries.insert(target);
            }
        }
        if (!graph.entries.is_empty() || code.starts_with(&[0x4180])) && mask & 8 == 0 {
            return Err("DSP1 unmapped pipe or stack page");
        }
        let reset = match code {
            [0x4180, target, ..] => {
                let start = usize::from(*target);
                let prefix = code.get(2..start).ok_or("DSP1 reset target")?;
                let offset = prefix
                    .iter()
                    .position(|&w| w != 0)
                    .ok_or("DSP1 missing handler")?;
                self.vector = Some(match offset + 2 {
                    6 => 0,
                    14 => 1,
                    22 => 2,
                    _ => return Err("DSP1 unknown fixed interrupt vector"),
                });
                let mut handler = prefix[offset..].iter().copied().filter(|&w| w != 0);
                if !handler.by_ref().eq([0x7d02, 0x7dbe, 0x45c0]) {
                    return Err("DSP1 handler must acknowledge, enable audio and return");
                }
                start
            }
            _ => 0,
        };
        self.block(&mut graph, reset, 0)?;
        if self.vector.is_some() && !self.triggered {
            return Err("DSP1 unused interrupt vector");
        }
        if !graph.entries.is_subset(&graph.visited) {
            return Err("DSP1 unreachable call region");
        }
        if self.initialized && !self.consumed {
            return Err(MIXER);
        }
        if self.frames == 0 || self.slot.is_some() || self.samples != 0 {
            return Err("DSP1 missing frame boundary");
        }
        Ok(())
    }
}

struct Graph<'a> {
    code: &'a [u16],
    entries: BTreeSet<usize>,
    visited: BTreeSet<usize>,
    budget: usize,
}

pub(super) fn verify(c: &Component<'_>) -> Check {
    let mut segments: Vec<_> = c.segments().iter().collect();
    segments.sort_unstable_by_key(|s| s.address());
    let mut code = Vec::new();
    let mut stream = Stream::default();
    for seg in segments {
        if seg.address() >= 0x1ff4_0000 {
            if stream.initialized || seg.address() != 0x1ff4_0068 || c.bytes()[0x10f] != 1 {
                return Err(MIXER);
            }
            stream = initialized(seg.bytes())?;
            continue;
        }
        if (seg.address() - 0x1ff0_0000) as usize != code.len() * 2 {
            return Err("DSP1 noncontiguous program");
        }
        if code.len() + seg.bytes().len() / 2 > 0x4000 {
            return Err("DSP1 program range");
        }
        code.extend(
            seg.bytes()
                .as_chunks::<2>()
                .0
                .iter()
                .copied()
                .map(u16::from_le_bytes),
        );
    }
    let mask = c.bytes()[0x109];
    if mask & 1 == 0 {
        return Err("DSP1 unmapped pipe or stack page");
    }
    if c.bytes()[0x10f] == 3 {
        let start = u32::from_le_bytes(c.bytes()[0x110..0x114].try_into().unwrap());
        let end = start + 0x10a;
        if start < 0xc0
            || end > 0xfff0
            || (start >> 14..=(end - 1) >> 14).any(|page| mask & (1 << page) == 0)
        {
            return Err("DSP1 special segment overlaps reserved or unmapped data");
        }
    }
    stream.check(&code, mask)
}

fn initialized(data: &[u8]) -> Result<Stream, &'static str> {
    let mut words = data
        .as_chunks::<2>()
        .0
        .iter()
        .copied()
        .map(u16::from_le_bytes);
    let mut rings = [[0; 5]; 2];
    let mut end = 0x60;
    for (id, ring) in [4, 5].into_iter().zip(&mut rings) {
        for word in ring.iter_mut() {
            *word = u8::try_from(words.next().ok_or(MIXER)?).map_err(|_| MIXER)?;
        }
        let [base, capacity, read, write, slot] = *ring;
        if slot != id || usize::from(base) < end || read > write || write >= capacity {
            return Err(MIXER);
        }
        end = usize::from(base) + usize::from(capacity).div_ceil(2);
    }
    if end > 0xc0 || data.len() != (end - 0x34) * 2 {
        return Err(MIXER);
    }
    Ok(Stream {
        initialized: true,
        descriptor: rings[0],
        ..Stream::default()
    })
}
