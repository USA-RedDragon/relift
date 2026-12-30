//! Executable headers found on a Towns disc: DOS MZ, Phar Lap `MP` (the
//! simple flat format of old `.EXP` files), Phar Lap `P3` (the extended
//! format of 386|DOS-Extender and RUN386 programs) and `.COM` by name.
//!
//! The `MP` and `P3` layouts are those of Open Watcom's `exephar.h`
//! (Watcom-1.0 license, commit 96b007f0), used for field offsets and sizes. A
//! Phar Lap program bound to a DOS stub is an MZ file whose DOS image is
//! followed by an `MP` or `P3` header; [`MzHeader::extender`] reports it.
//! Offsets inside an extender header are relative to its own signature.
//!
//! Every parser works on a byte slice, checks every length before it reads,
//! and returns an error rather than panicking.

use crate::error::{Error, Result};

/// The MZ signature.
pub const MZ: &[u8; 2] = b"MZ";
/// The alternate MZ signature some DOS loaders accept.
pub const ZM: &[u8; 2] = b"ZM";
/// The Phar Lap simple-format signature.
pub const MP: &[u8; 2] = b"MP";
/// The Phar Lap extended-format signature.
pub const P3: &[u8; 2] = b"P3";
/// The run-time parameter block signature.
pub const DX: &[u8; 2] = b"DX";
/// The bytes of an MZ header before the relocation table.
pub const MZ_FIXED: usize = 0x1C;
/// The bytes of a Phar Lap `MP` header.
pub const MP_SIZE: usize = 0x1E;
/// The bytes of a Phar Lap `P3` header.
pub const P3_SIZE: usize = 0x80;
/// The bytes of the run-time parameter block.
pub const RTP_SIZE: usize = 0x18;
/// The largest `.COM` file: a segment less the PSP and a stack margin.
pub const COM_MAX: u64 = 0xFF00;
const MAX_RELOCS: usize = 65535;

fn trunc(what: &'static str, needed: usize, have: usize) -> Error {
    Error::Truncated { what, needed, have }
}

fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}

fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

/// A DOS MZ header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MzHeader {
    /// Bytes in the last 512-byte page (0 means the page is full).
    pub e_cblp: u16,
    /// Pages in the file.
    pub e_cp: u16,
    /// Relocation items.
    pub e_crlc: u16,
    /// Header size in 16-byte paragraphs.
    pub e_cparhdr: u16,
    /// Minimum extra paragraphs.
    pub e_minalloc: u16,
    /// Maximum extra paragraphs.
    pub e_maxalloc: u16,
    /// Initial SS, relative to the load segment.
    pub ss: u16,
    /// Initial SP.
    pub sp: u16,
    /// The checksum word.
    pub checksum: u16,
    /// Initial IP.
    pub ip: u16,
    /// Initial CS, relative to the load segment.
    pub cs: u16,
    /// The offset of the relocation table.
    pub e_lfarlc: u16,
    /// The overlay number.
    pub e_ovno: u16,
    /// The relocation items as `(offset, segment)`.
    pub relocs: Vec<(u16, u16)>,
    /// The Phar Lap header that follows the DOS image, when there is one.
    pub extender: Option<Box<Executable>>,
    /// The file offset the extender header starts at.
    pub extender_offset: u64,
}

impl MzHeader {
    /// The bytes of the header, relocation table included.
    pub fn header_bytes(&self) -> u32 {
        u32::from(self.e_cparhdr) * 16
    }

    /// The bytes of the DOS image the header states (header included).
    pub fn image_size(&self) -> u32 {
        let pages = u32::from(self.e_cp);
        if self.e_cblp == 0 {
            pages * 512
        } else {
            pages.saturating_sub(1) * 512 + u32::from(self.e_cblp)
        }
    }

    /// The load module bytes: the image after the header.
    pub fn load_size(&self) -> u32 {
        self.image_size().saturating_sub(self.header_bytes())
    }

    /// The start address as the program sees it: `(CS, IP)`.
    pub fn entry(&self) -> (u16, u16) {
        (self.cs, self.ip)
    }

    /// The initial stack as `(SS, SP)`.
    pub fn stack(&self) -> (u16, u16) {
        (self.ss, self.sp)
    }

