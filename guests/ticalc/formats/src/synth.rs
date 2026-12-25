//! Synthetic TI files and ROM images for tests and tools; never TI data.

use crate::check::sum16;

fn padded(s: &str, n: usize) -> Vec<u8> {
    let mut v = s.as_bytes().to_vec();
    v.resize(n, 0);
    v
}

/// One variable of a Z80-family file.
#[derive(Clone, Debug)]
pub struct ZVar<'a> {
    /// The type id.
    pub type_id: u8,
    /// The name.
    pub name: &'a str,
    /// The archived flag (long header only).
    pub archived: bool,
    /// The variable data.
    pub data: &'a [u8],
}

/// A Z80-family variable file: `**TI83F*` with 13-byte headers when `long`,
/// else `**TI83**` with 11-byte headers.
#[must_use]
pub fn z_file(long: bool, comment: &str, vars: &[ZVar<'_>]) -> Vec<u8> {
    let mut data = Vec::new();
    for v in vars {
        data.extend((if long { 13u16 } else { 11 }).to_le_bytes());
        data.extend((v.data.len() as u16).to_le_bytes());
        data.push(v.type_id);
        data.extend(padded(v.name, 8));
        if long {
            data.push(0);
            data.push(if v.archived { 0x80 } else { 0 });
        }
        data.extend((v.data.len() as u16).to_le_bytes());
        data.extend(v.data);
    }
    z_wrap(long, comment, &data)
}

fn z_wrap(long: bool, comment: &str, data: &[u8]) -> Vec<u8> {
    let mut f = Vec::new();
    f.extend(if long { b"**TI83F*" } else { b"**TI83**" });
    f.extend([0x1A, 0x0A, 0x00]);
    f.extend(padded(comment, 42));
    f.extend((data.len() as u16).to_le_bytes());
    f.extend(data);
    f.extend(sum16(data).to_le_bytes());
    f
}

/// A Z80-family backup file with three sections.
#[must_use]
pub fn z_backup(long: bool, sections: [&[u8]; 3], address: u16) -> Vec<u8> {
    let mut d = Vec::new();
    d.extend(9u16.to_le_bytes());
    d.extend((sections[0].len() as u16).to_le_bytes());
    d.push(if long { 0x13 } else { 0x0F });
    d.extend((sections[1].len() as u16).to_le_bytes());
    d.extend((sections[2].len() as u16).to_le_bytes());
    d.extend(address.to_le_bytes());
    for s in sections {
        d.extend((s.len() as u16).to_le_bytes());
        d.extend(s);
    }
    z_wrap(long, "backup", &d)
}

/// Program variable data: the length word, then `body`.
#[must_use]
pub fn program_data(body: &[u8]) -> Vec<u8> {
    let mut v = (body.len() as u16).to_le_bytes().to_vec();
    v.extend(body);
    v
}

/// The body of an 83 Plus assembly program: the `AsmPrgm` token, then `code`.
#[must_use]
pub fn z80_asm_body(code: &[u8]) -> Vec<u8> {
    let mut v = vec![0xBB, 0x6D];
    v.extend(code);
    v
}

/// The body of an 83 Plus hex-text assembly program for `code`.
#[must_use]
pub fn z80_hex_body(code: &[u8]) -> Vec<u8> {
    let mut v = vec![0xBB, 0x6D];
    for b in code {
        v.extend(format!("{b:02X}").bytes());
    }
    v
}

/// The body of an 84 Plus CE assembly program: the `0xEF 0x7B` prefix, then `code`.
#[must_use]
pub fn ce_asm_body(code: &[u8]) -> Vec<u8> {
    let mut v = vec![0xEF, 0x7B];
    v.extend(code);
    v
}

/// One item of a 68k variable table.
#[derive(Clone, Debug)]
pub enum MItem<'a> {
    /// A folder entry with the number of variables it declares.
    Folder(&'a str, u16),
    /// A variable: name, type id, attribute, data.
    Var(&'a str, u8, u8, &'a [u8]),
}

/// A 68k variable file with the 8-byte `sig` (for example `b"**TI89**"`).
#[must_use]
pub fn m_file(sig: &[u8; 8], default_folder: &str, comment: &str, items: &[MItem<'_>]) -> Vec<u8> {
    let table_end = 60 + 16 * items.len() + 6;
    let mut offsets = Vec::new();
    let mut parts: Vec<Vec<u8>> = Vec::new();
    let mut at = table_end;
    for it in items {
        match it {
            MItem::Folder(..) => offsets.push(at),
            MItem::Var(_, _, _, d) => {
                offsets.push(at);
                let mut p = d.to_vec();
                p.extend(sum16(d).to_le_bytes());
                at += p.len();
                parts.push(p);
            }
        }
    }
    let mut f = Vec::new();
    f.extend(sig);
    f.extend([1, 0]);
    f.extend(padded(default_folder, 8));
    f.extend(padded(comment, 40));
    f.extend((items.len() as u16).to_le_bytes());
    for (it, off) in items.iter().zip(&offsets) {
        f.extend((*off as u32).to_le_bytes());
        match it {
            MItem::Folder(n, c) => {
                f.extend(padded(n, 8));
                f.push(0x1F);
                f.push(0);
                f.extend(c.to_le_bytes());
            }
            MItem::Var(n, t, a, _) => {
                f.extend(padded(n, 8));
                f.push(*t);
                f.push(*a);
                f.extend([0, 0]);
            }
        }
    }
    f.extend((at as u32).to_le_bytes());
    f.extend([0xA5, 0x5A]);
    for p in parts {
        f.extend(p);
    }
    f
}

/// The data of a 68k assembly program: four zero bytes, the big-endian size
/// word, `code` and the `0xF3` tag.
#[must_use]
pub fn m68k_asm_data(code: &[u8]) -> Vec<u8> {
    let mut v = vec![0, 0, 0, 0];
    v.extend(((code.len() + 1) as u16).to_be_bytes());
    v.extend(code);
    v.push(0xF3);
    v
}

/// One Intel-hex record line (without a line end).
#[must_use]
pub fn hex_record(addr: u16, kind: u8, data: &[u8]) -> String {
    let mut b = vec![data.len() as u8, (addr >> 8) as u8, addr as u8, kind];
    b.extend(data);
    let sum = b.iter().fold(0u8, |a, x| a.wrapping_add(*x));
    b.push(0u8.wrapping_sub(sum));
    let mut s = String::from(":");
    for x in b {
        s.push_str(&format!("{x:02X}"));
    }
    s
}

/// Intel-hex text for pages given as (page, offset, bytes), in TI form: a
/// page record before the data of each page, 16 bytes per data record, an end
/// record.
#[must_use]
pub fn hex_text(pages: &[(u16, u16, &[u8])]) -> Vec<u8> {
    let mut out = String::new();
    for (page, offset, bytes) in pages {
        out.push_str(&hex_record(0, 2, &page.to_be_bytes()));
        out.push_str("\r\n");
        for (i, c) in bytes.chunks(16).enumerate() {
            out.push_str(&hex_record(offset + (i * 16) as u16, 0, c));
            out.push_str("\r\n");
        }
    }
    out.push_str(&hex_record(0, 1, &[]));
    out.push_str("\r\n");
    out.into_bytes()
}

/// A TIFL header for `data`, followed by `data`.
#[must_use]
pub fn tifl(name: &str, device: u8, data_type: u8, hardware_id: u16, data: &[u8]) -> Vec<u8> {
    let mut h = Vec::new();
    h.extend(b"**TIFL**");
    h.extend([0x02, 0x01, 0, 0]);
    h.extend([0x24, 0x12, 0x20, 0x26]);
    h.push(name.len().min(8) as u8);
    h.extend(padded(name, 8));
    h.resize(48, 0);
    h.push(device);
    h.push(data_type);
    h.resize(72, 0);
    h.extend(hardware_id.to_le_bytes());
    h.extend((data.len() as u32).to_le_bytes());
    h.extend(data);
    h
}

/// A ROM image of `len` bytes: `head` at the start, then a repeating filler.
#[must_use]
pub fn rom(len: usize, head: &[u8]) -> Vec<u8> {
    let mut v: Vec<u8> = (0..len).map(|i| (i * 31 + 7) as u8 | 0x01).collect();
    v[..head.len()].copy_from_slice(head);
    v
}
