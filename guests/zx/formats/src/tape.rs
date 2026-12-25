//! Tapes: TAP and TZX/CDT, expanded into a pulse list.
//!
//! The block framing comes from `format198x-tzx` and
//! `format198x-sinclair-zx-spectrum-tap`; what a block does on the tape is
//! expanded here, as [`Segment`]s whose lengths are T-states of the TZX
//! reference clock, 3.5 MHz ([`TZX_CLOCK`]). A CDT is a TZX whose lengths are
//! meant for the CPC's 4 MHz clock; [`to_cpc_clock`] rescales a length.
//!
//! The model: the tape has a level, low at the start. [`Segment::Pulse`]
//! toggles the level and holds the new level for the given T-states, the
//! convention of the ROM loaders. [`Segment::Hold`] keeps the level,
//! [`Segment::Level`] forces it, and the two stop segments mark the tape
//! commands. A pause is a forced low level held for the pause time.
//!
//! Handled blocks: `$10` standard speed, `$11` turbo, `$12` pure tone, `$13`
//! pulse sequence, `$14` pure data, `$15` direct recording, `$18` CSW (RLE
//! and Z-RLE), `$19` generalized data, `$20` pause or stop, `$21` and `$22`
//! groups, `$24` and `$25` loops, `$2A` stop if 48K, `$2B` signal level, and
//! the text blocks `$30`, `$31`, `$32`, `$33` and `$35`, kept as detail
//! text. The jump, call, return and select blocks (`$23`, `$26`, `$27`,
//! `$28`) and the deprecated and extension blocks (`$16`, `$17`, `$34`,
//! `$40`, `$5A` and unknown ones) are framed and counted but play no
//! pulses. A `used bits` field of 0 or above 8 is read as 8.

use std::io::Read;

use format198x_sinclair_zx_spectrum_tap as tap;
use format198x_tzx as tzx;

use crate::error::{Error, Result};

/// The reference clock of every TZX length, in Hz.
pub const TZX_CLOCK: u32 = 3_500_000;
/// The most segments one tape may expand to.
pub const MAX_SEGMENTS: usize = 64 * 1024 * 1024;
/// The most bytes a Z-RLE block may inflate to.
const MAX_INFLATE: u64 = 256 * 1024 * 1024;
/// Standard pilot pulse length in T-states.
pub const PILOT: u32 = 2168;
/// Standard first sync pulse length.
pub const SYNC1: u32 = 667;
/// Standard second sync pulse length.
pub const SYNC2: u32 = 735;
/// Standard zero-bit pulse length.
pub const ZERO: u32 = 855;
/// Standard one-bit pulse length.
pub const ONE: u32 = 1710;
/// Pilot pulses before a header block (flag below 128).
pub const PILOT_HEADER: u32 = 8063;
/// Pilot pulses before a data block.
pub const PILOT_DATA: u32 = 3223;
/// The pause after a TAP block, in milliseconds.
pub const TAP_PAUSE_MS: u32 = 1000;

/// One step of the expanded tape.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Segment {
    /// Toggle the level, then hold it for this many T-states.
    Pulse(u32),
    /// Hold the level for this many T-states.
    Hold(u32),
    /// Force the level (true is high), holding for no time.
    Level(bool),
    /// Stop the tape until the user or emulator restarts it.
    Stop,
    /// Stop the tape only on a 48K machine.
    StopIf48K,
}

impl Segment {
    /// The T-states the segment lasts.
    #[must_use]
    pub fn tstates(self) -> u64 {
        match self {
            Segment::Pulse(t) | Segment::Hold(t) => u64::from(t),
            _ => 0,
        }
    }
}

/// Divide `n` by `d`, rounding half to even.
#[must_use]
pub fn div_round_even(n: u64, d: u64) -> u64 {
    let q = n / d;
    let r = n % d;
    match (r * 2).cmp(&d) {
        std::cmp::Ordering::Less => q,
        std::cmp::Ordering::Greater => q + 1,
        std::cmp::Ordering::Equal => q + (q & 1),
    }
}