    /// Parse the header at the start of `b`; `b` should hold the whole
    /// header (`e_cparhdr` paragraphs), and the table read stops at its end.
    ///
    /// # Errors
    ///
    /// The signature is wrong, the header is shorter than its fixed part,
    /// states fewer paragraphs than the fixed part, or its relocation table
    /// lies outside the header.
    pub fn parse(b: &[u8]) -> Result<MzHeader> {
        if b.len() < MZ_FIXED {
            return Err(trunc("MZ header", MZ_FIXED, b.len()));
        }
        if &b[..2] != MZ && &b[..2] != ZM {
            return Err(Error::BadField {
                field: "MZ signature",
                reason: "not MZ or ZM".to_owned(),
            });
        }
        let mut h = MzHeader {
            e_cblp: u16_at(b, 2),
            e_cp: u16_at(b, 4),
            e_crlc: u16_at(b, 6),
            e_cparhdr: u16_at(b, 8),
            e_minalloc: u16_at(b, 10),
            e_maxalloc: u16_at(b, 12),
            ss: u16_at(b, 14),
            sp: u16_at(b, 16),
            checksum: u16_at(b, 18),
            ip: u16_at(b, 20),
            cs: u16_at(b, 22),
            e_lfarlc: u16_at(b, 24),
            e_ovno: u16_at(b, 26),
            relocs: Vec::new(),
            extender: None,
            extender_offset: 0,
        };
        if h.e_cblp > 511 {
            return Err(Error::BadField {
                field: "e_cblp",
                reason: format!("{} bytes in the last page", h.e_cblp),
            });
        }
        if h.header_bytes() < MZ_FIXED as u32 {
            return Err(Error::BadField {
                field: "e_cparhdr",
                reason: format!("{} paragraphs is less than the fixed header", h.e_cparhdr),
            });
        }
        if h.e_crlc > 0 {
            let at = usize::from(h.e_lfarlc);
            let need = at + usize::from(h.e_crlc) * 4;
            if at < MZ_FIXED || need > b.len().min(h.header_bytes() as usize) {
                return Err(Error::BadField {
                    field: "e_lfarlc",
                    reason: format!(
                        "the relocation table ({} items at {at:#x}) is outside the header",
                        h.e_crlc
                    ),
                });
            }
            h.relocs = (0..usize::from(h.e_crlc).min(MAX_RELOCS))
                .map(|i| (u16_at(b, at + i * 4), u16_at(b, at + i * 4 + 2)))
                .collect();
        }
        Ok(h)
    }
}

/// A Phar Lap `MP` header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MpHeader {
    /// Initial instruction and stack pointers are relative to the flat image.
    pub eip: u32,
    /// Initial stack pointer.
    pub esp: u32,
    /// Minimum and maximum extra memory, in 4 KiB pages.
    pub data_pages: (u16, u16),
    /// Size of the prefix, in 16-byte units.
    pub paragraphs: u16,
    /// Number of 512-byte pages, including any final partial page.
    pub pages: u16,
    /// Bytes used on the final page, or zero for a full page.
    pub tail: u16,
    /// Count and byte offset of relocation records.
    pub relocations: (u16, u16),
    /// Checksum stored in the header.
    pub checksum: u16,
    /// Overlay number and trailing format word.
    pub trailer: (u16, u16),
}

impl MpHeader {
    /// The bytes of the header.
    pub fn header_bytes(&self) -> u32 {
        u32::from(self.paragraphs) * 16
    }

    /// The bytes of the file the header states.
    pub fn image_size(&self) -> u32 {
        let pages = u32::from(self.pages);
        if self.tail == 0 {
            pages * 512
        } else {
            pages.saturating_sub(1) * 512 + u32::from(self.tail)
        }
    }

    /// The load image: the bytes after the header.
    pub fn load_size(&self) -> u32 {
        self.image_size().saturating_sub(self.header_bytes())
    }

