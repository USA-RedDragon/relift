//! Builds small RPX files for tests: a code section, a data section, one
//! import section with its symbols, a symbol table and relocations, with the
//! sections deflated and the CRC table filled in.

use std::io::Write;

use flate2::Compression;
use flate2::Crc;
use flate2::write::ZlibEncoder;

/// One relocation: where, what, which symbol, addend.
#[derive(Debug, Clone, Copy)]
pub struct Rel {
    /// Address of the word.
    pub at: u32,
    /// ELF type.
    pub kind: u32,
    /// Symbol index (0 is the null symbol; imports start at 1).
    pub sym: u32,
    /// Addend.
    pub addend: i32,
}

/// What to build.
#[derive(Debug, Clone, Default)]
pub struct Spec {
    /// Code at `0x0200_0000`.
    pub text: Vec<u8>,
    /// Data at `0x1000_0000`.
    pub data: Vec<u8>,
    /// Function imports of module `coreinit` (symbols 1..).
    pub imports: Vec<String>,
    /// Relocations in the code.
    pub text_rels: Vec<Rel>,
    /// Relocations in the data.
    pub data_rels: Vec<Rel>,
    /// Flip a byte of the stored code so its CRC fails.
    pub corrupt_crc: bool,
}

fn deflate(d: &[u8]) -> Vec<u8> {
    let mut out = (d.len() as u32).to_be_bytes().to_vec();
    let mut z = ZlibEncoder::new(Vec::new(), Compression::default());
    z.write_all(d).expect("in-memory write");
    out.extend(z.finish().expect("in-memory finish"));
    out
}

fn crc(d: &[u8]) -> u32 {
    let mut c = Crc::new();
    c.update(d);
    c.sum()
}

fn rela(rels: &[Rel]) -> Vec<u8> {
    let mut v = Vec::new();
    for r in rels {
        v.extend(r.at.to_be_bytes());
        v.extend(((r.sym << 8) | r.kind).to_be_bytes());
        v.extend(r.addend.to_be_bytes());
    }
    v
}

/// Builds the file. Sections: 1 `.text`, 2 `.data`, 3 `.rela.text`,
/// 4 `.rela.data`, 5 `.fimport_coreinit`, 6 `.symtab`, 7 `.strtab`,
/// 8 `.shstrtab`, 9 `.rplcrcs`.
pub fn build(spec: &Spec) -> Vec<u8> {
    let mut shstr = vec![0u8];
    let mut name = |s: &str| {
        let o = shstr.len() as u32;
        shstr.extend(s.as_bytes());
        shstr.push(0);
        o
    };
    let n_text = name(".text");
    let n_data = name(".data");
    let n_rt = name(".rela.text");
    let n_rd = name(".rela.data");
    let n_imp = name(".fimport_coreinit");
    let n_sym = name(".symtab");
    let n_str = name(".strtab");
    let n_shs = name(".shstrtab");
    let n_crc = name(".rplcrcs");

    let mut strtab = vec![0u8];
    let mut symtab = vec![0u8; 16];
    for imp in &spec.imports {
        let o = strtab.len() as u32;
        strtab.extend(imp.as_bytes());
        strtab.push(0);
        symtab.extend(o.to_be_bytes());
        symtab.extend(0u32.to_be_bytes());
        symtab.extend(0u32.to_be_bytes());
        symtab.push(0x12);
        symtab.push(0);
        symtab.extend(5u16.to_be_bytes());
    }
    let mut imp = Vec::new();
    imp.extend(1u32.to_be_bytes());
    imp.extend(0u32.to_be_bytes());
    imp.extend(b"coreinit\0");

    // (name, type, flags, addr, link, info, align, data)
    let secs: Vec<(u32, u32, u32, u32, u32, u32, u32, Vec<u8>)> = vec![
        (
            n_text,
            1,
            0x0800_0006,
            0x0200_0000,
            0,
            0,
            32,
            spec.text.clone(),
        ),
        (
            n_data,
            1,
            0x0800_0003,
            0x1000_0000,
            0,
            0,
            32,
            spec.data.clone(),
        ),
        (n_rt, 4, 0x0800_0000, 0, 6, 1, 4, rela(&spec.text_rels)),
        (n_rd, 4, 0x0800_0000, 0, 6, 2, 4, rela(&spec.data_rels)),
        (n_imp, 0x8000_0002, 0x0800_0006, 0xC000_0000, 0, 0, 4, imp),
        (n_sym, 2, 0x0800_0002, 0xC000_1000, 7, 1, 4, symtab),
        (n_str, 3, 0x0800_0002, 0xC000_2000, 0, 0, 1, strtab),
        (n_shs, 3, 0x0800_0002, 0xC000_3000, 0, 0, 1, shstr),
    ];
    let mut crcs = vec![0u8; 4];
    for s in &secs {
        crcs.extend(crc(&s.7).to_be_bytes());
    }
    crcs.extend([0; 4]);

    let mut file = vec![0u8; 52];
    let mut headers: Vec<[u32; 10]> = vec![[0; 10]];
    let stored = |file: &mut Vec<u8>, d: &[u8]| -> (u32, u32) {
        let o = file.len() as u32;
        file.extend(d);
        (o, d.len() as u32)
    };
    for (i, s) in secs.iter().enumerate() {
        let mut body = deflate(&s.7);
        if spec.corrupt_crc && i == 0 {
            // Inflates to different bytes: re-deflate with a changed first byte.
            let mut t = s.7.clone();
            if let Some(b) = t.first_mut() {
                *b ^= 0xFF;
            }
            body = deflate(&t);
        }
        let (o, n) = stored(&mut file, &body);
        headers.push([
            s.0,
            s.1,
            s.2,
            s.3,
            o,
            n,
            s.4,
            s.5,
            s.6,
            if s.1 == 2 { 16 } else { 0 },
        ]);
    }
    let (o, n) = stored(&mut file, &crcs);
    headers.push([n_crc, 0x8000_0003, 0, 0, o, n, 0, 0, 4, 4]);
    while !file.len().is_multiple_of(4) {
        file.push(0);
    }
    let shoff = file.len() as u32;
    for h in &headers {
        for w in h {
            file.extend(w.to_be_bytes());
        }
    }
    file[..16].copy_from_slice(&[
        0x7f, b'E', b'L', b'F', 1, 2, 1, 0xCA, 0xFE, 0, 0, 0, 0, 0, 0, 0,
    ]);
    file[16..18].copy_from_slice(&0xFE01u16.to_be_bytes());
    file[18..20].copy_from_slice(&20u16.to_be_bytes());
    file[20..24].copy_from_slice(&1u32.to_be_bytes());
    file[24..28].copy_from_slice(&0x0200_0000u32.to_be_bytes());
    file[32..36].copy_from_slice(&shoff.to_be_bytes());
    file[40..42].copy_from_slice(&52u16.to_be_bytes());
    file[46..48].copy_from_slice(&40u16.to_be_bytes());
    file[48..50].copy_from_slice(&(headers.len() as u16).to_be_bytes());
    file[50..52].copy_from_slice(&8u16.to_be_bytes());
    file
}