/// Rescale a 3.5 MHz T-state count to the CPC's 4 MHz clock: multiplied by
/// 8/7 exactly as a rational, rounded half to even.
#[must_use]
pub fn to_cpc_clock(tstates: u64) -> u64 {
    div_round_even(tstates * 8, 7)
}

/// Which container the tape came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TapeFormat {
    /// A TAP file.
    Tap,
    /// A TZX or CDT file of this version.
    Tzx {
        /// Major version.
        major: u8,
        /// Minor version.
        minor: u8,
    },
}

/// What one block is and does.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BlockInfo {
    /// The block's place in the file.
    pub index: usize,
    /// The TZX block id; `None` for a TAP block.
    pub id: Option<u8>,
    /// The spec's name for the block.
    pub name: &'static str,
    /// The bytes after the id (for TAP, flag, data and parity).
    pub payload_len: usize,
    /// Pulses one pass of the block plays.
    pub pulses: u64,
    /// T-states one pass of the block lasts.
    pub tstates: u64,
    /// Text the block carries, or what a header block names.
    pub detail: String,
}

enum Item {
    Tap(tap::TapBlock),
    Tzx(tzx::Block),
}

/// A tape: its blocks and what they expand to.
pub struct Tape {
    /// The container.
    pub format: TapeFormat,
    /// One entry per block.
    pub blocks: Vec<BlockInfo>,
    items: Vec<Item>,
}

#[derive(Clone, Copy)]
enum Control {
    Play,
    LoopStart(u16),
    LoopEnd,
}

struct Out {
    v: Vec<Segment>,
}

impl Out {
    fn push(&mut self, s: Segment) -> Result<()> {
        if self.v.len() >= MAX_SEGMENTS {
            return Err(Error::TooLarge);
        }
        self.v.push(s);
        Ok(())
    }

    fn hold(&mut self, mut t: u64) -> Result<()> {
        while t > 0 {
            let c = t.min(u64::from(u32::MAX));
            self.push(Segment::Hold(c as u32))?;
            t -= c;
        }
        Ok(())
    }

    fn pause(&mut self, ms: u32) -> Result<()> {
        if ms > 0 {
            self.push(Segment::Level(false))?;
            self.hold(u64::from(ms) * u64::from(TZX_CLOCK / 1000))?;
        }
        Ok(())
    }

    fn tone(&mut self, len: u32, count: u32) -> Result<()> {
        for _ in 0..count {
            self.push(Segment::Pulse(len))?;
        }
        Ok(())
    }

    fn bytes(&mut self, data: &[u8], zero: u32, one: u32, used_last: u8) -> Result<()> {
        let used = if used_last == 0 || used_last > 8 {
            8
        } else {
            used_last
        };
        for (i, &b) in data.iter().enumerate() {
            let bits = if i + 1 == data.len() { used } else { 8 };
            for k in 0..bits {
                let len = if (b >> (7 - k)) & 1 == 1 { one } else { zero };
                self.push(Segment::Pulse(len))?;
                self.push(Segment::Pulse(len))?;
            }
        }
        Ok(())
    }
}

struct Cur<'a> {
    d: &'a [u8],
    at: usize,
}

impl<'a> Cur<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8]> {
        let end = self.at.checked_add(n).ok_or(Error::TooLarge)?;
        let s = self
            .d
            .get(self.at..end)
            .ok_or_else(|| Error::malformed("a TZX block field runs past its block"))?;
        self.at = end;
        Ok(s)
    }

    fn u8(&mut self) -> Result<u8> {
        Ok(self.take(1)?[0])
    }

    fn u16(&mut self) -> Result<u32> {
        let b = self.take(2)?;
        Ok(u32::from(u16::from_le_bytes([b[0], b[1]])))
    }

    fn u24(&mut self) -> Result<usize> {
        let b = self.take(3)?;
        Ok(usize::from(b[0]) | usize::from(b[1]) << 8 | usize::from(b[2]) << 16)
    }

    fn u32(&mut self) -> Result<u32> {
        let b = self.take(4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }
}

fn latin1(b: &[u8]) -> String {
    b.iter().map(|&c| c as char).collect()
}

