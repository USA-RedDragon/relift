use crate::fixtures;

pub const BASE: u32 = 0x0001_0000;
pub const TEXT: u32 = 0x1000;
pub const RDATA: u32 = 0x2000;
pub const PDATA: u32 = 0x3000;
pub const RELOC: u32 = 0x4000;
pub const ALIGN: usize = 0x200;
pub const HEADERS: usize = 0x400;

pub const SLOT_ORD1: u32 = BASE + RDATA;
pub const SLOT_TICK: u32 = BASE + RDATA + 4;
pub const SLOT_DIRECT: u32 = BASE + RDATA + 8;
pub const SLOT_UNUSED: u32 = BASE + RDATA + 12;
pub const SLOT_NAMED: u32 = BASE + RDATA + 0x14;
pub const SLOT_GX1: u32 = BASE + RDATA + 0x84;

pub const START: u32 = 0x1_1000;
pub const EXPORTED: u32 = 0x1_1700;
pub const PDATA_ARM: u32 = 0x1_1720;
pub const PDATA_THUMB: u32 = 0x1_1740;
pub const TLS_CALLBACK: u32 = 0x1_1760;
pub const VMETH0: u32 = 0x1_1400;
pub const VMETH1: u32 = 0x1_1410;
pub const NOT_CODE: u32 = 0x1_1600;
pub const THUMBFN: u32 = 0x1_1300;
pub const ARMFN: u32 = 0x1_1200;
pub const ARMLEAF: u32 = 0x1_1240;
pub const SWITCHFN: u32 = 0x1_1500;
pub const THUNK_TICK: u32 = 0x1_1100;
pub const THUNK_ORD: u32 = 0x1_1110;
pub const THUMB_THUNK: u32 = 0x1_1120;

pub struct Spec {
    pub machine: u16,
    pub text: Vec<u8>,
    pub entry: u32,
    pub with_vtable: bool,
    pub with_pdata: bool,
    pub with_tls: bool,
    pub with_exports: bool,
    pub bad_pointer: bool,
    pub subsystem: u16,
    pub rebase: bool,
    pub stripped: bool,
    pub extra: Vec<(u32, u8, Option<u16>)>,
}

impl Spec {
    pub fn v4() -> Spec {
        Spec {
            machine: 0x1C0,
            text: words(&fixtures::V4),
            entry: TEXT,
            with_vtable: true,
            with_pdata: true,
            with_tls: true,
            with_exports: true,
            bad_pointer: true,
            subsystem: 9,
            rebase: false,
            stripped: false,
            extra: Vec::new(),
        }
    }

    pub fn rebasable() -> Spec {
        Spec {
            rebase: true,
            ..Spec::v4()
        }
    }

    pub fn flat(text: &[u32], extra: &[(u32, u8, Option<u16>)]) -> Spec {
        Spec {
            text: words(text),
            with_vtable: false,
            with_pdata: false,
            with_tls: false,
            with_exports: false,
            bad_pointer: false,
            extra: extra.to_vec(),
            ..Spec::v4()
        }
    }

    pub fn v5() -> Spec {
        Spec {
            text: words(&fixtures::V5),
            with_vtable: false,
            with_pdata: false,
            with_tls: false,
            with_exports: false,
            bad_pointer: false,
            ..Spec::v4()
        }
    }
}

pub fn words(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn p16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_le_bytes());
}

fn p32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_le_bytes());
}

fn put32(v: &mut [u8], at: usize, x: u32) {
    v[at..at + 4].copy_from_slice(&x.to_le_bytes());
}

fn cstr(v: &mut Vec<u8>, s: &str) {
    v.extend_from_slice(s.as_bytes());
    v.push(0);
}

fn align(n: usize, to: usize) -> usize {
    n.div_ceil(to) * to
}

type Dll<'a> = (&'a str, usize, usize, &'a [(Option<u16>, &'a str)]);

