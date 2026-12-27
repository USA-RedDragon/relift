//! Landing pads from the unwind tables: the `.eh_frame` entries the
//! `.eh_frame_hdr` search table lists, and the call-site tables of the
//! `.gcc_except_table` data they point at (the Itanium C++ ABI's LSDA).

/// A landing pad of an unwind table: where the unwinder resumes a function
/// when an exception passes through a call.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct LandingPad {
    /// The first address of the call-site range the pad serves.
    pub site: u64,
    /// The length of the call-site range in bytes.
    pub len: u64,
    /// The landing pad.
    pub addr: u64,
}

/// How an image's unwind tables store words: the byte order, the size of
/// an absolute pointer (`DW_EH_PE_absptr`), and the guest address of the
/// image's first byte, which an absolute pointer is taken from to give an
/// image offset (pc-relative and data-relative ones are offsets already).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Format {
    /// Whether words are big-endian.
    pub big_endian: bool,
    /// Bytes in an address: 4 or 8.
    pub address_bytes: usize,
    /// The guest address of image offset 0.
    pub image_base: u64,
}

impl Format {
    /// Little-endian with 64-bit addresses (AArch64, x86-64).
    pub const LE64: Format = Format {
        big_endian: false,
        address_bytes: 8,
        image_base: 0,
    };
}

struct Reader<'a> {
    img: &'a [u8],
    at: usize,
    fmt: Format,
}

impl Reader<'_> {
    fn u8(&mut self) -> Option<u8> {
        let v = *self.img.get(self.at)?;
        self.at += 1;
        Some(v)
    }

    fn uleb(&mut self) -> Option<u64> {
        let (mut v, mut shift) = (0u64, 0u32);
        loop {
            let b = self.u8()?;
            v |= u64::from(b & 0x7f).checked_shl(shift)?;
            if b & 0x80 == 0 {
                return Some(v);
            }
            shift += 7;
        }
    }

    fn sleb(&mut self) -> Option<i64> {
        let (mut v, mut shift) = (0i64, 0u32);
        loop {
            let b = self.u8()?;
            v |= i64::from(b & 0x7f).checked_shl(shift)?;
            shift += 7;
            if b & 0x80 == 0 {
                if shift < 64 && b & 0x40 != 0 {
                    v |= -1i64 << shift;
                }
                return Some(v);
            }
        }
    }

    fn fixed(&mut self, n: usize) -> Option<u64> {
        let b = self.img.get(self.at..self.at.checked_add(n)?)?;
        self.at += n;
        let mut w = [0u8; 8];
        w[..n].copy_from_slice(b);
        if self.fmt.big_endian {
            w[..n].reverse();
        }
        Some(u64::from_le_bytes(w))
    }

    /// A number in the value format of DWARF pointer encoding `enc` (its
    /// low four bits), as stored: a length or an offset, not an address.
    fn value(&mut self, enc: u8) -> Option<u64> {
        Some(match enc & 0x0f {
            0x00 => self.fixed(self.fmt.address_bytes)?,
            0x04 | 0x0c => self.fixed(8)?,
            0x01 => self.uleb()?,
            0x02 => self.fixed(2)?,
            0x03 => self.fixed(4)?,
            0x09 => self.sleb()? as u64,
            0x0a => self.fixed(2)? as u16 as i16 as i64 as u64,
            0x0b => self.fixed(4)? as u32 as i32 as i64 as u64,
            _ => return None,
        })
    }

    /// A pointer in DWARF pointer encoding `enc`, as an image offset; `None`
    /// for the omitted encoding and for encodings no toolchain emits here.
    fn encoded(&mut self, enc: u8, data_base: usize) -> Option<u64> {
        if enc == 0xff {
            return None;
        }
        let field = self.at as u64;
        let raw = self.value(enc)?;
        match enc & 0x70 {
            0x00 if raw == 0 => Some(0),
            0x00 => Some(raw.wrapping_sub(self.fmt.image_base)),
            0x10 => Some(field.wrapping_add(raw)),
            0x30 => Some((data_base as u64).wrapping_add(raw)),
            _ => None,
        }
    }
}

