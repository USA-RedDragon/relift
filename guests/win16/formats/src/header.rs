//! The 64-byte NE header.

use crate::error::{Error, Result};
use crate::{le16, le32};

/// Bytes of the NE header.
pub const NE_HEADER_LEN: usize = 0x40;

/// A segment number (from 1) and an offset in it, as the header writes
/// `CS:IP` and `SS:SP`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SegOff {
    /// The segment number, from 1; 0 when the field is unused.
    pub segment: u16,
    /// The offset.
    pub offset: u16,
}

impl SegOff {
    fn from_u32(v: u32) -> SegOff {
        SegOff {
            segment: (v >> 16) as u16,
            offset: v as u16,
        }
    }

    /// The field as the header stores it.
    #[must_use]
    pub fn to_u32(self) -> u32 {
        (u32::from(self.segment) << 16) | u32::from(self.offset)
    }
}

/// The module flags word.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ModuleFlags(pub u16);

impl ModuleFlags {
    /// One shared automatic data segment (DLLs).
    pub const SINGLEDATA: u16 = 0x0001;
    /// One automatic data segment per instance (applications).
    pub const MULTIPLEDATA: u16 = 0x0002;
    /// Library initialisation per process.
    pub const GLOBAL_INIT: u16 = 0x0004;
    /// Runs in protected mode only.
    pub const PROTECTED_ONLY: u16 = 0x0008;
    /// Uses 8086 instructions.
    pub const I8086: u16 = 0x0010;
    /// Uses 80286 instructions.
    pub const I286: u16 = 0x0020;
    /// Uses 80386 instructions.
    pub const I386: u16 = 0x0040;
    /// Uses x87 instructions.
    pub const X87: u16 = 0x0080;
    /// The application type field (bits 8 to 10).
    pub const APP_TYPE: u16 = 0x0700;
    /// The first segment holds a loader the module brings itself.
    pub const SELF_LOADING: u16 = 0x0800;
    /// The linker reported errors.
    pub const LINK_ERRORS: u16 = 0x2000;
    /// Call the WEP exit procedure.
    pub const CALL_WEP: u16 = 0x4000;
    /// A library (DLL or driver), not an application.
    pub const LIBRARY: u16 = 0x8000;

    /// Whether every bit of `mask` is set.
    #[must_use]
    pub fn has(self, mask: u16) -> bool {
        self.0 & mask == mask
    }

    /// The application type: 1 not window-compatible, 2 window-compatible,
    /// 3 uses the window API; 0 unknown.
    #[must_use]
    pub fn app_type(self) -> u8 {
        ((self.0 & Self::APP_TYPE) >> 8) as u8
    }
}

/// The operating system the module was linked for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TargetOs {
    /// 0: not said (Windows 2.x and earlier write it).
    Unknown,
    /// 1: OS/2.
    Os2,
    /// 2: Windows.
    Windows,
    /// 3: European MS-DOS 4.
    Dos4,
    /// 4: Windows/386.
    Windows386,
    /// 5: Borland Operating System Services.
    Boss,
    /// Any other byte.
    Other(u8),
}

impl TargetOs {
    /// The value of the header byte.
    #[must_use]
    pub fn from_byte(b: u8) -> TargetOs {
        match b {
            0 => TargetOs::Unknown,
            1 => TargetOs::Os2,
            2 => TargetOs::Windows,
            3 => TargetOs::Dos4,
            4 => TargetOs::Windows386,
            5 => TargetOs::Boss,
            o => TargetOs::Other(o),
        }
    }

    /// The header byte.
    #[must_use]
    pub fn byte(self) -> u8 {
        match self {
            TargetOs::Unknown => 0,
            TargetOs::Os2 => 1,
            TargetOs::Windows => 2,
            TargetOs::Dos4 => 3,
            TargetOs::Windows386 => 4,
            TargetOs::Boss => 5,
            TargetOs::Other(o) => o,
        }
    }
}

/// The NE header's fields. The table offsets are kept as the header writes
/// them: relative to the header, except the non-resident name table, which
/// is a file offset.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// Linker version.
    pub linker_version: u8,
    /// Linker revision.
    pub linker_revision: u8,
    /// Entry table offset.
    pub entry_table: u16,
    /// Entry table length in bytes.
    pub entry_table_len: u16,
    /// File CRC (0 when not computed).
    pub crc: u32,
    /// Module flags.
    pub flags: ModuleFlags,
    /// The automatic data segment number, 0 when there is none.
    pub auto_data: u16,
    /// Initial local heap size.
    pub heap: u16,
    /// Initial stack size (added to the automatic data segment).
    pub stack: u16,
    /// The entry point.
    pub cs_ip: SegOff,
    /// The initial stack; segment 0 means the automatic data segment.
    pub ss_sp: SegOff,
    /// Segments in the segment table.
    pub segment_count: u16,
    /// Entries in the module reference table.
    pub module_ref_count: u16,
    /// Non-resident name table length in bytes.
    pub nonresident_len: u16,
    /// Segment table offset.
    pub segment_table: u16,
    /// Resource table offset.
    pub resource_table: u16,
    /// Resident name table offset.
    pub resident_names: u16,
    /// Module reference table offset.
    pub module_refs: u16,
    /// Imported name table offset.
    pub imported_names: u16,
    /// Non-resident name table: a file offset.
    pub nonresident_names: u32,
    /// Moveable entries in the entry table.
    pub moveable_entries: u16,
    /// Sector shift of segment offsets (0 means 9).
    pub alignment_shift: u16,
    /// Resource segments (entries in the resource table).
    pub resource_segments: u16,
    /// Target operating system.
    pub target_os: TargetOs,
    /// Other flags: long file names, 2.x protected mode, 2.x proportional
    /// fonts, gangload area.
    pub other_flags: u8,
    /// Gangload area start, in sectors.
    pub gangload_start: u16,
    /// Gangload area length, in sectors.
    pub gangload_len: u16,
    /// Minimum code swap area size.
    pub min_swap: u16,
    /// Expected Windows version: major in the high byte, minor in the low.
    pub windows_version: u16,
}