fn entries(spec: &Spec) -> Vec<(u32, u8, Option<u16>)> {
    let mut v = Vec::new();
    if spec.with_vtable {
        for off in [0x200u32, 0x204, 0x208, 0x20C] {
            v.push((RDATA + off, 3, None));
        }
    }
    if spec.rebase {
        for (i, w) in spec.text.as_chunks::<4>().0.iter().enumerate() {
            let w = u32::from_le_bytes(*w);
            if w != 0 && w >> 17 == 0 && w >> 16 == 1 {
                v.push((TEXT + 4 * i as u32, 3, None));
            }
        }
        if spec.with_tls {
            v.push((RDATA + 0x22C, 3, None));
            v.push((RDATA + 0x240, 3, None));
        }
    }
    v.extend(spec.extra.iter().copied());
    v.sort_by_key(|e| e.0);
    v
}

pub fn reloc_table(list: &[(u32, u8, Option<u16>)]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < list.len() {
        let page = list[i].0 & !0xFFF;
        let mut body = Vec::new();
        while i < list.len() && list[i].0 & !0xFFF == page {
            let (rva, kind, param) = list[i];
            p16(&mut body, u16::from(kind) << 12 | (rva & 0xFFF) as u16);
            if let Some(p) = param {
                p16(&mut body, p);
            }
            i += 1;
        }
        if body.len() % 4 != 0 {
            p16(&mut body, 0);
        }
        p32(&mut out, page);
        p32(&mut out, 8 + body.len() as u32);
        out.extend(body);
    }
    out
}

fn rdata(spec: &Spec) -> (Vec<u8>, [(u32, u32); 3]) {
    let mut d = vec![0u8; 0x400];
    let dlls: [Dll<'_>; 2] = [
        (
            "coredll.dll",
            0,
            0x100,
            &[
                (Some(1), ""),
                (Some(2), ""),
                (Some(3), ""),
                (Some(4), ""),
                (Some(5), ""),
                (None, "GetTickCount"),
            ],
        ),
        (
            "gx.dll",
            0x80,
            0x140,
            &[(Some(10), ""), (None, "GXOpenDisplay")],
        ),
    ];
    let mut strings = Vec::new();
    for (i, (name, iat, int, entries)) in dlls.iter().enumerate() {
        let mut name_at = 0x1C0 + strings.len();
        cstr(&mut strings, name);
        if strings.len() % 2 == 1 {
            strings.push(0);
        }
        let desc = 0x180 + i * 20;
        put32(&mut d, desc, RDATA + *int as u32);
        put32(&mut d, desc + 12, RDATA + name_at as u32);
        put32(&mut d, desc + 16, RDATA + *iat as u32);
        for (k, (ord, hn)) in entries.iter().enumerate() {
            let v = match ord {
                Some(o) => 0x8000_0000 | u32::from(*o),
                None => {
                    name_at = 0x1C0 + strings.len();
                    p16(&mut strings, 0);
                    cstr(&mut strings, hn);
                    if strings.len() % 2 == 1 {
                        strings.push(0);
                    }
                    RDATA + name_at as u32
                }
            };
            put32(&mut d, iat + 4 * k, v);
            put32(&mut d, int + 4 * k, v);
        }
    }
    d[0x1C0..0x1C0 + strings.len()].copy_from_slice(&strings);
    let mut dirs = [(0, 0); 3];
    dirs[1] = (RDATA + 0x180, 60);
    if spec.with_vtable {
        put32(&mut d, 0x200, VMETH0);
        put32(&mut d, 0x204, VMETH1);
        put32(&mut d, 0x208, if spec.bad_pointer { NOT_CODE } else { 0 });
        put32(&mut d, 0x20C, BASE + RDATA);
    }
    if spec.with_tls {
        let at = 0x220;
        put32(&mut d, at + 12, BASE + RDATA + 0x240);
        put32(&mut d, 0x240, TLS_CALLBACK);
        dirs[2] = (RDATA + 0x220, 24);
    }
    if spec.with_exports {
        let at = 0x300;
        let name_at = 0x360;
        d[name_at..name_at + 9].copy_from_slice(b"game.dll\0");
        d[0x370..0x37B].copy_from_slice(b"ExportedFn\0");
        put32(&mut d, at + 12, RDATA + name_at as u32);
        put32(&mut d, at + 16, 1);
        put32(&mut d, at + 20, 1);
        put32(&mut d, at + 24, 1);
        put32(&mut d, at + 28, RDATA + 0x340);
        put32(&mut d, at + 32, RDATA + 0x348);
        put32(&mut d, at + 36, RDATA + 0x34C);
        put32(&mut d, 0x340, EXPORTED - BASE);
        put32(&mut d, 0x348, RDATA + 0x370);
        dirs[0] = (RDATA + 0x300, 0x80);
    }
    (d, dirs)
}

