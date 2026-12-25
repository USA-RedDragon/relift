use std::io::{Cursor, Write};

pub const BASE: u32 = 0x0001_0000;
pub const TEXT: u32 = 0x1000;
pub const RDATA: u32 = 0x2000;
pub const PDATA: u32 = 0x3000;
pub const RELOC: u32 = 0x4000;
pub const RSRC: u32 = 0x5000;
pub const FILE_ALIGN: usize = 0x200;
pub const HEADERS: usize = 0x400;

pub struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x
    }

    pub fn below(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
}

pub fn p16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_le_bytes());
}

pub fn p32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_le_bytes());
}

pub fn put32(v: &mut [u8], at: usize, x: u32) {
    v[at..at + 4].copy_from_slice(&x.to_le_bytes());
}

#[derive(Clone)]
pub enum Imp {
    Ordinal(u16),
    Name(u16, &'static str),
}

#[derive(Clone)]
pub struct Dll {
    pub name: &'static str,
    pub imports: Vec<Imp>,
}

#[derive(Clone)]
pub struct Exp {
    pub ordinal: u16,
    pub name: Option<&'static str>,
    pub rva: u32,
    pub forward: Option<&'static str>,
}

#[derive(Clone)]
pub struct Spec {
    pub machine: u16,
    pub subsystem: u16,
    pub version: (u16, u16),
    pub dll: bool,
    pub entry: u32,
    pub text: Vec<u8>,
    pub imports: Vec<Dll>,
    pub exports: Option<(&'static str, Vec<Exp>)>,
    pub relocs: Vec<RelocBlock>,
    pub pdata: Vec<(u32, u32)>,
    pub resources: Vec<(ResKey, Vec<u8>)>,
    pub tls: Option<[u32; 6]>,
}

pub type RelocEntry = (u8, u16, Option<u16>);
pub type RelocBlock = (u32, Vec<RelocEntry>);
pub type CabFolder<'a> = (::cab::CompressionType, Vec<(&'a str, Vec<u8>)>);