    /// Parse the header at the start of `b`.
    ///
    /// # Errors
    ///
    /// The header is truncated, the signature is not `MP`, or the header
    /// size is smaller than the fixed part.
    pub fn parse(b: &[u8]) -> Result<MpHeader> {
        if b.len() < MP_SIZE {
            return Err(trunc("MP header", MP_SIZE, b.len()));
        }
        if &b[..2] != MP {
            return Err(Error::BadField {
                field: "MP signature",
                reason: "not MP".to_owned(),
            });
        }
        let h = MpHeader {
            eip: u32_at(b, 20),
            esp: u32_at(b, 14),
            data_pages: (u16_at(b, 10), u16_at(b, 12)),
            paragraphs: u16_at(b, 8),
            pages: u16_at(b, 4),
            tail: u16_at(b, 2),
            relocations: (u16_at(b, 6), u16_at(b, 24)),
            checksum: u16_at(b, 18),
            trailer: (u16_at(b, 26), u16_at(b, 28)),
        };
        if h.tail > 511 {
            return Err(Error::BadField {
                field: "mod_size",
                reason: format!("{} bytes in the last page", h.tail),
            });
        }
        if h.header_bytes() < MP_SIZE as u32 {
            return Err(Error::BadField {
                field: "hdr_size",
                reason: format!("{} paragraphs is less than the fixed header", h.paragraphs),
            });
        }
        Ok(h)
    }
}

/// An offset and a size of a P3 table.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Span {
    /// The byte offset.
    pub offset: u32,
    /// The byte size.
    pub size: u32,
}

impl Span {
    fn read(b: &[u8], at: usize) -> Span {
        Span {
            offset: u32_at(b, at),
            size: u32_at(b, at + 4),
        }
    }

    fn end(self) -> u64 {
        u64::from(self.offset) + u64::from(self.size)
    }
}

/// The run-time parameter block of a P3 file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rtp {
    /// Requested number of interrupt stacks and bytes per stack.
    pub stacks: (u16, u16),
    /// Call buffer count.
    pub buffers: u16,
    /// Minimum and maximum real-mode allocation in paragraphs.
    pub paragraphs: (u16, u16),
    /// Minimum and maximum interrupt buffer size in KiB.
    pub buffer_kib: (u16, u16),
    /// Real-mode break address.
    pub break_address: u32,
    /// Extender options and privilege word.
    pub options: (u16, u16),
}

impl Rtp {
    /// Parse a block at the start of `b`.
    ///
    /// # Errors
    ///
    /// The block is truncated or its signature is not `DX`.
    pub fn parse(b: &[u8]) -> Result<Rtp> {
        if b.len() < RTP_SIZE {
            return Err(trunc("run-time parameter block", RTP_SIZE, b.len()));
        }
        if &b[..2] != DX {
            return Err(Error::BadField {
                field: "run-time parameter block signature",
                reason: "not DX".to_owned(),
            });
        }
        Ok(Rtp {
            stacks: (u16_at(b, 10), u16_at(b, 12)),
            buffers: u16_at(b, 18),
            paragraphs: (u16_at(b, 2), u16_at(b, 4)),
            buffer_kib: (u16_at(b, 6), u16_at(b, 8)),
            break_address: u32_at(b, 14),
            options: (u16_at(b, 20), u16_at(b, 22)),
        })
    }
}

/// A Phar Lap `P3` header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct P3Header {
    /// 1 for flat, 2 for segmented.
    pub format_level: u16,
    /// The header size in bytes.
    pub header_size: u16,
    /// The file size in bytes.
    pub file_size: u32,
    /// The checksum word.
    pub checksum: u16,
    /// The run-time parameter block.
    pub rtp: Span,
    /// The relocation table.
    pub reloc: Span,
    /// The segment information table.
    pub sit: Span,
    /// The bytes of one segment information entry.
    pub sit_entry_size: u16,
    /// The load image.
    pub load: Span,
    /// The symbol table.
    pub sym: Span,
    /// The GDT, in the load image.
    pub gdt: Span,
    /// The LDT, in the load image.
    pub ldt: Span,
    /// The IDT, in the load image.
    pub idt: Span,
    /// The TSS, in the load image.
    pub tss: Span,
    /// The minimum extra bytes to allocate.
    pub min_extra: u32,
    /// The maximum extra bytes to allocate.
    pub max_extra: u32,
    /// The offset of the program image.
    pub image_offset: u32,
    /// Initial ESP.
    pub esp: u32,
    /// Initial SS.
    pub ss: u16,
    /// Initial EIP.
    pub eip: u32,
    /// Initial CS.
    pub cs: u16,
    /// The LDT selector.
    pub ldt_selector: u16,
    /// The TSS selector.
    pub tss_selector: u16,
    /// The load image flags; bit 0 marks a packed image.
    pub flags: u16,
    /// The load image memory requirement in bytes.
    pub mem_req: u32,
    /// The initial stack size in bytes.
    pub stack_size: u32,
    /// The run-time parameter block, when it is present and well formed.
    pub rtp_block: Option<Rtp>,
}

