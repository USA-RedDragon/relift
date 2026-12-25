//! Snapshots: Spectrum `.z80` and `.sna` through the `format198x` crates,
//! CPC `.sna` (versions 1 to 3) read here, all mapped into one neutral
//! [`State`].
//!
//! RAM is a list of 16 KiB [`Bank`]s. On a Spectrum the bank number is the
//! 128K RAM bank (0 to 7); a 48K image holds banks 5, 2 and 0, the three
//! that sit at `$4000`, `$8000` and `$C000`. On a CPC the banks are the
//! memory dump in order, 16 KiB each, four per 64 KiB block. A 48K `.sna`
//! carries its PC on the stack: [`State`] holds the PC popped, and the SP
//! after the pop. The CPC `.sna` reader follows the CPCWiki page "Format:SNA
//! snapshot file format" (the CPCEMU format by Marco Vieth, version 3 by
//! Ulrich Doewich, Martin Korth, Richard Wilson and Kevin Thacker). CPC Plus
//! snapshots (a `CPC+` chunk or a Plus type byte) are refused as
//! unsupported.

use format198x_sinclair_zx_spectrum_sna as sna;
use format198x_sinclair_zx_spectrum_z80 as z80;

use crate::error::{Error, Result};
use crate::machine::Machine;

/// Bytes in one RAM bank.
pub const BANK_LEN: usize = 0x4000;
/// Bytes of the CPC `.sna` header.
pub const CPC_HEADER_LEN: usize = 0x100;

/// Which file the state came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnapshotKind {
    /// A `.z80` file of version 1, 2 or 3.
    Z80(u8),
    /// A 48K Spectrum `.sna`.
    Sna48,
    /// A 128K Spectrum `.sna`.
    Sna128,
    /// A CPC `.sna` of version 1, 2 or 3.
    CpcSna(u8),
}

/// The Z80 register file.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Registers {
    /// AF.
    pub af: u16,
    /// BC.
    pub bc: u16,
    /// DE.
    pub de: u16,
    /// HL.
    pub hl: u16,
    /// AF'.
    pub af_alt: u16,
    /// BC'.
    pub bc_alt: u16,
    /// DE'.
    pub de_alt: u16,
    /// HL'.
    pub hl_alt: u16,
    /// IX.
    pub ix: u16,
    /// IY.
    pub iy: u16,
    /// SP.
    pub sp: u16,
    /// PC.
    pub pc: u16,
    /// Interrupt vector.
    pub i: u8,
    /// Refresh.
    pub r: u8,
    /// IFF1.
    pub iff1: bool,
    /// IFF2.
    pub iff2: bool,
    /// Interrupt mode, 0 to 2.
    pub im: u8,
}

/// The sound chip's registers.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Ay {
    /// The sixteen registers.
    pub regs: [u8; 16],
    /// The selected register.
    pub selected: u8,
}

/// One 16 KiB RAM bank.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bank {
    /// The bank number, as the module doc says.
    pub index: u8,
    /// Its 16384 bytes.
    pub data: Vec<u8>,
}

/// The CPC state a CPC `.sna` carries.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CpcState {
    /// Snapshot version, 1 to 3.
    pub version: u8,
    /// Gate array: the selected pen.
    pub ga_pen: u8,
    /// Gate array: palette of pens 0 to 15 then the border, hardware codes.
    pub ga_palette: [u8; 17],
    /// Gate array: the last multi-configuration write (mode, ROM enables).
    pub ga_multi: u8,
    /// The RAM configuration write.
    pub ram_config: u8,
    /// CRTC: the selected register.
    pub crtc_selected: u8,
    /// CRTC: registers 0 to 17.
    pub crtc_regs: [u8; 18],
    /// The upper ROM number last selected.
    pub upper_rom: u8,
    /// PPI ports A, B, C and the control byte.
    pub ppi: [u8; 4],
    /// The CPC type byte of version 2 and 3 (0 464, 1 664, 2 6128).
    pub cpc_type: Option<u8>,
    /// Version 2: the interrupt number within the frame.
    pub interrupt_number: u8,
    /// Version 2: the six multimode bytes.
    pub multimode: [u8; 6],
    /// Version 3 fields, when present.
    pub v3: Option<CpcV3>,
    /// Names of the chunks after the memory dump, in order.
    pub chunks: Vec<String>,
}