/// The spec's name of a TZX block id.
#[must_use]
pub fn block_name(id: u8) -> &'static str {
    match id {
        0x10 => "standard speed data",
        0x11 => "turbo speed data",
        0x12 => "pure tone",
        0x13 => "pulse sequence",
        0x14 => "pure data",
        0x15 => "direct recording",
        0x16 => "C64 ROM data",
        0x17 => "C64 turbo data",
        0x18 => "CSW recording",
        0x19 => "generalized data",
        0x20 => "pause or stop the tape",
        0x21 => "group start",
        0x22 => "group end",
        0x23 => "jump to block",
        0x24 => "loop start",
        0x25 => "loop end",
        0x26 => "call sequence",
        0x27 => "return from sequence",
        0x28 => "select block",
        0x2A => "stop the tape if in 48K mode",
        0x2B => "set signal level",
        0x30 => "text description",
        0x31 => "message",
        0x32 => "archive info",
        0x33 => "hardware type",
        0x34 => "emulation info",
        0x35 => "custom info",
        0x40 => "snapshot",
        0x5A => "glue",
        _ => "unknown",
    }
}

fn header_detail(payload: &[u8]) -> String {
    match tap::Header::from_payload(payload) {
        Ok(h) => format!("{:?}: {} ({} bytes)", h.kind, h.name.trim_end(), h.length),
        Err(_) => String::new(),
    }
}

fn standard_block(out: &mut Out, data: &[u8], pause_ms: u32) -> Result<()> {
    if !data.is_empty() {
        let count = if data[0] < 128 {
            PILOT_HEADER
        } else {
            PILOT_DATA
        };
        out.tone(PILOT, count)?;
        out.push(Segment::Pulse(SYNC1))?;
        out.push(Segment::Pulse(SYNC2))?;
        out.bytes(data, ZERO, ONE, 8)?;
    }
    out.pause(pause_ms)
}