impl Header {
    /// The sector shift with 0 read as 9.
    #[must_use]
    pub fn shift(&self) -> u32 {
        if self.alignment_shift == 0 {
            9
        } else {
            u32::from(self.alignment_shift)
        }
    }
}

/// Read the NE header at `at`.
///
/// coverage: win16/formats ne.signature ne.linker-version ne.entry-table ne.entry-table-len ne.crc ne.flags ne.auto-data ne.heap ne.stack ne.cs-ip ne.ss-sp ne.segment-count ne.module-ref-count ne.nonresident-len ne.segment-table ne.resource-table ne.resident-names ne.module-refs ne.imported-names ne.nonresident-names ne.moveable-entries ne.alignment-shift ne.resource-segments ne.target-os ne.other-flags ne.gangload ne.min-swap ne.windows-version
pub fn parse(b: &[u8], at: usize) -> Result<Header> {
    if at + NE_HEADER_LEN > b.len() {
        return Err(Error::Truncated("NE header"));
    }
    if &b[at..at + 2] != b"NE" {
        return Err(Error::NotNe([b[at], b[at + 1]]));
    }
    let h = &b[at..at + NE_HEADER_LEN];
    Ok(Header {
        linker_version: h[2],
        linker_revision: h[3],
        entry_table: le16(h, 0x04),
        entry_table_len: le16(h, 0x06),
        crc: le32(h, 0x08),
        flags: ModuleFlags(le16(h, 0x0c)),
        auto_data: le16(h, 0x0e),
        heap: le16(h, 0x10),
        stack: le16(h, 0x12),
        cs_ip: SegOff::from_u32(le32(h, 0x14)),
        ss_sp: SegOff::from_u32(le32(h, 0x18)),
        segment_count: le16(h, 0x1c),
        module_ref_count: le16(h, 0x1e),
        nonresident_len: le16(h, 0x20),
        segment_table: le16(h, 0x22),
        resource_table: le16(h, 0x24),
        resident_names: le16(h, 0x26),
        module_refs: le16(h, 0x28),
        imported_names: le16(h, 0x2a),
        nonresident_names: le32(h, 0x2c),
        moveable_entries: le16(h, 0x30),
        alignment_shift: le16(h, 0x32),
        resource_segments: le16(h, 0x34),
        target_os: TargetOs::from_byte(h[0x36]),
        other_flags: h[0x37],
        gangload_start: le16(h, 0x38),
        gangload_len: le16(h, 0x3a),
        min_swap: le16(h, 0x3c),
        windows_version: le16(h, 0x3e),
    })
}

/// The header's 64 bytes.
#[must_use]
pub fn write(h: &Header) -> [u8; NE_HEADER_LEN] {
    let mut o = [0u8; NE_HEADER_LEN];
    let put16 = |o: &mut [u8; NE_HEADER_LEN], at: usize, v: u16| {
        o[at..at + 2].copy_from_slice(&v.to_le_bytes());
    };
    o[0] = b'N';
    o[1] = b'E';
    o[2] = h.linker_version;
    o[3] = h.linker_revision;
    put16(&mut o, 0x04, h.entry_table);
    put16(&mut o, 0x06, h.entry_table_len);
    o[0x08..0x0c].copy_from_slice(&h.crc.to_le_bytes());
    put16(&mut o, 0x0c, h.flags.0);
    put16(&mut o, 0x0e, h.auto_data);
    put16(&mut o, 0x10, h.heap);
    put16(&mut o, 0x12, h.stack);
    o[0x14..0x18].copy_from_slice(&h.cs_ip.to_u32().to_le_bytes());
    o[0x18..0x1c].copy_from_slice(&h.ss_sp.to_u32().to_le_bytes());
    put16(&mut o, 0x1c, h.segment_count);
    put16(&mut o, 0x1e, h.module_ref_count);
    put16(&mut o, 0x20, h.nonresident_len);
    put16(&mut o, 0x22, h.segment_table);
    put16(&mut o, 0x24, h.resource_table);
    put16(&mut o, 0x26, h.resident_names);
    put16(&mut o, 0x28, h.module_refs);
    put16(&mut o, 0x2a, h.imported_names);
    o[0x2c..0x30].copy_from_slice(&h.nonresident_names.to_le_bytes());
    put16(&mut o, 0x30, h.moveable_entries);
    put16(&mut o, 0x32, h.alignment_shift);
    put16(&mut o, 0x34, h.resource_segments);
    o[0x36] = h.target_os.byte();
    o[0x37] = h.other_flags;
    put16(&mut o, 0x38, h.gangload_start);
    put16(&mut o, 0x3a, h.gangload_len);
    put16(&mut o, 0x3c, h.min_swap);
    put16(&mut o, 0x3e, h.windows_version);
    o
}