struct Cie {
    fde_enc: u8,
    lsda_enc: u8,
    has_lsda: bool,
    augmented: bool,
}

fn parse_cie(img: &[u8], at: usize, data_base: usize, fmt: Format) -> Option<Cie> {
    let mut r = Reader { img, at, fmt };
    let len = r.fixed(4)? as usize;
    if len == 0 || len == 0xffff_ffff {
        return None;
    }
    let end = at.checked_add(4)?.checked_add(len)?;
    if r.fixed(4)? != 0 {
        return None;
    }
    let version = r.u8()?;
    let mut aug = Vec::new();
    loop {
        match r.u8()? {
            0 => break,
            b => aug.push(b),
        }
    }
    r.uleb()?;
    r.sleb()?;
    if version == 1 {
        r.u8()?;
    } else {
        r.uleb()?;
    }
    let mut cie = Cie {
        fde_enc: 0,
        lsda_enc: 0xff,
        has_lsda: false,
        augmented: aug.first() == Some(&b'z'),
    };
    if !cie.augmented {
        return Some(cie);
    }
    let _ = r.uleb()?;
    for &c in &aug[1..] {
        match c {
            b'R' => cie.fde_enc = r.u8()?,
            b'L' => {
                cie.lsda_enc = r.u8()?;
                cie.has_lsda = true;
            }
            b'P' => {
                let e = r.u8()?;
                r.encoded(e, data_base)?;
            }
            b'S' | b'B' => {}
            _ => return None,
        }
    }
    (r.at <= end).then_some(cie)
}

/// The landing pads of the module whose unwind table is at image offset
/// `start`, with call-site addresses and pads as guest addresses from
/// `base`. The table is either the `.eh_frame` records themselves (the
/// SDK's linker script puts the start symbol there) or an `.eh_frame_hdr`
/// (version 1, with an `.eh_frame` pointer of `DW_EH_PE_pcrel |
/// DW_EH_PE_sdata4`); the records are walked to their zero terminator. A
/// malformed entry gives no pads. `fmt` gives the image's byte order and
/// address size.
pub fn landing_pads(img: &[u8], start: usize, base: u64, fmt: Format) -> Vec<LandingPad> {
    let mut out: Vec<LandingPad> = fdes(img, start, fmt)
        .into_iter()
        .flat_map(|at| fde_pads(img, at, start, base, fmt))
        .collect();
    out.sort();
    out.dedup();
    out
}

/// The function starts of the FDEs of the unwind table at image offset
/// `start` (laid out as for [`landing_pads`]), as image offsets.
pub fn fde_starts(img: &[u8], start: usize, fmt: Format) -> Vec<u64> {
    fdes(img, start, fmt)
        .into_iter()
        .filter_map(|at| fde_start(img, at, start, fmt))
        .collect()
}

/// Nonempty, half-open image offsets covered by each FDE, in record order.
/// The length is the FDE's address range, not the distance to the next start.
pub fn fde_ranges(img: &[u8], start: usize, fmt: Format) -> Vec<std::ops::Range<u64>> {
    fdes(img, start, fmt)
        .into_iter()
        .filter_map(|at| {
            let mut r = Reader { img, at, fmt };
            let len = r.fixed(4)? as usize;
            r.img = img.get(..r.at.checked_add(len)?)?;
            let cie = r.fde_cie(start)?;
            if cie.fde_enc & 0x80 != 0 {
                return None;
            }
            let begin = r.encoded(cie.fde_enc, start)?;
            let size = r.value(cie.fde_enc)?;
            if size == 0 || (cie.fde_enc & 8 != 0 && size > i64::MAX as u64) {
                return None;
            }
            Some(begin..begin.checked_add(size)?)
        })
        .collect()
}