#[derive(Clone)]
pub enum ResKey {
    Id(u16),
    Name(&'static str),
    Typed(u16, u16),
    Named(&'static str, u16),
}

impl ResKey {
    fn is_name(&self) -> bool {
        matches!(self, Self::Name(_) | Self::Named(..))
    }

    fn name_id(&self) -> u32 {
        match self {
            Self::Typed(_, n) | Self::Named(_, n) => u32::from(*n),
            _ => 1,
        }
    }
}

impl Default for Spec {
    fn default() -> Self {
        Self {
            machine: 0x1C0,
            subsystem: 9,
            version: (4, 20),
            dll: false,
            entry: TEXT,
            text: vec![0xAA; 0x40],
            imports: vec![],
            exports: None,
            relocs: vec![],
            pdata: vec![],
            resources: vec![],
            tls: None,
        }
    }
}

pub fn sample() -> Spec {
    Spec {
        imports: vec![
            Dll {
                name: "coredll.dll",
                imports: vec![
                    Imp::Ordinal(1),
                    Imp::Ordinal(0x21A),
                    Imp::Name(7, "GetTickCount"),
                ],
            },
            Dll {
                name: "gx.dll",
                imports: vec![Imp::Name(0, "?GXOpenDisplay@@YAHPAUHWND__@@K@Z")],
            },
        ],
        exports: Some((
            "game.dll",
            vec![
                Exp {
                    ordinal: 1,
                    name: Some("Start"),
                    rva: TEXT + 4,
                    forward: None,
                },
                Exp {
                    ordinal: 2,
                    name: None,
                    rva: TEXT + 8,
                    forward: None,
                },
                Exp {
                    ordinal: 3,
                    name: Some("Away"),
                    rva: 0,
                    forward: Some("coredll.Sleep"),
                },
            ],
        )),
        relocs: vec![(
            TEXT,
            vec![(3, 0x10, None), (5, 0x14, None), (4, 0x20, Some(0x1234))],
        )],
        pdata: vec![
            (BASE + TEXT, 0x8 | (0x10 << 8) | (1 << 30) | (1 << 31)),
            (BASE + TEXT + 0x40, 0x4 | (0x08 << 8) | (1 << 30)),
        ],
        resources: vec![
            (ResKey::Id(6), b"strings".to_vec()),
            (ResKey::Name("DATA"), b"blob!".to_vec()),
        ],
        tls: Some([BASE + RDATA, BASE + RDATA + 8, BASE + RDATA + 0x10, 0, 0, 0]),
        ..Spec::default()
    }
}

fn pad(v: &mut Vec<u8>, to: usize) {
    while v.len() < to {
        v.push(0);
    }
}

fn align(n: usize, a: usize) -> usize {
    n.div_ceil(a) * a
}

fn cstr(v: &mut Vec<u8>, s: &str) {
    v.extend_from_slice(s.as_bytes());
    v.push(0);
}

fn build_rdata(spec: &Spec) -> (Vec<u8>, u32, u32, u32, u32) {
    let mut d = vec![0u8; 0x40];
    let (mut imp_rva, mut imp_size, mut exp_rva, mut exp_size) = (0, 0, 0, 0);
    if !spec.imports.is_empty() {
        let table = d.len();
        let n = spec.imports.len();
        d.resize(table + (n + 1) * 20, 0);
        for (i, dll) in spec.imports.iter().enumerate() {
            let mut hn = Vec::new();
            let mut slots = Vec::new();
            let hn_base = d.len();
            let name_at = hn_base;
            cstr(&mut d, dll.name);
            if d.len() % 2 == 1 {
                d.push(0);
            }
            for imp in &dll.imports {
                match imp {
                    Imp::Ordinal(o) => slots.push(0x8000_0000 | u32::from(*o)),
                    Imp::Name(h, s) => {
                        let at = d.len();
                        p16(&mut d, *h);
                        cstr(&mut d, s);
                        if d.len() % 2 == 1 {
                            d.push(0);
                        }
                        hn.push(at);
                        slots.push(RDATA + at as u32);
                    }
                }
            }
            let int_at = d.len();
            for s in &slots {
                p32(&mut d, *s);
            }
            p32(&mut d, 0);
            let iat_at = d.len();
            for s in &slots {
                p32(&mut d, *s);
            }
            p32(&mut d, 0);
            let e = table + i * 20;
            put32(&mut d, e, RDATA + int_at as u32);
            put32(&mut d, e + 12, RDATA + name_at as u32);
            put32(&mut d, e + 16, RDATA + iat_at as u32);
        }
        imp_rva = RDATA + table as u32;
        imp_size = ((n + 1) * 20) as u32;
    }
    if let Some((name, exports)) = &spec.exports {
        let start = d.len();
        d.resize(start + 40, 0);
        let base = exports.iter().map(|e| e.ordinal).min().unwrap_or(1);
        let top = exports.iter().map(|e| e.ordinal).max().unwrap_or(1);
        let count = usize::from(top - base) + 1;
        let name_at = d.len();
        cstr(&mut d, name);
        let mut fwd_at = std::collections::HashMap::new();
        for e in exports {
            if let Some(f) = e.forward {
                fwd_at.insert(e.ordinal, d.len());
                cstr(&mut d, f);
            }
        }
        let mut named: Vec<(&Exp, usize)> = Vec::new();
        for e in exports {
            if let Some(n) = e.name {
                let at = d.len();
                cstr(&mut d, n);
                named.push((e, at));
            }
        }
        named.sort_by_key(|(e, _)| e.name);
        while !d.len().is_multiple_of(4) {
            d.push(0);
        }
        let funcs_at = d.len();
        let mut funcs = vec![0u32; count];
        for e in exports {
            let slot = usize::from(e.ordinal - base);
            funcs[slot] = match e.forward {
                Some(_) => RDATA + fwd_at[&e.ordinal] as u32,
                None => e.rva,
            };
        }
        for f in &funcs {
            p32(&mut d, *f);
        }
        let names_at = d.len();
        for (_, at) in &named {
            p32(&mut d, RDATA + *at as u32);
        }
        let ords_at = d.len();
        for (e, _) in &named {
            p16(&mut d, e.ordinal - base);
        }
        put32(&mut d, start + 12, RDATA + name_at as u32);
        put32(&mut d, start + 16, u32::from(base));
        put32(&mut d, start + 20, count as u32);
        put32(&mut d, start + 24, named.len() as u32);
        put32(&mut d, start + 28, RDATA + funcs_at as u32);
        put32(&mut d, start + 32, RDATA + names_at as u32);
        put32(&mut d, start + 36, RDATA + ords_at as u32);
        exp_rva = RDATA + start as u32;
        exp_size = (d.len() - start) as u32;
    }
    (d, imp_rva, imp_size, exp_rva, exp_size)
}

fn build_reloc(spec: &Spec) -> Vec<u8> {
    let mut d = Vec::new();
    for (page, entries) in &spec.relocs {
        let mut body = Vec::new();
        for (kind, off, param) in entries {
            p16(&mut body, (u16::from(*kind) << 12) | (off & 0xFFF));
            if let Some(p) = param {
                p16(&mut body, *p);
            }
        }
        if body.len() % 4 != 0 {
            p16(&mut body, 0);
        }
        p32(&mut d, *page);
        p32(&mut d, 8 + body.len() as u32);
        d.extend(body);
    }
    d
}

fn build_rsrc(spec: &Spec) -> Vec<u8> {
    let mut items: Vec<&(ResKey, Vec<u8>)> =
        spec.resources.iter().filter(|(k, _)| k.is_name()).collect();
    items.extend(spec.resources.iter().filter(|(k, _)| !k.is_name()));
    let n_names = spec.resources.iter().filter(|(k, _)| k.is_name()).count();
    let n_ids = items.len() - n_names;
    let table = |d: &mut Vec<u8>, ids: usize, names: usize| {
        p32(d, 0);
        p32(d, 0);
        p32(d, 0);
        p16(d, names as u16);
        p16(d, ids as u16);
    };
    let mut d = Vec::new();
    table(&mut d, n_ids, n_names);
    let root_entries = d.len();
    d.resize(root_entries + items.len() * 8, 0);
    let mut name_slots = Vec::new();
    for (i, (key, data)) in items.iter().enumerate() {
        let e = root_entries + i * 8;
        match key {
            ResKey::Id(id) | ResKey::Typed(id, _) => put32(&mut d, e, u32::from(*id)),
            ResKey::Name(s) | ResKey::Named(s, _) => name_slots.push((e, *s)),
        }
        let here = d.len() as u32;
        put32(&mut d, e + 4, 0x8000_0000 | here);
        table(&mut d, 1, 0);
        p32(&mut d, key.name_id());
        let next = d.len() as u32 + 4;
        p32(&mut d, 0x8000_0000 | next);
        table(&mut d, 1, 0);
        p32(&mut d, 0x409);
        let next = d.len() as u32 + 4;
        p32(&mut d, next);
        let leaf = d.len();
        p32(&mut d, 0);
        p32(&mut d, data.len() as u32);
        p32(&mut d, 1252);
        p32(&mut d, 0);
        let here = d.len() as u32;
        put32(&mut d, leaf, RSRC + here);
        d.extend_from_slice(data);
        while !d.len().is_multiple_of(4) {
            d.push(0);
        }
    }
    for (e, s) in name_slots {
        let at = d.len();
        p16(&mut d, s.len() as u16);
        for c in s.encode_utf16() {
            p16(&mut d, c);
        }
        while !d.len().is_multiple_of(4) {
            d.push(0);
        }
        put32(&mut d, e, 0x8000_0000 | at as u32);
    }
    d
}

pub fn build_pe(spec: &Spec) -> Vec<u8> {
    let (rdata, imp_rva, imp_size, exp_rva, exp_size) = build_rdata(spec);
    let reloc = build_reloc(spec);
    let mut pdata = Vec::new();
    for (b, p) in &spec.pdata {
        p32(&mut pdata, *b);
        p32(&mut pdata, *p);
    }
    let rsrc = if spec.resources.is_empty() {
        Vec::new()
    } else {
        build_rsrc(spec)
    };
    let mut rdata = rdata;
    if let Some(t) = &spec.tls {
        let at = 0x20;
        for (i, v) in t.iter().enumerate() {
            put32(&mut rdata, at + i * 4, *v);
        }
    }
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
    if !rsrc.is_empty() {
        parts.push((".rsrc", RSRC, rsrc.clone(), 0x4000_0040));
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
    p16(&mut out, if spec.dll { 0x2102 } else { 0x0102 });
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
    p32(&mut out, FILE_ALIGN as u32);
    p16(&mut out, 4);
    p16(&mut out, 0);
    p16(&mut out, 0);
    p16(&mut out, 0);
    p16(&mut out, spec.version.0);
    p16(&mut out, spec.version.1);
    p32(&mut out, 0);
    let image_size = 0x6000u32;
    p32(&mut out, image_size);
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
    let mut dirs = [(0u32, 0u32); 16];
    dirs[0] = (exp_rva, exp_size);
    dirs[1] = (imp_rva, imp_size);
    if !rsrc.is_empty() {
        dirs[2] = (RSRC, rsrc.len() as u32);
    }
    if !pdata.is_empty() {
        dirs[3] = (PDATA, pdata.len() as u32);
    }
    if !reloc.is_empty() {
        dirs[5] = (RELOC, reloc.len() as u32);
    }
    if spec.tls.is_some() {
        dirs[9] = (RDATA + 0x20, 24);
    }
    for (a, b) in dirs {
        p32(&mut out, a);
        p32(&mut out, b);
    }
    let mut raw_at = HEADERS;
    let mut bodies = Vec::new();
    for (name, rva, data, flags) in &parts {
        let mut n = [0u8; 8];
        n[..name.len()].copy_from_slice(name.as_bytes());
        out.extend_from_slice(&n);
        p32(&mut out, data.len() as u32);
        p32(&mut out, *rva);
        p32(&mut out, align(data.len(), FILE_ALIGN) as u32);
        p32(&mut out, raw_at as u32);
        p32(&mut out, 0);
        p32(&mut out, 0);
        p16(&mut out, 0);
        p16(&mut out, 0);
        p32(&mut out, *flags);
        raw_at += align(data.len(), FILE_ALIGN);
        bodies.push(data);
    }
    pad(&mut out, HEADERS);
    for b in bodies {
        out.extend_from_slice(b);
        let to = align(out.len(), FILE_ALIGN);
        pad(&mut out, to);
    }
    out
}

pub fn cab_with(folders: &[CabFolder<'_>]) -> Vec<u8> {
    let mut b = ::cab::CabinetBuilder::new();
    for (ctype, files) in folders {
        let f = b.add_folder(*ctype);
        for (name, _) in files {
            f.add_file(name.to_string());
        }
    }
    let mut w = b.build(Cursor::new(Vec::new())).unwrap();
    let mut i = 0;
    let flat: Vec<&Vec<u8>> = folders
        .iter()
        .flat_map(|(_, f)| f.iter().map(|(_, d)| d))
        .collect();
    while let Some(mut file) = w.next_file().unwrap() {
        file.write_all(flat[i]).unwrap();
        i += 1;
    }
    w.finish().unwrap().into_inner()
}

pub struct BinSetup {
    pub app: &'static str,
    pub provider: &'static str,
    pub unsupported: Vec<&'static str>,
    pub cpu: u32,
    pub os_min: (u32, u32),
    pub os_max: (u32, u32),
    pub build: (u32, u32),
    pub strings: Vec<(u16, &'static str)>,
    pub dirs: Vec<(u16, Vec<u16>)>,
    pub files: Vec<(u16, u16, u32, &'static str)>,
    pub hives: Vec<(u16, u16, Vec<u16>)>,
    pub keys: Vec<(u16, u16, u16, u32, Vec<u8>)>,
    pub links: Vec<(u16, u16, u16, u16, Vec<u16>)>,
}

pub fn bin_setup() -> BinSetup {
    BinSetup {
        app: "Sample App",
        provider: "Relift",
        unsupported: vec!["HPC", "PALM PC2"],
        cpu: 2577,
        os_min: (3, 0),
        os_max: (0, 0),
        build: (0, 0),
        strings: vec![
            (1, "Program Files"),
            (2, "Sample"),
            (3, "Software"),
            (4, "Relift"),
            (5, "Sample App.lnk"),
        ],
        dirs: vec![(1, vec![1, 2]), (2, vec![1, 2, 3])],
        files: vec![
            (1, 1, 0x0000_0002, "sample.exe"),
            (2, 2, 0x8000_0000, "data.bin"),
        ],
        hives: vec![(1, 3, vec![3, 4, 2])],
        keys: vec![
            (
                1,
                1,
                0,
                0x0001_0001,
                [b"Count\0".as_slice(), &7u32.to_le_bytes()].concat(),
            ),
            (2, 1, 1, 0, b"Path\0%InstallDir%\\sample.exe\0".to_vec()),
            (3, 1, 0, 0x0001_0000, b"List\0one\0two\0\0".to_vec()),
            (
                4,
                1,
                0,
                0x0000_0001,
                [b"Raw\0".as_slice(), &[1u8, 2, 3]].concat(),
            ),
        ],
        links: vec![(1, 11, 1, 1, vec![5])],
    }
}

pub fn build_setup(s: &BinSetup) -> Vec<u8> {
    let mut body = Vec::new();
    let at = |body: &mut Vec<u8>| 100 + body.len();
    let app_off = at(&mut body);
    body.extend_from_slice(s.app.as_bytes());
    body.push(0);
    let prov_off = at(&mut body);
    body.extend_from_slice(s.provider.as_bytes());
    body.push(0);
    let unsup_off = at(&mut body);
    for u in &s.unsupported {
        body.extend_from_slice(u.as_bytes());
        body.push(0);
    }
    body.push(0);
    let unsup_len = at(&mut body) - unsup_off;
    let strings_off = at(&mut body);
    for (id, t) in &s.strings {
        p16(&mut body, *id);
        p16(&mut body, t.len() as u16 + 1);
        body.extend_from_slice(t.as_bytes());
        body.push(0);
    }
    let dirs_off = at(&mut body);
    for (id, list) in &s.dirs {
        p16(&mut body, *id);
        p16(&mut body, (list.len() as u16 + 1) * 2);
        for v in list {
            p16(&mut body, *v);
        }
        p16(&mut body, 0);
    }
    let files_off = at(&mut body);
    for (id, dir, flags, name) in &s.files {
        p16(&mut body, *id);
        p16(&mut body, *dir);
        p16(&mut body, *id);
        p32(&mut body, *flags);
        p16(&mut body, name.len() as u16 + 1);
        body.extend_from_slice(name.as_bytes());
        body.push(0);
    }
    let hives_off = at(&mut body);
    for (id, root, list) in &s.hives {
        p16(&mut body, *id);
        p16(&mut body, *root);
        p16(&mut body, 0);
        p16(&mut body, (list.len() as u16 + 1) * 2);
        for v in list {
            p16(&mut body, *v);
        }
        p16(&mut body, 0);
    }
    let keys_off = at(&mut body);
    for (id, hive, subst, flags, data) in &s.keys {
        p16(&mut body, *id);
        p16(&mut body, *hive);
        p16(&mut body, *subst);
        p32(&mut body, *flags);
        p16(&mut body, data.len() as u16);
        body.extend_from_slice(data);
    }
    let links_off = at(&mut body);
    for (id, base, target, kind, list) in &s.links {
        p16(&mut body, *id);
        p16(&mut body, 0);
        p16(&mut body, *base);
        p16(&mut body, *target);
        p16(&mut body, *kind);
        p16(&mut body, (list.len() as u16 + 1) * 2);
        for v in list {
            p16(&mut body, *v);
        }
        p16(&mut body, 0);
    }
    let mut h = vec![0u8; 100];
    h[..4].copy_from_slice(b"MSCE");
    put32(&mut h, 8, (100 + body.len()) as u32);
    put32(&mut h, 16, 1);
    put32(&mut h, 20, s.cpu);
    put32(&mut h, 24, s.os_min.0);
    put32(&mut h, 28, s.os_min.1);
    put32(&mut h, 32, s.os_max.0);
    put32(&mut h, 36, s.os_max.1);
    put32(&mut h, 40, s.build.0);
    put32(&mut h, 44, s.build.1);
    let w16 = |h: &mut [u8], at: usize, v: usize| {
        h[at..at + 2].copy_from_slice(&(v as u16).to_le_bytes())
    };
    w16(&mut h, 48, s.strings.len());
    w16(&mut h, 50, s.dirs.len());
    w16(&mut h, 52, s.files.len());
    w16(&mut h, 54, s.hives.len());
    w16(&mut h, 56, s.keys.len());
    w16(&mut h, 58, s.links.len());
    put32(&mut h, 60, strings_off as u32);
    put32(&mut h, 64, dirs_off as u32);
    put32(&mut h, 68, files_off as u32);
    put32(&mut h, 72, hives_off as u32);
    put32(&mut h, 76, keys_off as u32);
    put32(&mut h, 80, links_off as u32);
    w16(&mut h, 84, app_off);
    w16(&mut h, 86, s.app.len() + 1);
    w16(&mut h, 88, prov_off);
    w16(&mut h, 90, s.provider.len() + 1);
    w16(&mut h, 92, unsup_off);
    w16(&mut h, 94, unsup_len);
    h.extend(body);
    h
}

pub fn wide(v: &mut Vec<u8>, s: &str) {
    for c in s.encode_utf16() {
        p16(v, c);
    }
    p16(v, 0);
}

pub fn pad4(v: &mut Vec<u8>) {
    while !v.len().is_multiple_of(4) {
        v.push(0);
    }
}

pub fn res_strings(block_strings: &[&str]) -> Vec<u8> {
    let mut d = Vec::new();
    for i in 0..16 {
        let s = block_strings.get(i).copied().unwrap_or("");
        p16(&mut d, s.encode_utf16().count() as u16);
        for c in s.encode_utf16() {
            p16(&mut d, c);
        }
    }
    d
}

pub fn res_dialog() -> Vec<u8> {
    let mut d = Vec::new();
    p32(&mut d, 0x80C8_0000 | 0x40);
    p32(&mut d, 0);
    p16(&mut d, 2);
    for v in [10u16, 20, 100, 50] {
        p16(&mut d, v);
    }
    p16(&mut d, 0);
    p16(&mut d, 0);
    wide(&mut d, "Hi");
    p16(&mut d, 8);
    wide(&mut d, "Tahoma");
    pad4(&mut d);
    p32(&mut d, 0x5001_0000);
    p32(&mut d, 0);
    for v in [4u16, 5, 30, 12] {
        p16(&mut d, v);
    }
    p16(&mut d, 1);
    p16(&mut d, 0xFFFF);
    p16(&mut d, 0x80);
    wide(&mut d, "OK");
    p16(&mut d, 0);
    pad4(&mut d);
    p32(&mut d, 0x5000_0000);
    p32(&mut d, 0x200);
    for v in [40u16, 5, 20, 12] {
        p16(&mut d, v);
    }
    p16(&mut d, 7);
    wide(&mut d, "MyCtl");
    p16(&mut d, 0xFFFF);
    p16(&mut d, 0x102);
    p16(&mut d, 2);
    d.extend_from_slice(&[7, 8]);
    d
}

pub fn res_dialogex() -> Vec<u8> {
    let mut d = Vec::new();
    p16(&mut d, 1);
    p16(&mut d, 0xFFFF);
    p32(&mut d, 77);
    p32(&mut d, 0x100);
    p32(&mut d, 0x80C8_0000 | 0x48);
    p16(&mut d, 1);
    for v in [1u16, 2, 200, 100] {
        p16(&mut d, v);
    }
    p16(&mut d, 0xFFFF);
    p16(&mut d, 0x65);
    wide(&mut d, "DlgClass");
    wide(&mut d, "Ex");
    p16(&mut d, 9);
    p16(&mut d, 700);
    d.push(1);
    d.push(0);
    wide(&mut d, "Arial");
    pad4(&mut d);
    p32(&mut d, 5);
    p32(&mut d, 0);
    p32(&mut d, 0x5001_0001);
    for v in [3u16, 4, 50, 14] {
        p16(&mut d, v);
    }
    p32(&mut d, 0x1_0002);
    p16(&mut d, 0xFFFF);
    p16(&mut d, 0x81);
    wide(&mut d, "text");
    p16(&mut d, 0);
    d
}

pub fn res_menu() -> Vec<u8> {
    let mut d = Vec::new();
    p16(&mut d, 0);
    p16(&mut d, 0);
    p16(&mut d, 0x10);
    wide(&mut d, "File");
    p16(&mut d, 0);
    p16(&mut d, 100);
    wide(&mut d, "Open");
    p16(&mut d, 0);
    p16(&mut d, 0);
    wide(&mut d, "");
    p16(&mut d, 0x80 | 0x08);
    p16(&mut d, 101);
    wide(&mut d, "Exit");
    p16(&mut d, 0x10 | 0x80);
    wide(&mut d, "Help");
    p16(&mut d, 0x80);
    p16(&mut d, 200);
    wide(&mut d, "About");
    d
}

pub fn res_menuex() -> Vec<u8> {
    let mut d = Vec::new();
    p16(&mut d, 1);
    p16(&mut d, 4);
    p32(&mut d, 55);
    let item = |d: &mut Vec<u8>, ty: u32, st: u32, id: u32, info: u16, text: &str| {
        pad4(d);
        p32(d, ty);
        p32(d, st);
        p32(d, id);
        p16(d, info);
        wide(d, text);
    };
    item(&mut d, 0, 0, 10, 0x01, "File");
    pad4(&mut d);
    p32(&mut d, 66);
    item(&mut d, 0, 0, 11, 0, "New");
    item(&mut d, 0x800, 0, 0, 0, "");
    item(&mut d, 0, 3, 12, 0x80, "Quit");
    item(&mut d, 0, 0, 20, 0x80, "Last");
    d
}

pub fn res_accel() -> Vec<u8> {
    let mut d = Vec::new();
    for (flags, key, cmd) in [(0x01u8, 0x41u16, 300u16), (0x01 | 0x08 | 0x80, 0x53, 301)] {
        d.push(flags);
        d.push(0);
        p16(&mut d, key);
        p16(&mut d, cmd);
        p16(&mut d, 0);
    }
    d
}

pub fn dib(
    w: i32,
    h: i32,
    bpp: u16,
    comp: u32,
    masks: &[u32],
    palette: &[[u8; 3]],
    rows: &[&[u8]],
) -> Vec<u8> {
    let mut d = Vec::new();
    p32(&mut d, 40);
    p32(&mut d, w as u32);
    p32(&mut d, h as u32);
    p16(&mut d, 1);
    p16(&mut d, bpp);
    p32(&mut d, comp);
    p32(&mut d, 0);
    p32(&mut d, 0);
    p32(&mut d, 0);
    p32(&mut d, palette.len() as u32);
    p32(&mut d, 0);
    for m in masks {
        p32(&mut d, *m);
    }
    for c in palette {
        d.extend_from_slice(&[c[2], c[1], c[0], 0]);
    }
    for r in rows {
        d.extend_from_slice(r);
        pad4(&mut d);
    }
    d
}

pub fn png_header(w: u32, h: u32) -> Vec<u8> {
    let mut d = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13];
    d.extend_from_slice(b"IHDR");
    d.extend_from_slice(&w.to_be_bytes());
    d.extend_from_slice(&h.to_be_bytes());
    d.extend_from_slice(&[8, 6, 0, 0, 0]);
    d
}

pub fn res_group(kind: u16, entries: &[(u16, u16, u16)]) -> Vec<u8> {
    let mut d = Vec::new();
    p16(&mut d, 0);
    p16(&mut d, kind);
    p16(&mut d, entries.len() as u16);
    for (w, bpp, id) in entries {
        if kind == 1 {
            d.push(*w as u8);
            d.push(*w as u8);
            d.push(2);
            d.push(0);
        } else {
            p16(&mut d, *w);
            p16(&mut d, *w * 2);
        }
        p16(&mut d, 1);
        p16(&mut d, *bpp);
        p32(&mut d, 100);
        p16(&mut d, *id);
    }
    d
}

pub struct VBlock {
    pub key: &'static str,
    pub text: bool,
    pub value: Vec<u8>,
    pub value_len: u16,
    pub children: Vec<VBlock>,
}

pub fn vblock(b: &VBlock) -> Vec<u8> {
    let mut body = Vec::new();
    wide(&mut body, b.key);
    let mut d = vec![0; 6];
    d.extend(body);
    pad4(&mut d);
    d.extend_from_slice(&b.value);
    for c in &b.children {
        pad4(&mut d);
        d.extend(vblock(c));
    }
    let len = d.len() as u16;
    d[0..2].copy_from_slice(&len.to_le_bytes());
    d[2..4].copy_from_slice(&b.value_len.to_le_bytes());
    d[4..6].copy_from_slice(&u16::from(b.text).to_le_bytes());
    d
}

pub fn vstring(key: &'static str, value: &str) -> VBlock {
    let mut v = Vec::new();
    wide(&mut v, value);
    VBlock {
        key,
        text: true,
        value_len: (v.len() / 2) as u16,
        value: v,
        children: vec![],
    }
}

pub fn res_version() -> Vec<u8> {
    let mut fixed = Vec::new();
    for v in [
        0xFEEF_04BDu32,
        0x0001_0000,
        0x0001_0002,
        0x0003_0004,
        0x0001_0000,
        0x0002_0000,
        0x3F,
        0,
        0x0004_0004,
        1,
        0,
        0,
        0,
    ] {
        p32(&mut fixed, v);
    }
    let table = VBlock {
        key: "040904B0",
        text: true,
        value: vec![],
        value_len: 0,
        children: vec![
            vstring("FileDescription", "Sample"),
            vstring("CompanyName", "Acme"),
        ],
    };
    let sfi = VBlock {
        key: "StringFileInfo",
        text: true,
        value: vec![],
        value_len: 0,
        children: vec![table],
    };
    let mut tr = Vec::new();
    p16(&mut tr, 0x409);
    p16(&mut tr, 0x4B0);
    let vfi = VBlock {
        key: "VarFileInfo",
        text: true,
        value: vec![],
        value_len: 0,
        children: vec![VBlock {
            key: "Translation",
            text: false,
            value_len: 4,
            value: tr,
            children: vec![],
        }],
    };
    vblock(&VBlock {
        key: "VS_VERSION_INFO",
        text: false,
        value_len: 52,
        value: fixed,
        children: vec![sfi, vfi],
    })
}

pub fn res_menubar() -> Vec<u8> {
    let mut d = Vec::new();
    p16(&mut d, 0x7C);
    p16(&mut d, 2);
    for v in [0xFFFEu16, 0x9C56, 4, 0x10, 0x9C58, 0, 0xFFFF] {
        p16(&mut d, v);
    }
    for v in [0xFFFEu16, 0x9C57, 4, 0x18, 0x9C59, 0, 0] {
        p16(&mut d, v);
    }
    d
}