pub fn pe(spec: &Spec) -> Vec<u8> {
    let (rdata, dirs) = rdata(spec);
    let mut pdata = Vec::new();
    if spec.with_pdata {
        p32(&mut pdata, PDATA_ARM);
        p32(&mut pdata, 1 << 30 | 4 << 8 | 2);
        p32(&mut pdata, PDATA_THUMB);
        p32(&mut pdata, 3 << 8 | 1);
    }
    let reloc = reloc_table(&entries(spec));
    let mut parts: Vec<(&str, u32, Vec<u8>, u32)> = vec![
        (".text", TEXT, spec.text.clone(), 0x6000_0020),
        (".rdata", RDATA, rdata, 0x4000_0040),
    ];
    if !pdata.is_empty() {
        parts.push((".pdata", PDATA, pdata.clone(), 0x4000_0040));
    }
    if !reloc.is_empty() {
        parts.push((".reloc", RELOC, reloc.clone(), 0x4200_0040));
    }
    let mut out = vec![0u8; 0x80];
    out[0] = b'M';
    out[1] = b'Z';
    put32(&mut out, 0x3C, 0x80);
    out.extend_from_slice(b"PE\0\0");
    p16(&mut out, spec.machine);
    p16(&mut out, parts.len() as u16);
    p32(&mut out, 0x4B00_0000);
    p32(&mut out, 0);
    p32(&mut out, 0);
    p16(&mut out, 224);
    p16(&mut out, if spec.stripped { 0x0103 } else { 0x0102 });
    p16(&mut out, 0x10B);
    out.push(6);
    out.push(0);
    p32(&mut out, spec.text.len() as u32);
    p32(&mut out, 0);
    p32(&mut out, 0);
    p32(&mut out, spec.entry);
    p32(&mut out, TEXT);
    p32(&mut out, RDATA);
    p32(&mut out, BASE);
    p32(&mut out, 0x1000);
    p32(&mut out, ALIGN as u32);
    p16(&mut out, 4);
    p16(&mut out, 0);
    p16(&mut out, 0);
    p16(&mut out, 0);
    p16(&mut out, 4);
    p16(&mut out, 20);
    p32(&mut out, 0);
    p32(&mut out, 0x5000);
    p32(&mut out, HEADERS as u32);
    p32(&mut out, 0);
    p16(&mut out, spec.subsystem);
    p16(&mut out, 0);
    p32(&mut out, 0x10000);
    p32(&mut out, 0x1000);
    p32(&mut out, 0x10000);
    p32(&mut out, 0x1000);
    p32(&mut out, 0);
    p32(&mut out, 16);
    let mut table = [(0u32, 0u32); 16];
    table[0] = dirs[0];
    table[1] = dirs[1];
    if !pdata.is_empty() {
        table[3] = (PDATA, pdata.len() as u32);
    }
    if !reloc.is_empty() {
        table[5] = (RELOC, reloc.len() as u32);
    }
    table[9] = dirs[2];
    for (a, b) in table {
        p32(&mut out, a);
        p32(&mut out, b);
    }
    let mut raw_at = HEADERS;
    for (name, rva, data, flags) in &parts {
        let mut n = [0u8; 8];
        n[..name.len()].copy_from_slice(name.as_bytes());
        out.extend_from_slice(&n);
        p32(&mut out, data.len() as u32);
        p32(&mut out, *rva);
        p32(&mut out, align(data.len(), ALIGN) as u32);
        p32(&mut out, raw_at as u32);
        p32(&mut out, 0);
        p32(&mut out, 0);
        p16(&mut out, 0);
        p16(&mut out, 0);
        p32(&mut out, *flags);
        raw_at += align(data.len(), ALIGN);
    }
    out.resize(HEADERS, 0);
    for (_, _, data, _) in &parts {
        out.extend_from_slice(data);
        out.resize(align(out.len(), ALIGN), 0);
    }
    out
}