/// Decodes the frame pointer from a bounded GNU EH frame header, as an image offset.
pub fn frame_pointer(img: &[u8], header: std::ops::Range<usize>, fmt: Format) -> Option<usize> {
    let img = img.get(..header.end)?;
    let mut reader = Reader {
        img,
        at: header.start,
        fmt,
    };
    if reader.u8()? != 1 {
        return None;
    }
    let enc = reader.u8()?;
    if enc & 0x80 != 0 {
        return None;
    }
    reader.u8()?;
    reader.u8()?;
    usize::try_from(reader.encoded(enc, header.start)?).ok()
}

/// Measures complete EH frame records up to and including a zero terminator.
/// The slice must be bounded by the containing file-backed segment.
pub fn frame_extent(img: &[u8], start: usize, fmt: Format) -> Option<usize> {
    let mut reader = Reader {
        img,
        at: start,
        fmt,
    };
    loop {
        let length = reader.fixed(4)?;
        if length == 0 {
            return reader.at.checked_sub(start);
        }
        let (length, id_size) = if length == u64::from(u32::MAX) {
            (reader.fixed(8)?, 8)
        } else {
            (length, 4)
        };
        if length < id_size {
            return None;
        }
        reader.at = reader.at.checked_add(usize::try_from(length).ok()?)?;
    }
}

fn fdes(img: &[u8], start: usize, fmt: Format) -> Vec<usize> {
    let word = |o: usize| -> Option<u32> {
        let w: [u8; 4] = img.get(o..o.checked_add(4)?)?.try_into().ok()?;
        Some(if fmt.big_endian {
            u32::from_be_bytes(w)
        } else {
            u32::from_le_bytes(w)
        })
    };
    let mut at = start;
    if img.get(start) == Some(&1) && img.get(start + 1) == Some(&0x1b) {
        let Some(rel) = word(start + 4) else {
            return Vec::new();
        };
        let Ok(frames) = usize::try_from((start + 4) as i64 + i64::from(rel as i32)) else {
            return Vec::new();
        };
        at = frames;
    }
    let mut out = Vec::new();
    while let Some(len) = word(at) {
        if len == 0 || len == 0xffff_ffff {
            break;
        }
        if word(at + 4).is_some_and(|id| id != 0) {
            out.push(at);
        }
        at = match at.checked_add(4 + len as usize) {
            Some(n) => n,
            None => break,
        };
    }
    out
}

impl Reader<'_> {
    fn fde_cie(&mut self, data_base: usize) -> Option<Cie> {
        let id_at = self.at;
        let id = self.fixed(4)? as usize;
        parse_cie(self.img, id_at.checked_sub(id)?, data_base, self.fmt)
    }
}

fn fde_start(img: &[u8], at: usize, data_base: usize, fmt: Format) -> Option<u64> {
    let mut r = Reader { img, at, fmt };
    r.fixed(4)?;
    let cie = r.fde_cie(data_base)?;
    if !cie.augmented {
        return None;
    }
    r.encoded(cie.fde_enc, data_base)
}

fn fde_pads(img: &[u8], at: usize, data_base: usize, base: u64, fmt: Format) -> Vec<LandingPad> {
    let mut r = Reader { img, at, fmt };
    let Some(len) = r.fixed(4) else {
        return Vec::new();
    };
    if len == 0 || len == 0xffff_ffff {
        return Vec::new();
    }
    let Some(cie) = r.fde_cie(data_base) else {
        return Vec::new();
    };
    if !cie.augmented || !cie.has_lsda {
        return Vec::new();
    }
    let (Some(start), Some(_range), Some(_alen)) = (
        r.encoded(cie.fde_enc, data_base),
        r.value(cie.fde_enc),
        r.uleb(),
    ) else {
        return Vec::new();
    };
    let field = r.at as u64;
    let Some(lsda) = r.encoded(cie.lsda_enc, data_base) else {
        return Vec::new();
    };
    let absent = lsda == 0 || (cie.lsda_enc & 0x70 == 0x10 && lsda == field);
    if absent {
        return Vec::new();
    }
    call_sites(img, lsda as usize, start, data_base, fmt)
        .unwrap_or_default()
        .into_iter()
        .map(|(site, len, pad)| LandingPad {
            site: base.wrapping_add(site),
            len,
            addr: base.wrapping_add(pad),
        })
        .collect()
}