/// The fields version 3 adds.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CpcV3 {
    /// Floppy motor on.
    pub fdd_motor: bool,
    /// Floppy physical track.
    pub fdd_track: u8,
    /// Printer data and strobe register.
    pub printer: u8,
    /// CRTC type, 0 to 4.
    pub crtc_type: u8,
    /// CRTC horizontal character counter.
    pub crtc_hcc: u8,
    /// CRTC character-line counter.
    pub crtc_line: u8,
    /// CRTC raster-line counter.
    pub crtc_raster: u8,
    /// CRTC vertical total adjust counter.
    pub crtc_vta: u8,
    /// CRTC horizontal sync width counter.
    pub crtc_hsw: u8,
    /// CRTC vertical sync width counter.
    pub crtc_vsw: u8,
    /// CRTC state flags.
    pub crtc_flags: u16,
    /// Gate array vsync delay counter.
    pub ga_vsync_delay: u8,
    /// Gate array interrupt scanline counter.
    pub ga_int_counter: u8,
    /// An interrupt request is pending.
    pub int_request: bool,
}

/// A snapshot in neutral form.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    /// The file it came from.
    pub kind: SnapshotKind,
    /// The machine it was taken on.
    pub machine: Machine,
    /// The Z80 registers.
    pub regs: Registers,
    /// The border colour (Spectrum; 0 on a CPC).
    pub border: u8,
    /// Port `$7FFD` (Spectrum 128K and later).
    pub port_7ffd: Option<u8>,
    /// Port `$1FFD` (Spectrum +3).
    pub port_1ffd: Option<u8>,
    /// The sound chip: the 128K family and the CPC.
    pub ay: Option<Ay>,
    /// The RAM banks present.
    pub banks: Vec<Bank>,
    /// CPC hardware state.
    pub cpc: Option<CpcState>,
}

impl State {
    /// A bank by number.
    #[must_use]
    pub fn bank(&self, index: u8) -> Option<&Bank> {
        self.banks.iter().find(|b| b.index == index)
    }

    /// The total RAM bytes held.
    #[must_use]
    pub fn ram_len(&self) -> usize {
        self.banks.iter().map(|b| b.data.len()).sum()
    }
}

fn spectrum_machine(m: z80::Machine) -> Result<Machine> {
    match m {
        z80::Machine::Spectrum16K | z80::Machine::Spectrum48K | z80::Machine::SamRam => {
            Ok(Machine::Zx48)
        }
        z80::Machine::Spectrum128K => Ok(Machine::Zx128),
        z80::Machine::SpectrumPlus2 => Ok(Machine::ZxPlus2),
        z80::Machine::SpectrumPlus2A | z80::Machine::SpectrumPlus3 => Ok(Machine::ZxPlus3),
        other => Err(Error::Unsupported(format!(
            ".z80 hardware {other:?} is not a machine of this guest"
        ))),
    }
}

/// Read a `.z80` file.
///
/// # Errors
///
/// The file is damaged, or was taken on a machine outside the seven.
pub fn from_z80(bytes: &[u8]) -> Result<State> {
    let z = z80::Z80Snapshot::parse(bytes).map_err(|e| Error::malformed(e.to_string()))?;
    let machine = spectrum_machine(z.machine())?;
    let r = z.registers;
    let version = match z.version {
        z80::Version::V1 => 1,
        z80::Version::V2 => 2,
        _ => 3,
    };
    let big = machine != Machine::Zx48;
    let mut banks = Vec::new();
    for (page, data) in &z.pages {
        let index = if big {
            match page {
                3..=10 => page - 3,
                _ => continue,
            }
        } else {
            match page {
                8 => 5,
                4 => 2,
                5 => 0,
                _ => continue,
            }
        };
        banks.push(Bank {
            index,
            data: data.clone(),
        });
    }
    banks.sort_by_key(|b| b.index);
    let ay_flag = z.extension.get(3).is_some_and(|f| f & 0x04 != 0);
    let ay = if big || ay_flag {
        z.ay_registers().map(|regs| Ay {
            regs,
            selected: z.ay_register().unwrap_or(0),
        })
    } else {
        None
    };
    Ok(State {
        kind: SnapshotKind::Z80(version),
        machine,
        regs: Registers {
            af: r.af,
            bc: r.bc,
            de: r.de,
            hl: r.hl,
            af_alt: r.af_alt,
            bc_alt: r.bc_alt,
            de_alt: r.de_alt,
            hl_alt: r.hl_alt,
            ix: r.ix,
            iy: r.iy,
            sp: r.sp,
            pc: r.pc,
            i: r.i,
            r: r.r,
            iff1: r.iff1,
            iff2: r.iff2,
            im: r.im,
        },
        border: z.border,
        port_7ffd: if big { z.port_7ffd() } else { None },
        port_1ffd: if machine == Machine::ZxPlus3 {
            z.port_1ffd()
        } else {
            None
        },
        ay,
        banks,
        cpc: None,
    })
}

