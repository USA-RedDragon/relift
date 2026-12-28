//! A processor's static binary: decompressed, with its autoload blocks.
//!
//! Calico's layout is defined in [`crt0.h`] and the ARM7/ARM9 bootstubs;
//! `crt0ProcessLoadList` advances the source only by initialized bytes.
//!
//! [`crt0.h`]: https://github.com/devkitPro/calico/blob/81b75e314d57ed1784545e28554e567f26f572f1/source/nds/crt0.h

use std::ops::Range;

use crate::blz;
use crate::bytes::{slice, u32_at};
use crate::error::{Error, Result};
use crate::header::Binary;
use crate::params::{self, ModuleParams};

/// Which processor a binary runs on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cpu {
    /// The ARM946E-S.
    Arm9,
    /// The ARM7TDMI.
    Arm7,
}

impl Cpu {
    /// The lowercase name used in file names: `arm9` or `arm7`.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Cpu::Arm9 => "arm9",
            Cpu::Arm7 => "arm7",
        }
    }
}

/// One autoload block: a range the start code copies to its address and
/// then follows with zeroed bss.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Autoload {
    /// The address the block loads to.
    pub addr: u32,
    /// Size of the data.
    pub size: u32,
    /// Size of the bss that follows the data.
    pub bss: u32,
    /// Where the data lies in [`StaticUnit::image`].
    pub range: Range<usize>,
}

/// A static binary as the program sees it once the start code has run its
/// decompression.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StaticUnit<'a> {
    /// The processor.
    pub cpu: Cpu,
    /// The address the binary loads to.
    pub base: u32,
    /// The entry address.
    pub entry: u32,
    /// The binary as stored in the image.
    pub raw: &'a [u8],
    /// The module parameters, when found.
    pub params: Option<ModuleParams>,
    /// Whether the static was BLZ-compressed.
    pub compressed: bool,
    /// The decompressed binary; with the compressed static end cleared, as
    /// the start code leaves it.
    pub image: Vec<u8>,
    /// The autoload blocks, in list order.
    pub autoloads: Vec<Autoload>,
    calico_twl: Option<[u32; 3]>,
}

impl<'a> StaticUnit<'a> {
    /// Load the static binary of `cpu` that `binary` describes out of
    /// the image `rom`.
    ///
    /// # Errors
    ///
    /// The binary or its parts lie outside the image, or the compressed
    /// static does not decode.
    pub fn load(rom: &'a [u8], cpu: Cpu, binary: &Binary) -> Result<StaticUnit<'a>> {
        let off = u64::from(binary.rom_offset);
        let size = u64::from(binary.size);
        let raw = slice(rom, "static binary", off, size)?;
        let footer = (cpu == Cpu::Arm9)
            .then(|| slice(rom, "static footer", off + size, params::FOOTER_LEN as u64).ok())
            .flatten();
        let params = params::find(raw, binary.ram, footer);
        let mut unit = StaticUnit {
            cpu,
            base: binary.ram,
            entry: binary.entry,
            raw,
            params,
            compressed: false,
            image: raw.to_vec(),
            autoloads: Vec::new(),
            calico_twl: None,
        };
        if let Some(p) = params {
            unit.decode(&p)?;
        } else if let Some((ntr, twl)) = calico_header(raw, cpu, binary.ram, binary.entry) {
            unit.autoloads = calico_blocks(raw, binary.ram, ntr, cpu, false)?;
            unit.calico_twl = Some(twl);
        }
        Ok(unit)
    }

    /// Whether the entry branches over a Calico startup descriptor.
    #[must_use]
    pub fn is_calico(&self) -> bool {
        self.calico_twl.is_some()
    }

    /// Decode the Calico DSi load list; its source and table live in the DSi binary.
    /// Returned ranges index the supplied DSi bytes rather than [`Self::image`].
    ///
    /// # Errors
    /// The selected Calico list or one of its ranges is malformed.
    pub fn calico_twl_blocks(&self, binary: Option<(u32, &[u8])>) -> Result<Vec<Autoload>> {
        let Some(list) = self.calico_twl.filter(|list| *list != [0; 3]) else {
            return Ok(Vec::new());
        };
        let (base, bytes) = binary.ok_or_else(|| calico_error(self.cpu, true))?;
        calico_blocks(bytes, base, list, self.cpu, true)
    }

    fn decode(&mut self, p: &ModuleParams) -> Result<()> {
        let ram = self.base;
        if p.compressed_end != 0 {
            let end = p
                .compressed_end
                .checked_sub(ram)
                .map(|e| e as usize)
                .filter(|e| *e <= self.raw.len())
                .ok_or(Error::Malformed("compressed static end outside the binary"))?;
            let mut image = blz::decompress(&self.raw[..end]).map_err(|source| Error::Blz {
                what: "static binary",
                source,
            })?;
            image.extend_from_slice(&self.raw[end..]);
            let field = p.offset + params::COMPRESSED_END;
            image
                .get_mut(field..field + 4)
                .ok_or(Error::Malformed("module parameters outside the image"))?
                .fill(0);
            self.image = image;
            self.compressed = true;
        }
        let rel = |a: u32, what: &'static str| {
            a.checked_sub(ram)
                .map(|v| v as usize)
                .ok_or(Error::Malformed(what))
        };
        let start = rel(p.autoload_start, "autoload list start below the binary")?;
        let end = rel(p.autoload_end, "autoload list end below the binary")?;
        let mut data = rel(p.autoload_data, "autoload data start below the binary")?;
        let mut at = start;
        while at < end {
            let w = |i: usize| {
                u32_at(&self.image, at + i)
                    .ok_or(Error::Malformed("autoload list outside the image"))
            };
            let (addr, size, bss) = (w(0)?, w(4)?, w(8)?);
            let range = data..data + size as usize;
            if range.end > self.image.len() {
                return Err(Error::Malformed("autoload data outside the image"));
            }
            data = range.end;
            self.autoloads.push(Autoload {
                addr,
                size,
                bss,
                range,
            });
            at += 12;
        }
        Ok(())
    }