fn csw_samples(rle: &[u8], rate: u64, expected: u32, out: &mut Out) -> Result<()> {
    let mut i = 0;
    let mut n = 0u32;
    while i < rle.len() {
        let mut count = u64::from(rle[i]);
        i += 1;
        if count == 0 {
            let b = rle
                .get(i..i + 4)
                .ok_or_else(|| Error::malformed("a CSW long run is cut short"))?;
            count = u64::from(u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
            i += 4;
        }
        let t = div_round_even(count * u64::from(TZX_CLOCK), rate);
        out.push(Segment::Pulse(t.min(u64::from(u32::MAX)) as u32))?;
        n = n.saturating_add(1);
    }
    if n != expected {
        return Err(Error::malformed(format!(
            "a CSW block stores {n} pulses, its header says {expected}"
        )));
    }
    Ok(())
}

fn symbol(out: &mut Out, flags: u8, lens: &[u8]) -> Result<()> {
    let mut first = true;
    for c in lens.as_chunks::<2>().0 {
        let p = u32::from(u16::from_le_bytes([c[0], c[1]]));
        if p == 0 {
            break;
        }
        if first {
            first = false;
            match flags & 3 {
                0 => out.push(Segment::Pulse(p))?,
                1 => out.push(Segment::Hold(p))?,
                f => {
                    out.push(Segment::Level(f == 3))?;
                    out.push(Segment::Hold(p))?;
                }
            }
        } else {
            out.push(Segment::Pulse(p))?;
        }
    }
    Ok(())
}

fn generalized(out: &mut Out, p: &[u8]) -> Result<()> {
    let mut c = Cur { d: p, at: 4 };
    let pause = c.u16()?;
    let totp = c.u32()? as usize;
    let npp = usize::from(c.u8()?);
    let asp_raw = usize::from(c.u8()?);
    let totd = c.u32()? as usize;
    let npd = usize::from(c.u8()?);
    let asd_raw = usize::from(c.u8()?);
    let asp = if asp_raw == 0 { 256 } else { asp_raw };
    let asd = if asd_raw == 0 { 256 } else { asd_raw };
    if totp > 0 {
        let w = 1 + 2 * npp;
        let defs = c.take(w * asp)?;
        let runs = c.take(totp.checked_mul(3).ok_or(Error::TooLarge)?)?;
        for r in runs.as_chunks::<3>().0 {
            let s = usize::from(r[0]);
            let reps = usize::from(u16::from_le_bytes([r[1], r[2]]));
            if s >= asp {
                return Err(Error::malformed("a pilot symbol is outside its alphabet"));
            }
            let d = &defs[s * w..(s + 1) * w];
            for _ in 0..reps {
                symbol(out, d[0], &d[1..])?;
            }
        }
    }
    if totd > 0 {
        let w = 1 + 2 * npd;
        let defs = c.take(w * asd)?;
        let nb = (usize::BITS - (asd - 1).leading_zeros()) as usize;
        let bits = totd.checked_mul(nb).ok_or(Error::TooLarge)?;
        let stream = c.take(bits.div_ceil(8))?;
        for k in 0..totd {
            let mut s = 0usize;
            for j in 0..nb {
                let bit = k * nb + j;
                s = s << 1 | usize::from((stream[bit / 8] >> (7 - bit % 8)) & 1);
            }
            if s >= asd {
                return Err(Error::malformed("a data symbol is outside its alphabet"));
            }
            let d = &defs[s * w..(s + 1) * w];
            symbol(out, d[0], &d[1..])?;
        }
    }
    out.pause(pause)
}

fn expand_tzx(id: u8, p: &[u8]) -> Result<(Vec<Segment>, Control, String)> {
    let mut out = Out { v: Vec::new() };
    let mut detail = String::new();
    let mut control = Control::Play;
    let mut c = Cur { d: p, at: 0 };
    match id {
        0x10 => {
            let pause = c.u16()?;
            let len = c.u16()? as usize;
            let data = c.take(len)?;
            if data.first() == Some(&0) && data.len() == 19 {
                detail = header_detail(&data[1..18]);
            }
            standard_block(&mut out, data, pause)?;
        }
        0x11 => {
            let pilot = c.u16()?;
            let s1 = c.u16()?;
            let s2 = c.u16()?;
            let zero = c.u16()?;
            let one = c.u16()?;
            let count = c.u16()?;
            let used = c.u8()?;
            let pause = c.u16()?;
            let len = c.u24()?;
            let data = c.take(len)?;
            out.tone(pilot, count)?;
            out.push(Segment::Pulse(s1))?;
            out.push(Segment::Pulse(s2))?;
            out.bytes(data, zero, one, used)?;
            out.pause(pause)?;
        }
        0x12 => {
            let len = c.u16()?;
            let count = c.u16()?;
            out.tone(len, count)?;
        }
        0x13 => {
            let n = usize::from(c.u8()?);
            for _ in 0..n {
                let t = c.u16()?;
                out.push(Segment::Pulse(t))?;
            }
        }
        0x14 => {
            let zero = c.u16()?;
            let one = c.u16()?;
            let used = c.u8()?;
            let pause = c.u16()?;
            let len = c.u24()?;
            let data = c.take(len)?;
            out.bytes(data, zero, one, used)?;
            out.pause(pause)?;
        }
        0x15 => {
            let tps = u64::from(c.u16()?);
            let pause = c.u16()?;
            let used = c.u8()?;
            let len = c.u24()?;
            let data = c.take(len)?;
            let used = if used == 0 || used > 8 { 8 } else { used };
            let mut run: Option<(bool, u64)> = None;
            for (i, &b) in data.iter().enumerate() {
                let bits = if i + 1 == data.len() { used } else { 8 };
                for k in 0..bits {
                    let level = (b >> (7 - k)) & 1 == 1;
                    run = match run {
                        Some((l, n)) if l == level => Some((l, n + 1)),
                        Some((l, n)) => {
                            out.push(Segment::Level(l))?;
                            out.hold(n * tps)?;
                            Some((level, 1))
                        }
                        None => Some((level, 1)),
                    };
                }
            }
            if let Some((l, n)) = run {
                out.push(Segment::Level(l))?;
                out.hold(n * tps)?;
            }
            out.pause(pause)?;
        }
        0x18 => {
            let total = c.u32()? as usize;
            let pause = c.u16()?;
            let rate = u64::try_from(c.u24()?).map_err(|_| Error::TooLarge)?;
            let comp = c.u8()?;
            let pulses = c.u32()?;
            let body = total
                .checked_sub(10)
                .ok_or_else(|| Error::malformed("a CSW block is shorter than its header"))?;
            let data = c.take(body)?;
            if rate == 0 {
                return Err(Error::malformed("a CSW block has sampling rate 0"));
            }
            match comp {
                1 => csw_samples(data, rate, pulses, &mut out)?,
                2 => {
                    let mut z = flate2::read::ZlibDecoder::new(data).take(MAX_INFLATE + 1);
                    let mut raw = Vec::new();
                    z.read_to_end(&mut raw)
                        .map_err(|e| Error::Compression(e.to_string()))?;
                    if raw.len() as u64 > MAX_INFLATE {
                        return Err(Error::Compression(
                            "a Z-RLE block inflates past the limit".into(),
                        ));
                    }
                    csw_samples(&raw, rate, pulses, &mut out)?;
                }
                n => {
                    return Err(Error::Unsupported(format!(
                        "CSW compression type {n} in a $18 block"
                    )));
                }
            }
            out.pause(pause)?;
        }
        0x19 => generalized(&mut out, p)?,
        0x20 => {
            let ms = c.u16()?;
            if ms == 0 {
                out.push(Segment::Stop)?;
            } else {
                out.pause(ms)?;
            }
        }
        0x21 => {
            let n = usize::from(c.u8()?);
            detail = latin1(c.take(n)?);
        }
        0x24 => {
            control = Control::LoopStart(c.u16()? as u16);
        }
        0x25 => control = Control::LoopEnd,
        0x2A => out.push(Segment::StopIf48K)?,
        0x2B => {
            let _len = c.u32()?;
            let level = c.u8()?;
            out.push(Segment::Level(level != 0))?;
        }
        0x30 => {
            let n = usize::from(c.u8()?);
            detail = latin1(c.take(n)?);
        }
        0x31 => {
            let _secs = c.u8()?;
            let n = usize::from(c.u8()?);
            detail = latin1(c.take(n)?);
        }
        0x32 => {
            let _len = c.u16()?;
            let n = usize::from(c.u8()?);
            let mut parts = Vec::new();
            for _ in 0..n {
                let kind = c.u8()?;
                let l = usize::from(c.u8()?);
                let text = latin1(c.take(l)?);
                let label = match kind {
                    0 => "title",
                    1 => "publisher",
                    2 => "author",
                    3 => "year",
                    4 => "language",
                    5 => "type",
                    6 => "price",
                    7 => "protection",
                    8 => "origin",
                    _ => "comment",
                };
                parts.push(format!("{label}: {text}"));
            }
            detail = parts.join("; ");
        }
        0x33 => {
            let n = usize::from(c.u8()?);
            detail = format!("{n} hardware entries");
        }
        0x35 => {
            let label = latin1(c.take(10)?);
            detail = label.trim_end().to_string();
        }
        _ => {}
    }
    Ok((out.v, control, detail))
}

fn expand_tap(b: &tap::TapBlock) -> Result<Vec<Segment>> {
    let mut out = Out { v: Vec::new() };
    standard_block(&mut out, &b.tape_bytes(), TAP_PAUSE_MS)?;
    Ok(out.v)
}

fn stats(segs: &[Segment]) -> (u64, u64) {
    let pulses = segs
        .iter()
        .filter(|s| matches!(s, Segment::Pulse(_)))
        .count() as u64;
    (pulses, segs.iter().map(|s| s.tstates()).sum())
}

impl Tape {
    /// Read a TAP file.
    ///
    /// # Errors
    ///
    /// The block chain is cut short or has a stray byte.
    pub fn from_tap(bytes: &[u8]) -> Result<Tape> {
        let blocks = tap::decode(bytes).map_err(|e| Error::malformed(e.to_string()))?;
        let mut infos = Vec::with_capacity(blocks.len());
        for (index, b) in blocks.iter().enumerate() {
            let segs = expand_tap(b)?;
            let (pulses, tstates) = stats(&segs);
            let detail = if b.is_header() && b.data.len() == tap::HEADER_PAYLOAD {
                header_detail(&b.data)
            } else {
                String::new()
            };
            infos.push(BlockInfo {
                index,
                id: None,
                name: if b.is_header() { "header" } else { "data" },
                payload_len: b.tape_bytes().len(),
                pulses,
                tstates,
                detail,
            });
        }
        Ok(Tape {
            format: TapeFormat::Tap,
            blocks: infos,
            items: blocks.into_iter().map(Item::Tap).collect(),
        })
    }

    /// Read a TZX or CDT file and expand every block once to check it.
    ///
    /// # Errors
    ///
    /// The framing is broken, a block field overruns its block, or a block
    /// uses a compression or size the reader does not handle.
    pub fn from_tzx(bytes: &[u8]) -> Result<Tape> {
        let image = tzx::decode(bytes).map_err(|e| Error::malformed(e.to_string()))?;
        let mut infos = Vec::with_capacity(image.blocks.len());
        for (index, b) in image.blocks.iter().enumerate() {
            let (segs, _, detail) = expand_tzx(b.id(), b.payload())?;
            let (pulses, tstates) = stats(&segs);
            infos.push(BlockInfo {
                index,
                id: Some(b.id()),
                name: block_name(b.id()),
                payload_len: b.payload().len(),
                pulses,
                tstates,
                detail,
            });
        }
        Ok(Tape {
            format: TapeFormat::Tzx {
                major: image.version.major,
                minor: image.version.minor,
            },
            blocks: infos,
            items: image.blocks.into_iter().map(Item::Tzx).collect(),
        })
    }

    /// The whole tape as segments, loops unrolled, ending at the last block.
    ///
    /// # Errors
    ///
    /// The tape expands past [`MAX_SEGMENTS`].
    pub fn segments(&self) -> Result<Vec<Segment>> {
        let mut cache: Vec<Option<(Vec<Segment>, Control)>> = vec![None; self.items.len()];
        let mut out: Vec<Segment> = Vec::new();
        let mut stack: Vec<(usize, u32)> = Vec::new();
        let mut i = 0;
        while i < self.items.len() {
            if cache[i].is_none() {
                let entry = match &self.items[i] {
                    Item::Tap(b) => (expand_tap(b)?, Control::Play),
                    Item::Tzx(b) => {
                        let (s, ctl, _) = expand_tzx(b.id(), b.payload())?;
                        (s, ctl)
                    }
                };
                cache[i] = Some(entry);
            }
            let Some((segs, ctl)) = cache[i].as_ref() else {
                break;
            };
            match *ctl {
                Control::LoopStart(n) => stack.push((i + 1, u32::from(n).max(1))),
                Control::LoopEnd => {
                    if let Some(top) = stack.last_mut() {
                        top.1 -= 1;
                        if top.1 > 0 {
                            i = top.0;
                            continue;
                        }
                        stack.pop();
                    }
                }
                Control::Play => {
                    if out.len() + segs.len() > MAX_SEGMENTS {
                        return Err(Error::TooLarge);
                    }
                    out.extend_from_slice(segs);
                }
            }
            i += 1;
        }
        Ok(out)
    }

    /// The tape as segments with every length rescaled to the CPC's 4 MHz
    /// clock by [`to_cpc_clock`].
    ///
    /// # Errors
    ///
    /// As [`Tape::segments`].
    pub fn segments_cpc(&self) -> Result<Vec<Segment>> {
        let cap = |t: u32| to_cpc_clock(u64::from(t)).min(u64::from(u32::MAX)) as u32;
        Ok(self
            .segments()?
            .into_iter()
            .map(|s| match s {
                Segment::Pulse(t) => Segment::Pulse(cap(t)),
                Segment::Hold(t) => Segment::Hold(cap(t)),
                o => o,
            })
            .collect())
    }

    /// Pulses and T-states of the whole tape with loops unrolled.
    ///
    /// # Errors
    ///
    /// As [`Tape::segments`].
    pub fn totals(&self) -> Result<(u64, u64)> {
        Ok(stats(&self.segments()?))
    }
}