/// Read a Spectrum `.sna` file (48K, or 128K when the file is longer).
///
/// # Errors
///
/// The file is damaged, or a 48K file's SP does not point into RAM.
pub fn from_sna(bytes: &[u8]) -> Result<State> {
    let s = sna::Sna::parse(bytes).map_err(|e| Error::malformed(e.to_string()))?;
    let r = s.registers;
    let pc = s
        .pc()
        .ok_or_else(|| Error::malformed("a 48K .sna has its SP outside RAM"))?;
    let big = s.extension.is_some();
    let sp = if big { r.sp } else { r.sp.wrapping_add(2) };
    let mut banks = Vec::new();
    if s.extension.is_some() {
        for index in 0u8..8 {
            if let Some(b) = s.bank(index) {
                banks.push(Bank {
                    index,
                    data: b.to_vec(),
                });
            }
        }
    } else {
        for (n, index) in [5u8, 2, 0].into_iter().enumerate() {
            banks.push(Bank {
                index,
                data: s.ram[n * BANK_LEN..(n + 1) * BANK_LEN].to_vec(),
            });
        }
        banks.sort_by_key(|b| b.index);
    }
    Ok(State {
        kind: if big {
            SnapshotKind::Sna128
        } else {
            SnapshotKind::Sna48
        },
        machine: if big { Machine::Zx128 } else { Machine::Zx48 },
        regs: Registers {
            af: r.af,
            bc: r.bc,
            de: r.de,
            hl: r.hl,
            af_alt: r.af_alt,
            bc_alt: r.bc_alt,
            de_alt: r.de_alt,
            hl_alt: r.hl_alt,
            ix: r.ix,
            iy: r.iy,
            sp,
            pc,
            i: r.i,
            r: r.r,
            iff1: r.iff2,
            iff2: r.iff2,
            im: r.im,
        },
        border: s.border,
        port_7ffd: s.extension.as_ref().map(|e| e.port_7ffd),
        port_1ffd: None,
        ay: None,
        banks,
        cpc: None,
    })
}

/// Undo the CPC `.sna` run-length coding: `E5 n b` is `n` copies of `b`,
/// `E5 00` is a literal `E5`.
///
/// # Errors
///
/// A run is cut short, or the result is longer than `limit`.
pub fn unrle_cpc(data: &[u8], limit: usize) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < data.len() {
        let b = data[i];
        i += 1;
        if b != 0xE5 {
            out.push(b);
        } else {
            let n = *data
                .get(i)
                .ok_or_else(|| Error::malformed("a CPC .sna run is cut short"))?;
            i += 1;
            if n == 0 {
                out.push(0xE5);
            } else {
                let v = *data
                    .get(i)
                    .ok_or_else(|| Error::malformed("a CPC .sna run is cut short"))?;
                i += 1;
                out.resize(out.len() + usize::from(n), v);
            }
        }
        if out.len() > limit {
            return Err(Error::Compression(
                "a CPC .sna chunk inflates past its size".into(),
            ));
        }
    }
    Ok(out)
}

fn cpc_machine(version: u8, cpc_type: u8, dump_kb: usize) -> Result<Machine> {
    if version == 1 {
        return Ok(if dump_kb >= 128 {
            Machine::Cpc6128
        } else {
            Machine::Cpc464
        });
    }
    match cpc_type {
        0 => Ok(Machine::Cpc464),
        1 => Ok(Machine::Cpc664),
        2 => Ok(Machine::Cpc6128),
        3 => Ok(if dump_kb >= 128 {
            Machine::Cpc6128
        } else {
            Machine::Cpc464
        }),
        t => Err(Error::Unsupported(format!(
            "CPC .sna type {t} (a CPC Plus or GX4000)"
        ))),
    }
}