/// A prel31 word at image offset `at`: the image offset it points to.
fn prel31(img: &[u8], at: usize) -> Option<usize> {
    let w = u32::from_le_bytes(img.get(at..at + 4)?.try_into().ok()?);
    let off = ((w << 1) as i32) >> 1;
    at.checked_add_signed(off as isize)
}

/// The function starts and landing pads of a 32-bit Arm EHABI index table
/// (`.ARM.exidx`) at image offset `start` and `size` bytes, in an image
/// based at `base`. Each entry is a prel31 function start and either an
/// inline unwind word (bit 31 set), `EXIDX_CANTUNWIND` (1), or a prel31
/// reference to its `.ARM.extab` entry. An entry of the generic model
/// (bit 31 clear: a prel31 personality routine) holds the unwind opcode
/// words after it, their count in the top byte of the first, and then the
/// routine's data: for `__gxx_personality_v0` the LSDA, in the
/// `.gcc_except_table` format.
pub fn arm_exidx(img: &[u8], start: usize, size: usize, base: u64) -> (Vec<u64>, Vec<LandingPad>) {
    let mut fns = Vec::new();
    let mut pads = Vec::new();
    let le = Format {
        image_base: base,
        big_endian: false,
        address_bytes: 4,
    };
    let word = |at: usize| -> Option<u32> {
        Some(u32::from_le_bytes(img.get(at..at + 4)?.try_into().ok()?))
    };
    for e in (start..start.saturating_add(size)).step_by(8) {
        let (Some(f), Some(w)) = (prel31(img, e), word(e + 4)) else {
            break;
        };
        fns.push(base.wrapping_add(f as u64));
        if w == 1 || w & 0x8000_0000 != 0 {
            continue;
        }
        let Some(tab) = prel31(img, e + 4) else {
            continue;
        };
        let Some(first) = word(tab) else { continue };
        if first & 0x8000_0000 != 0 {
            continue;
        }
        let Some(ops) = word(tab + 4) else { continue };
        let lsda = tab + 8 + 4 * (ops >> 24) as usize;
        if let Some(sites) = call_sites(img, lsda, f as u64, 0, le) {
            pads.extend(sites.into_iter().map(|(site, len, pad)| LandingPad {
                site: base.wrapping_add(site),
                len,
                addr: base.wrapping_add(pad),
            }));
        }
    }
    pads.sort();
    pads.dedup();
    (fns, pads)
}

/// The call sites of the LSDA at image offset `lsda` of a function that
/// starts at `start`, as `(site, length, pad)` with sites and pads from
/// `start` (or the LSDA's own landing-pad base); `None` when the table is
/// malformed. PE images built by GCC-compatible toolchains point at the
/// same LSDA format from their exception table's handler data.
pub fn lsda_call_sites(img: &[u8], lsda: usize, start: u64) -> Option<Vec<(u64, u64, u64)>> {
    call_sites(img, lsda, start, 0, Format::LE64)
}