impl P3Header {
    /// Whether the load image is packed.
    pub fn is_packed(&self) -> bool {
        self.flags & 1 != 0
    }

    /// Whether the format level is flat.
    pub fn is_flat(&self) -> bool {
        self.format_level == 1
    }

    /// Parse the header at the start of `b`; the run-time parameter block
    /// is read when it lies inside `b`.
    ///
    /// # Errors
    ///
    /// The header is truncated, the signature is not `P3`, the format level
    /// is neither 1 nor 2, or the header size is smaller than 0x80.
    pub fn parse(b: &[u8]) -> Result<P3Header> {
        if b.len() < P3_SIZE {
            return Err(trunc("P3 header", P3_SIZE, b.len()));
        }
        if &b[..2] != P3 {
            return Err(Error::BadField {
                field: "P3 signature",
                reason: "not P3".to_owned(),
            });
        }
        let mut h = P3Header {
            format_level: u16_at(b, 0x02),
            header_size: u16_at(b, 0x04),
            file_size: u32_at(b, 0x06),
            checksum: u16_at(b, 0x0A),
            rtp: Span::read(b, 0x0C),
            reloc: Span::read(b, 0x14),
            sit: Span::read(b, 0x1C),
            sit_entry_size: u16_at(b, 0x24),
            load: Span::read(b, 0x26),
            sym: Span::read(b, 0x2E),
            gdt: Span::read(b, 0x36),
            ldt: Span::read(b, 0x3E),
            idt: Span::read(b, 0x46),
            tss: Span::read(b, 0x4E),
            min_extra: u32_at(b, 0x56),
            max_extra: u32_at(b, 0x5A),
            image_offset: u32_at(b, 0x5E),
            esp: u32_at(b, 0x62),
            ss: u16_at(b, 0x66),
            eip: u32_at(b, 0x68),
            cs: u16_at(b, 0x6C),
            ldt_selector: u16_at(b, 0x6E),
            tss_selector: u16_at(b, 0x70),
            flags: u16_at(b, 0x72),
            mem_req: u32_at(b, 0x74),
            stack_size: u32_at(b, 0x7C),
            rtp_block: None,
        };
        if !(1..=2).contains(&h.format_level) {
            return Err(Error::BadField {
                field: "format level",
                reason: format!("{}, expected 1 (flat) or 2 (segmented)", h.format_level),
            });
        }
        if usize::from(h.header_size) < P3_SIZE {
            return Err(Error::BadField {
                field: "header size",
                reason: format!("{} bytes is less than {P3_SIZE}", h.header_size),
            });
        }
        let r = h.rtp;
        if r.size as usize >= RTP_SIZE
            && let Some(block) = usize::try_from(r.offset)
                .ok()
                .and_then(|o| b.get(o..o.checked_add(RTP_SIZE)?))
        {
            h.rtp_block = Rtp::parse(block).ok();
        }
        Ok(h)
    }

    /// Check that every table lies inside a file of `len` bytes.
    ///
    /// # Errors
    ///
    /// The load image, the relocation table, the symbol table or the
    /// run-time parameter block extends past the file, or the load image
    /// starts inside the header.
    pub fn check_extents(&self, len: u64) -> Result<()> {
        let tables = [
            ("run-time parameter block", self.rtp),
            ("relocation table", self.reloc),
            ("segment information table", self.sit),
            ("load image", self.load),
            ("symbol table", self.sym),
        ];
        for (name, s) in tables {
            if s.size != 0 && s.end() > len {
                return Err(Error::BadField {
                    field: "P3 table",
                    reason: format!("the {name} ends at {}, past the {len}-byte file", s.end()),
                });
            }
        }
        if self.load.size != 0 && u64::from(self.load.offset) < u64::from(self.header_size) {
            return Err(Error::BadField {
                field: "load image offset",
                reason: "the load image starts inside the header".to_owned(),
            });
        }
        Ok(())
    }
}