/// Read a CPC `.sna` file.
///
/// # Errors
///
/// The signature or version is wrong, the memory dump or a chunk is cut
/// short, or the file is a CPC Plus snapshot.
pub fn from_cpc_sna(bytes: &[u8]) -> Result<State> {
    if bytes.len() < CPC_HEADER_LEN {
        return Err(Error::TooShort(bytes.len()));
    }
    if &bytes[..8] != b"MV - SNA" {
        return Err(Error::malformed("no `MV - SNA` signature"));
    }
    let h = bytes;
    let version = h[0x10];
    if !(1..=3).contains(&version) {
        return Err(Error::Unsupported(format!("CPC .sna version {version}")));
    }
    let w = |at: usize| u16::from_le_bytes([h[at], h[at + 1]]);
    let pair = |hi: usize, lo: usize| u16::from(h[hi]) << 8 | u16::from(h[lo]);
    let dump_kb = usize::from(w(0x6b));
    let cpc_type = (version >= 2).then_some(h[0x6d]);
    let machine = cpc_machine(version, h[0x6d], dump_kb)?;
    let mut ga_palette = [0u8; 17];
    ga_palette.copy_from_slice(&h[0x2f..0x40]);
    let mut crtc_regs = [0u8; 18];
    crtc_regs.copy_from_slice(&h[0x43..0x55]);
    let mut psg = [0u8; 16];
    psg.copy_from_slice(&h[0x5b..0x6b]);
    let mut multimode = [0u8; 6];
    multimode.copy_from_slice(&h[0x6f..0x75]);
    let dump_len = dump_kb * 1024;
    let end = CPC_HEADER_LEN
        .checked_add(dump_len)
        .ok_or(Error::TooLarge)?;
    let dump = bytes
        .get(CPC_HEADER_LEN..end)
        .ok_or_else(|| Error::malformed("the memory dump is cut short"))?;
    let mut mem: Vec<Option<Vec<u8>>> = vec![None; 9];
    for (k, block) in dump.chunks(0x10000).enumerate() {
        if k < 9 {
            mem[k] = Some(block.to_vec());
        }
    }
    let mut chunks = Vec::new();
    if version == 3 {
        let mut at = end;
        while at < bytes.len() {
            let head = bytes
                .get(at..at + 8)
                .ok_or_else(|| Error::malformed("a chunk header is cut short"))?;
            let name = String::from_utf8_lossy(&head[..4]).into_owned();
            let len = u32::from_le_bytes([head[4], head[5], head[6], head[7]]) as usize;
            let body = bytes
                .get(at + 8..at + 8 + len)
                .ok_or_else(|| Error::malformed(format!("chunk {name} is cut short")))?;
            at += 8 + len;
            if name == "CPC+" {
                return Err(Error::Unsupported(
                    "a CPC Plus snapshot (CPC+ chunk)".into(),
                ));
            }
            if let Some(n) = name
                .strip_prefix("MEM")
                .and_then(|s| s.parse::<usize>().ok())
                && n <= 8
            {
                let raw = unrle_cpc(body, 0x10000)?;
                if raw.len() != 0x10000 {
                    return Err(Error::malformed(format!(
                        "chunk {name} inflates to {} bytes, not 65536",
                        raw.len()
                    )));
                }
                mem[n] = Some(raw);
            }
            chunks.push(name);
        }
    }
    let mut banks = Vec::new();
    for (k, block) in mem.iter().enumerate() {
        if let Some(b) = block {
            for (q, part) in b.chunks(BANK_LEN).enumerate() {
                if part.len() == BANK_LEN {
                    banks.push(Bank {
                        index: (k * 4 + q) as u8,
                        data: part.to_vec(),
                    });
                }
            }
        }
    }
    let v3 = (version == 3).then(|| CpcV3 {
        fdd_motor: h[0x9c] != 0,
        fdd_track: h[0x9d],
        printer: h[0xa1],
        crtc_type: h[0xa4],
        crtc_hcc: h[0xa9],
        crtc_line: h[0xab],
        crtc_raster: h[0xac],
        crtc_vta: h[0xad],
        crtc_hsw: h[0xae],
        crtc_vsw: h[0xaf],
        crtc_flags: w(0xb0),
        ga_vsync_delay: h[0xb2],
        ga_int_counter: h[0xb3],
        int_request: h[0xb4] != 0,
    });
    Ok(State {
        kind: SnapshotKind::CpcSna(version),
        machine,
        regs: Registers {
            af: pair(0x12, 0x11),
            bc: pair(0x14, 0x13),
            de: pair(0x16, 0x15),
            hl: pair(0x18, 0x17),
            af_alt: pair(0x27, 0x26),
            bc_alt: pair(0x29, 0x28),
            de_alt: pair(0x2b, 0x2a),
            hl_alt: pair(0x2d, 0x2c),
            ix: w(0x1d),
            iy: w(0x1f),
            sp: w(0x21),
            pc: w(0x23),
            i: h[0x1a],
            r: h[0x19],
            iff1: h[0x1b] & 1 != 0,
            iff2: h[0x1c] & 1 != 0,
            im: h[0x25],
        },
        border: 0,
        port_7ffd: None,
        port_1ffd: None,
        ay: Some(Ay {
            regs: psg,
            selected: h[0x5a],
        }),
        banks,
        cpc: Some(CpcState {
            version,
            ga_pen: h[0x2e],
            ga_palette,
            ga_multi: h[0x40],
            ram_config: h[0x41],
            crtc_selected: h[0x42],
            crtc_regs,
            upper_rom: h[0x55],
            ppi: [h[0x56], h[0x57], h[0x58], h[0x59]],
            cpc_type,
            interrupt_number: if version >= 2 { h[0x6e] } else { 0 },
            multimode: if version >= 2 { multimode } else { [0; 6] },
            v3,
            chunks,
        }),
    })
}
