use crate::USER_SIZE;
use crate::disc::Disc;
use crate::error::Error;

/// A region a disc is made for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Region {
    Japan,
    Usa,
    Europe,
}

/// Which signature opens sector 0.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DiscKind {
    /// `SEGADISCSYSTEM`.
    System,
    /// `SEGABOOTDISC`.
    Boot,
}

/// An initial program or system program entry of the header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Program {
    /// Byte offset of the code on the disc.
    pub offset: u32,
    /// Size in bytes.
    pub size: u32,
    /// Entry point offset into the loaded code.
    pub entry: u32,
    /// Work RAM size the program asks for.
    pub work_ram: u32,
}

/// The Sega CD header in sector 0.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BootHeader {
    pub kind: DiscKind,
    pub volume_name: String,
    pub system_name: String,
    /// The initial program, run on the main CPU side.
    pub ip: Program,
    /// The system program, run on the sub CPU side.
    pub sp: Program,
    pub system_type: String,
    pub copyright: String,
    pub domestic_name: String,
    pub overseas_name: String,
    pub serial: String,
    pub devices: String,
    /// The raw 16-byte region field.
    pub region_field: String,
    /// The regions named by the region field, in field order.
    pub regions: Vec<Region>,
}

fn text(b: &[u8]) -> String {
    let s: String = b
        .iter()
        .map(|&c| {
            if (0x20..0x7F).contains(&c) {
                c as char
            } else {
                ' '
            }
        })
        .collect();
    s.trim().to_string()
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn program(b: &[u8], at: usize) -> Program {
    Program {
        offset: be32(b, at),
        size: be32(b, at + 4),
        entry: be32(b, at + 8),
        work_ram: be32(b, at + 12),
    }
}

impl BootHeader {
    /// Parses sector 0.
    /// coverage: segacd/formats boot.attribute boot.volume boot.system boot.ip boot.sp boot.hardware boot.copyright boot.names boot.serial boot.devices boot.region
    pub fn parse(sector: &[u8; USER_SIZE]) -> Result<BootHeader, Error> {
        let kind = match &sector[..16] {
            b"SEGADISCSYSTEM  " => DiscKind::System,
            b"SEGABOOTDISC    " => DiscKind::Boot,
            _ => return Err(Error::NotSegaDisc),
        };
        let region_field = &sector[0x1F0..0x200];
        let mut regions = Vec::new();
        for &c in region_field {
            let r = match c {
                b'J' => Region::Japan,
                b'U' => Region::Usa,
                b'E' => Region::Europe,
                _ => continue,
            };
            if !regions.contains(&r) {
                regions.push(r);
            }
        }
        Ok(BootHeader {
            kind,
            volume_name: text(&sector[0x10..0x1B]),
            system_name: text(&sector[0x20..0x2B]),
            ip: program(sector, 0x30),
            sp: program(sector, 0x40),
            system_type: text(&sector[0x100..0x110]),
            copyright: text(&sector[0x110..0x120]),
            domestic_name: text(&sector[0x120..0x150]),
            overseas_name: text(&sector[0x150..0x180]),
            serial: text(&sector[0x180..0x18E]),
            devices: text(&sector[0x190..0x1A0]),
            region_field: text(region_field),
            regions,
        })
    }
}

impl Disc {
    /// The Sega header of sector 0.
    pub fn boot_header(&self) -> Result<BootHeader, Error> {
        BootHeader::parse(&self.read_sector(0)?)
    }
}