fn call_sites(
    img: &[u8],
    lsda: usize,
    start: u64,
    data_base: usize,
    fmt: Format,
) -> Option<Vec<(u64, u64, u64)>> {
    let mut r = Reader { img, at: lsda, fmt };
    let lp_enc = r.u8()?;
    let lp_start = if lp_enc == 0xff {
        start
    } else {
        r.encoded(lp_enc, data_base)?
    };
    let tt_enc = r.u8()?;
    if tt_enc != 0xff {
        r.uleb()?;
    }
    let cs_enc = r.u8()?;
    let cs_len = r.uleb()? as usize;
    let end = r.at.checked_add(cs_len)?;
    let mut out = Vec::new();
    while r.at < end {
        let site = r.value(cs_enc)?;
        let len = r.value(cs_enc)?;
        let pad = r.value(cs_enc)?;
        r.uleb()?;
        if pad != 0 {
            out.push((start.wrapping_add(site), len, lp_start.wrapping_add(pad)));
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    const BE32: Format = Format {
        big_endian: true,
        address_bytes: 4,
        image_base: 0,
    };

    fn put32(v: &mut Vec<u8>, x: u32, big: bool) {
        v.extend_from_slice(&if big {
            x.to_be_bytes()
        } else {
            x.to_le_bytes()
        });
    }

    fn lsda(call_sites: &[(u8, u8, u8)]) -> Vec<u8> {
        let mut cs = Vec::new();
        for &(site, len, pad) in call_sites {
            cs.extend_from_slice(&[site, len, pad, 0]);
        }
        let mut l = vec![0xff, 0xff, 0x01, cs.len() as u8];
        l.extend(cs);
        l
    }

    /// A `zPLR` CIE at 0 and one FDE for a function at 0x1000 whose LSDA
    /// follows the records, with 1-byte uleb call-site fields, its words in
    /// big-endian order when `big`.
    fn table_in(call_sites: &[(u8, u8, u8)], big: bool) -> Vec<u8> {
        let mut t = Vec::new();
        let mut cie = Vec::new();
        put32(&mut cie, 0, big);
        cie.extend_from_slice(&[
            1, b'z', b'P', b'L', b'R', 0, 4, 0x78, 30, 7, 0x9b, 0, 0, 0, 0, 0x1b, 0x1b,
        ]);
        while cie.len() % 4 != 0 {
            cie.push(0);
        }
        put32(&mut t, cie.len() as u32, big);
        t.extend(cie);
        let fde_at = t.len();
        let lsda_field = fde_at + 4 + 4 + 4 + 4 + 1;
        let lsda_at = fde_at + 4 + 20;
        let mut fde = Vec::new();
        put32(&mut fde, (fde_at + 4) as u32, big);
        put32(&mut fde, 0x1000u32.wrapping_sub((fde_at + 8) as u32), big);
        put32(&mut fde, 0x40, big);
        fde.push(4);
        put32(&mut fde, (lsda_at - lsda_field) as u32, big);
        fde.resize(20, 0);
        put32(&mut t, fde.len() as u32, big);
        t.extend(fde);
        t.extend(lsda(call_sites));
        put32(&mut t, 0, big);
        t
    }

    fn table(call_sites: &[(u8, u8, u8)]) -> Vec<u8> {
        table_in(call_sites, false)
    }

    #[test]
    fn the_landing_pads_of_an_lsda_are_read() {
        let t = table(&[(0x10, 4, 0x30), (0x20, 8, 0), (0x24, 4, 0x34)]);
        let pads = landing_pads(&t, 0, 0x8000_0000, Format::LE64);
        assert_eq!(
            pads,
            [
                LandingPad {
                    site: 0x8000_1010,
                    len: 4,
                    addr: 0x8000_1030
                },
                LandingPad {
                    site: 0x8000_1024,
                    len: 4,
                    addr: 0x8000_1034
                },
            ]
        );
    }

    #[test]
    fn an_absolute_lsda_pointer_is_a_guest_address() {
        // A static non-PIE link writes the LSDA as `DW_EH_PE_udata4` (L = 0x03), the guest address
        // of the table, not an offset from the field.
        let mut t = table(&[(0x10, 4, 0x30)]);
        let base = 0x0100_0000u32;
        let fde_at = 4 + u32::from_le_bytes(t[..4].try_into().unwrap()) as usize;
        assert_eq!(t[23], 0x1b);
        t[23] = 0x03;
        let lsda_at = (fde_at + 4 + 20) as u32;
        t[fde_at + 17..fde_at + 21].copy_from_slice(&(base + lsda_at).to_le_bytes());
        assert_eq!(
            landing_pads(
                &t,
                0,
                u64::from(base),
                Format {
                    image_base: u64::from(base),
                    ..Format::LE64
                }
            ),
            [LandingPad {
                site: u64::from(base) + 0x1010,
                len: 4,
                addr: u64::from(base) + 0x1030
            }]
        );
    }

    #[test]
    fn a_32_bit_cie_reads_its_personality_and_lsda_as_4_byte_absolute_pointers() {
        // A static IA-32 link: personality `00` + 4 bytes, LSDA `00`, FDE `1b`; the LSDA field holds
        // the guest address.
        let mut t = Vec::new();
        let mut cie = Vec::new();
        put32(&mut cie, 0, false);
        cie.extend_from_slice(&[
            1, b'z', b'P', b'L', b'R', 0, 1, 0x7c, 8, 7, 0x00, 0x40, 0x6d, 0x03, 0x00, 0x00, 0x1b,
        ]);
        while cie.len() % 4 != 0 {
            cie.push(0);
        }
        put32(&mut t, cie.len() as u32, false);
        t.extend(cie);
        let fde_at = t.len();
        let lsda_at = fde_at + 4 + 20;
        let mut fde = Vec::new();
        put32(&mut fde, (fde_at + 4) as u32, false);
        put32(&mut fde, 0x1000u32.wrapping_sub((fde_at + 8) as u32), false);
        put32(&mut fde, 0x40, false);
        fde.push(4);
        put32(&mut fde, 0x0001_0000 + lsda_at as u32, false);
        fde.resize(20, 0);
        put32(&mut t, fde.len() as u32, false);
        t.extend(fde);
        t.extend(lsda(&[(0x10, 4, 0x30)]));
        put32(&mut t, 0, false);
        let f4 = Format {
            address_bytes: 4,
            image_base: 0x0001_0000,
            ..Format::LE64
        };
        assert!(landing_pads(&t, 0, 0x0001_0000, Format::LE64).is_empty());
        assert_eq!(
            landing_pads(&t, 0, 0x0001_0000, f4),
            [LandingPad {
                site: 0x0001_1010,
                len: 4,
                addr: 0x0001_1030
            }]
        );
        assert_eq!(fde_starts(&t, 0, f4), [0x1000]);
    }

    #[test]
    fn a_zero_lsda_field_means_no_lsda() {
        let mut t = table(&[(0x10, 4, 0x30)]);
        let fde_at = 4 + u32::from_le_bytes(t[..4].try_into().unwrap()) as usize;
        t[fde_at + 17..fde_at + 21].fill(0);
        assert!(landing_pads(&t, 0, 0x8000_0000, Format::LE64).is_empty());
        assert_eq!(fde_starts(&t, 0, Format::LE64), [0x1000]);
    }

    #[test]
    fn exact_fde_ranges_use_the_encoded_length_within_the_record() {
        for fmt in [Format::LE64, BE32] {
            let t = table_in(&[], fmt.big_endian);
            let ranges = fde_ranges(&t, 0, fmt);
            assert_eq!(ranges.len(), 1);
            assert_eq!(ranges[0], 0x1000..0x1040);
        }
        let mut t = table(&[]);
        let at = 4 + u32::from_le_bytes(t[..4].try_into().unwrap()) as usize;
        t[at..at + 4].copy_from_slice(&8u32.to_le_bytes());
        assert!(fde_ranges(&t, 0, Format::LE64).is_empty());
    }

    #[test]
    fn exact_fde_ranges_rebase_only_the_initial_location() {
        let fmt = Format {
            image_base: 0x1_0000,
            ..Format::LE64
        };
        let mut t = vec![1, 0x1b, 0xff, 0xff, 4, 0, 0, 0];
        let cie = t.len();
        t.extend_from_slice(&[12, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0x78, 16, 0, 0, 0]);
        for (addr, size) in [(0x1_0010u64, 5u64), (0x1_0040, 9), (u64::MAX, 0x1_0001)] {
            put32(&mut t, 20, false);
            let id = (t.len() - cie) as u32;
            put32(&mut t, id, false);
            t.extend_from_slice(&addr.to_le_bytes());
            t.extend_from_slice(&size.to_le_bytes());
        }
        put32(&mut t, 0, false);
        assert_eq!(fde_ranges(&t, 0, fmt), [0x10..0x15, 0x40..0x49]);
    }

    #[test]
    fn exact_fde_ranges_skip_empty_negative_and_overflowing_lengths() {
        let mut t = table(&[]);
        let at = 4 + u32::from_le_bytes(t[..4].try_into().unwrap()) as usize;
        for size in [0i32, -1] {
            t[at + 12..at + 16].copy_from_slice(&size.to_le_bytes());
            assert!(fde_ranges(&t, 0, Format::LE64).is_empty());
        }
        t[at + 8..at + 12].copy_from_slice(&(-((at + 9) as i32)).to_le_bytes());
        t[at + 12..at + 16].copy_from_slice(&1u32.to_le_bytes());
        assert!(fde_ranges(&t, 0, Format::LE64).is_empty());
    }

    #[test]
    fn the_function_starts_of_the_records_are_read() {
        let t = table(&[(0x10, 4, 0x30)]);
        assert_eq!(fde_starts(&t, 0, Format::LE64), [0x1000]);
        assert!(fde_starts(&[0, 0, 0, 0], 0, Format::LE64).is_empty());
        assert!(fde_starts(&[], 0, Format::LE64).is_empty());
    }

    #[test]
    fn a_table_with_no_lsda_gives_no_pads() {
        assert!(landing_pads(&[0, 0, 0, 0], 0, 0, Format::LE64).is_empty());
        assert!(landing_pads(&[], 0, 0, Format::LE64).is_empty());
    }

    #[test]
    fn a_big_endian_table_reads_the_same_pads_and_starts() {
        let sites = [(0x10, 4, 0x30), (0x20, 8, 0), (0x24, 4, 0x34)];
        let (le, be) = (table_in(&sites, false), table_in(&sites, true));
        assert_ne!(le, be);
        assert_eq!(
            landing_pads(&be, 0, 0x8000_0000, BE32),
            landing_pads(&le, 0, 0x8000_0000, Format::LE64)
        );
        assert_eq!(fde_starts(&be, 0, BE32), [0x1000]);
        assert!(landing_pads(&be, 0, 0x8000_0000, Format::LE64).is_empty());
    }

    /// A big-endian 32-bit table as clang emits for a static PowerPC
    /// program: a `zPLR` CIE whose personality and LSDA pointers are
    /// absolute (`DW_EH_PE_absptr`), an FDE for a function at image offset
    /// 0x1000 whose LSDA lies at image offset 0x200, the image based at
    /// 0x1_0000.
    #[test]
    fn absolute_lsda_pointers_are_addresses() {
        let base = 0x1_0000u32;
        let mut t = Vec::new();
        let mut cie = Vec::new();
        put32(&mut cie, 0, true);
        cie.extend_from_slice(&[1, b'z', b'P', b'L', b'R', 0, 4, 0x7c, 65, 7, 0x00]);
        put32(&mut cie, base + 0x900, true);
        cie.extend_from_slice(&[0x00, 0x1b]);
        while cie.len() % 4 != 0 {
            cie.push(0);
        }
        put32(&mut t, cie.len() as u32, true);
        t.extend(cie);
        let fde_at = t.len();
        let mut fde = Vec::new();
        put32(&mut fde, (fde_at + 4) as u32, true);
        put32(&mut fde, 0x1000u32.wrapping_sub((fde_at + 8) as u32), true);
        put32(&mut fde, 0x40, true);
        fde.push(4);
        put32(&mut fde, base + 0x200, true);
        put32(&mut t, fde.len() as u32, true);
        t.extend(fde);
        put32(&mut t, 0, true);
        t.resize(0x200, 0);
        t.extend(lsda(&[(0x30, 8, 0x3c)]));
        let fmt = Format {
            big_endian: true,
            address_bytes: 4,
            image_base: u64::from(base),
        };
        assert_eq!(
            landing_pads(&t, 0, u64::from(base), fmt),
            [LandingPad {
                site: 0x1_1030,
                len: 8,
                addr: 0x1_103c
            }]
        );
        assert!(
            landing_pads(&t, 0, u64::from(base), BE32).is_empty(),
            "taken as an offset it misses"
        );
    }

    #[test]
    fn arm_exidx_gives_function_starts_and_the_extab_lsda_pads() {
        let mut img = vec![0u8; 0x80];
        let put = |img: &mut Vec<u8>, at: usize, w: u32| {
            img[at..at + 4].copy_from_slice(&w.to_le_bytes())
        };
        let rel = |from: usize, to: usize| ((to as i64 - from as i64) as u32) & 0x7fff_ffff;
        put(&mut img, 0x00, rel(0x00, 0x40));
        put(&mut img, 0x04, 1);
        put(&mut img, 0x08, rel(0x08, 0x50));
        put(&mut img, 0x0c, rel(0x0c, 0x20));
        put(&mut img, 0x20, rel(0x20, 0x60));
        put(&mut img, 0x24, 0x0184_b0b0);
        put(&mut img, 0x28, 0xb0b0_b0b0);
        img[0x2c..0x34].copy_from_slice(&[0xff, 0xff, 0x01, 0x04, 0x04, 0x08, 0x10, 0x00]);
        let (fns, pads) = arm_exidx(&img, 0, 16, 0x1_0000);
        assert_eq!(fns, vec![0x1_0040, 0x1_0050]);
        assert_eq!(
            pads,
            vec![LandingPad {
                site: 0x1_0054,
                len: 8,
                addr: 0x1_0060
            }]
        );
    }

    #[test]
    fn call_sites_are_offsets_whatever_the_image_base() {
        let sites = [(0x10, 4, 0x30)];
        let le = table_in(&sites, false);
        let based = Format {
            image_base: 0x1_0000,
            ..Format::LE64
        };
        assert_eq!(
            landing_pads(&le, 0, 0x8000_0000, based),
            landing_pads(&le, 0, 0x8000_0000, Format::LE64)
        );
    }

    #[test]
    fn an_absolute_pointer_is_the_address_size() {
        let fmt = |address_bytes| Format {
            big_endian: true,
            address_bytes,
            image_base: 0,
        };
        let img = [0, 0, 0x04, 0xa5, 0x20, 0, 0x1b, 0];
        let mut r = Reader {
            img: &img,
            at: 0,
            fmt: fmt(4),
        };
        assert_eq!(r.encoded(0x00, 0), Some(0x4a5));
        assert_eq!(r.at, 4);
        let mut r = Reader {
            img: &img,
            at: 0,
            fmt: fmt(8),
        };
        assert_eq!(r.encoded(0x00, 0), Some(0x0000_04a5_2000_1b00));
        let based = Format {
            image_base: 0x400,
            ..fmt(4)
        };
        let mut r = Reader {
            img: &img,
            at: 0,
            fmt: based,
        };
        assert_eq!(
            r.encoded(0x00, 0),
            Some(0xa5),
            "an absolute pointer is an address"
        );
        let zero = [0u8; 4];
        let mut r = Reader {
            img: &zero,
            at: 0,
            fmt: based,
        };
        assert_eq!(
            r.encoded(0x00, 0),
            Some(0),
            "a zero pointer stays zero (no LSDA)"
        );
    }
}