    /// The data of autoload block `a` of this unit.
    #[must_use]
    pub fn autoload_data(&self, a: &Autoload) -> &[u8] {
        &self.image[a.range.clone()]
    }
}

fn calico_header(raw: &[u8], cpu: Cpu, base: u32, entry: u32) -> Option<([u32; 3], [u32; 3])> {
    let at = entry.checked_sub(base)? as usize;
    let (magic, size) = match cpu {
        Cpu::Arm9 => (u32::from_le_bytes(*b"MOD9"), 40),
        Cpu::Arm7 => (u32::from_le_bytes(*b"MOD7"), 32),
    };
    let branch = 0xEA00_0000 | (size / 4 - 1);
    let w = |n: usize| u32_at(raw, at.checked_add(n * 4)?);
    if entry & 3 != 0 || w(0)? != branch || w(1)? != magic || w(2)? != size << 16 | 1 {
        return None;
    }
    Some(([w(3)?, w(4)?, w(5)?], [w(6)?, w(7)?, w(8)?]))
}

fn calico_error(cpu: Cpu, twl: bool) -> Error {
    Error::Malformed(match (cpu, twl) {
        (Cpu::Arm9, false) => "Calico MOD9 NTR load list",
        (Cpu::Arm9, true) => "Calico MOD9 TWL load list",
        (Cpu::Arm7, false) => "Calico MOD7 NTR load list",
        (Cpu::Arm7, true) => "Calico MOD7 TWL load list",
    })
}

fn calico_blocks(
    bytes: &[u8],
    base: u32,
    [source, start, end]: [u32; 3],
    cpu: Cpu,
    twl: bool,
) -> Result<Vec<Autoload>> {
    let malformed = || calico_error(cpu, twl);
    let rel = |addr: u32| {
        addr.checked_sub(base)
            .map(|v| v as usize)
            .filter(|&v| v <= bytes.len() && addr & 3 == 0)
            .ok_or_else(malformed)
    };
    let start = rel(start)?;
    let end = rel(end)?;
    let mut data = rel(source)?;
    let list = bytes.get(start..end).ok_or_else(malformed)?;
    let (rows, tail) = list.as_chunks::<12>();
    if !tail.is_empty() {
        return Err(malformed());
    }
    let mut blocks = Vec::with_capacity(rows.len());
    for row in rows {
        let [addr, data_end, bss_end] = row.as_chunks::<4>().0 else {
            unreachable!("a Calico row contains three words");
        };
        let (addr, data_end, bss_end) = (
            u32::from_le_bytes(*addr),
            u32::from_le_bytes(*data_end),
            u32::from_le_bytes(*bss_end),
        );
        if (addr | data_end | bss_end) & 3 != 0 {
            return Err(malformed());
        }
        let size = data_end.checked_sub(addr).ok_or_else(malformed)?;
        let bss = bss_end.checked_sub(data_end).ok_or_else(malformed)?;
        let next = data.checked_add(size as usize).ok_or_else(malformed)?;
        if next > bytes.len() || (data < next && start < next && data < end) {
            return Err(malformed());
        }
        blocks.push(Autoload {
            addr,
            size,
            bss,
            range: data..next,
        });
        data = next;
    }
    Ok(blocks)
}