/// An executable of any of the kinds a Towns disc holds.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Executable {
    /// A DOS MZ executable, possibly with a Phar Lap header behind it.
    Mz(MzHeader),
    /// A Phar Lap simple-format executable.
    Mp(MpHeader),
    /// A Phar Lap extended-format executable.
    P3(P3Header),
    /// A `.COM` file: the size only.
    Com(u64),
}

impl Executable {
    /// A short name of the kind.
    pub fn kind(&self) -> &'static str {
        match self {
            Executable::Mz(m) => match m.extender.as_deref() {
                Some(Executable::P3(_)) => "mz+p3",
                Some(Executable::Mp(_)) => "mz+mp",
                _ => "mz",
            },
            Executable::Mp(_) => "mp",
            Executable::P3(_) => "p3",
            Executable::Com(_) => "com",
        }
    }

    /// Identify a file from its bytes: by signature, then by a `.COM` name.
    ///
    /// `read` returns up to `len` bytes of the file from `offset` (fewer at
    /// the end), `size` is the file's length and `name` its file name.
    /// `None` means the file is not an executable.
    ///
    /// # Errors
    ///
    /// A signature is present but the header behind it is malformed or
    /// truncated, or `read` fails.
    pub fn identify<F>(size: u64, name: &str, mut read: F) -> Result<Option<Executable>>
    where
        F: FnMut(u64, usize) -> Result<Vec<u8>>,
    {
        let head = read(0, 2)?;
        if head.len() == 2 {
            let sig = [head[0], head[1]];
            if &sig == MZ || &sig == ZM {
                return Executable::identify_mz(size, &mut read).map(Some);
            }
            if &sig == MP {
                let b = read(0, MP_SIZE)?;
                return Ok(Some(Executable::Mp(MpHeader::parse(&b)?)));
            }
            if &sig == P3 {
                return Executable::identify_p3(0, size, &mut read).map(Some);
            }
        }
        let is_com = name
            .rsplit_once('.')
            .is_some_and(|(_, e)| e.eq_ignore_ascii_case("com"));
        Ok((is_com && size > 0 && size <= COM_MAX).then_some(Executable::Com(size)))
    }

    fn identify_p3<F>(at: u64, size: u64, read: &mut F) -> Result<Executable>
    where
        F: FnMut(u64, usize) -> Result<Vec<u8>>,
    {
        let first = read(at, P3_SIZE)?;
        let mut h = P3Header::parse(&first)?;
        let avail = size.saturating_sub(at);
        h.check_extents(avail)?;
        if h.rtp_block.is_none() && h.rtp.size as usize >= RTP_SIZE {
            let o = at + u64::from(h.rtp.offset);
            let b = read(o, RTP_SIZE)?;
            h.rtp_block = Rtp::parse(&b).ok();
        }
        Ok(Executable::P3(h))
    }

    fn identify_mz<F>(size: u64, read: &mut F) -> Result<Executable>
    where
        F: FnMut(u64, usize) -> Result<Vec<u8>>,
    {
        let fixed = read(0, MZ_FIXED)?;
        let paragraphs = if fixed.len() >= 10 {
            usize::from(u16_at(&fixed, 8))
        } else {
            0
        };
        let want = (paragraphs * 16).max(MZ_FIXED);
        let b = read(0, want)?;
        let mut h = MzHeader::parse(&b)?;
        let end = u64::from(h.image_size());
        if end >= MZ_FIXED as u64 && end + 2 <= size {
            let sig = read(end, 2)?;
            if sig == MP {
                let b = read(end, MP_SIZE)?;
                h.extender = Some(Box::new(Executable::Mp(MpHeader::parse(&b)?)));
                h.extender_offset = end;
            } else if sig == P3 {
                h.extender = Some(Box::new(Executable::identify_p3(end, size, read)?));
                h.extender_offset = end;
            }
        }
        Ok(Executable::Mz(h))
    }

    /// Identify a whole file held in memory.
    ///
    /// # Errors
    ///
    /// As [`Executable::identify`].
    pub fn from_bytes(bytes: &[u8], name: &str) -> Result<Option<Executable>> {
        Executable::identify(bytes.len() as u64, name, |o, n| {
            let from = usize::try_from(o).unwrap_or(usize::MAX).min(bytes.len());
            let to = from.saturating_add(n).min(bytes.len());
            Ok(bytes[from..to].to_vec())
        })
    }
}
