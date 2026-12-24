//! SHBIN files: a DVLB header, one DVLP (the program words and operand
//! descriptors every entry point shares) and DVLEs (entry points with their
//! constants, output map, uniforms and geometry shader settings).
//!
//! Layouts are 3dbrew's "SHBIN" page and libctru's `shbin.h` (zlib); field
//! names follow libctru. All words are little-endian.

use crate::decode::Program;

/// A DVLE constant (libctru `DVLE_constEntry_s`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Constant {
    /// `b<reg>` = value.
    Bool { reg: u8, value: bool },
    /// `i<reg>` = (x, y, z, w), unsigned bytes.
    Int { reg: u8, value: [u8; 4] },
    /// `c<reg>` = four 24-bit floats as their 1.7.16 bits.
    Float { reg: u8, value: [u32; 4] },
}

/// An output semantic (libctru `DVLE_outputAttribute_t`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Semantic {
    Position,
    NormalQuat,
    Color,
    TexCoord0,
    TexCoord0W,
    TexCoord1,
    TexCoord2,
    View,
    Dummy,
    Other(u16),
}

impl Semantic {
    pub fn from_raw(raw: u16) -> Semantic {
        match raw {
            0 => Semantic::Position,
            1 => Semantic::NormalQuat,
            2 => Semantic::Color,
            3 => Semantic::TexCoord0,
            4 => Semantic::TexCoord0W,
            5 => Semantic::TexCoord1,
            6 => Semantic::TexCoord2,
            8 => Semantic::View,
            9 => Semantic::Dummy,
            n => Semantic::Other(n),
        }
    }

    pub fn raw(self) -> u16 {
        match self {
            Semantic::Position => 0,
            Semantic::NormalQuat => 1,
            Semantic::Color => 2,
            Semantic::TexCoord0 => 3,
            Semantic::TexCoord0W => 4,
            Semantic::TexCoord1 => 5,
            Semantic::TexCoord2 => 6,
            Semantic::View => 8,
            Semantic::Dummy => 9,
            Semantic::Other(n) => n,
        }
    }

    /// picasso's `.out` property name.
    pub fn name(self) -> Option<&'static str> {
        Some(match self {
            Semantic::Position => "position",
            Semantic::NormalQuat => "normalquat",
            Semantic::Color => "color",
            Semantic::TexCoord0 => "texcoord0",
            Semantic::TexCoord0W => "texcoord0w",
            Semantic::TexCoord1 => "texcoord1",
            Semantic::TexCoord2 => "texcoord2",
            Semantic::View => "view",
            Semantic::Dummy => "dummy",
            Semantic::Other(_) => return None,
        })
    }

    /// The first GPUREG_SH_OUTMAP component id and how many components
    /// the semantic has, as libctru's `DVLE_GenerateOutmap` assigns them
    /// (none for dummy and unknown types).
    pub fn outmap(self) -> Option<(u8, u8)> {
        Some(match self {
            Semantic::Position => (0x00, 4),
            Semantic::NormalQuat => (0x04, 4),
            Semantic::Color => (0x08, 4),
            Semantic::TexCoord0 => (0x0C, 2),
            Semantic::TexCoord0W => (0x10, 1),
            Semantic::TexCoord1 => (0x0E, 2),
            Semantic::TexCoord2 => (0x16, 2),
            Semantic::View => (0x12, 3),
            Semantic::Dummy | Semantic::Other(_) => return None,
        })
    }
}

/// A DVLE output table entry: register `o<reg>`'s components in `mask`
/// (bit 0 = x) carry `semantic`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Output {
    pub semantic: Semantic,
    pub reg: u16,
    pub mask: u8,
}

/// A DVLE uniform table entry over the unified register space (3dbrew:
/// 0x00-0x0F v, 0x10-0x6F c, 0x70-0x73 i, 0x78-0x87 b).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Uniform {
    pub name: String,
    pub start: u16,
    pub end: u16,
}

/// The shader type of a DVLE.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Geometry,
}

/// The geometry shader mode (libctru `DVLE_geoShaderMode`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GshMode {
    Point,
    Variable,
    Fixed,
    Other(u8),
}

/// One DVLE.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dvle {
    pub version: u16,
    pub stage: Stage,
    pub merge_outmaps: bool,
    pub main: u32,
    pub endmain: u32,
    pub input_mask: u16,
    pub output_mask: u16,
    pub gsh_mode: GshMode,
    pub gsh_fixed_vtx_start: u8,
    pub gsh_variable_vtx_num: u8,
    pub gsh_fixed_vtx_num: u8,
    pub constants: Vec<Constant>,
    /// Label table entries: (id, offset in words, size in words or
    /// `u32::MAX`, symbol).
    pub labels: Vec<(u16, u32, u32, String)>,
    pub outputs: Vec<Output>,
    pub uniforms: Vec<Uniform>,
}

impl Dvle {
    /// The GPUREG_SH_OUTMAP_O* words and the total, as libctru computes
    /// them: one word per output register written, a component id per
    /// byte, 0x1F for none.
    pub fn outmap(&self) -> (u32, [u32; 7]) {
        let mut data = [0x1f1f_1f1fu32; 16];
        let mut used = 0u32;
        for o in &self.outputs {
            let r = o.reg as usize & 15;
            used |= 1 << r;
            let Some((mut sem, num)) = o.semantic.outmap() else {
                continue;
            };
            let mut k = 0;
            for j in 0..4 {
                if k < num && o.mask >> j & 1 != 0 {
                    data[r] = data[r] & !(0xff << (8 * j)) | u32::from(sem) << (8 * j);
                    sem += 1;
                    k += 1;
                }
            }
        }
        let mut out = [0x1f1f_1f1f; 7];
        let mut n = 0;
        for (r, &d) in data.iter().enumerate() {
            if used >> r & 1 != 0 && n < 7 {
                out[n] = d;
                n += 1;
            }
        }
        (n as u32, out)
    }
}

/// A parsed SHBIN.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Shbin {
    pub dvlp_version: u32,
    pub program: Program,
    /// The descriptor table's high words (3dbrew gives 8-byte entries; the
    /// descriptor is the low word).
    pub desc_high: Vec<u32>,
    pub dvles: Vec<Dvle>,
}

/// A parse failure, naming the structure and offset.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(pub String);

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

struct R<'a>(&'a [u8]);

impl R<'_> {
    fn bytes(&self, at: usize, n: usize, what: &str) -> Result<&[u8], Error> {
        self.0
            .get(
                at..at
                    .checked_add(n)
                    .ok_or_else(|| Error(format!("{what}: overflow")))?,
            )
            .ok_or_else(|| Error(format!("{what} at {at:#x} is past the end")))
    }
    fn u8(&self, at: usize, what: &str) -> Result<u8, Error> {
        Ok(self.bytes(at, 1, what)?[0])
    }
    fn u16(&self, at: usize, what: &str) -> Result<u16, Error> {
        let b = self.bytes(at, 2, what)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }
    fn u32(&self, at: usize, what: &str) -> Result<u32, Error> {
        let b = self.bytes(at, 4, what)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }
    fn cstr(&self, at: usize, limit: usize, what: &str) -> Result<String, Error> {
        let b = self.bytes(at, limit.saturating_sub(at), what)?;
        let n = b.iter().position(|&c| c == 0).unwrap_or(b.len());
        Ok(String::from_utf8_lossy(&b[..n]).into_owned())
    }
}

/// Parses a SHBIN.
pub fn parse(data: &[u8]) -> Result<Shbin, Error> {
    let r = R(data);
    if r.bytes(0, 4, "DVLB magic")? != b"DVLB" {
        return Err(Error("not a DVLB".into()));
    }
    let n = r.u32(4, "DVLE count")? as usize;
    if n > 64 {
        return Err(Error(format!("{n} DVLEs")));
    }
    let mut offs = Vec::with_capacity(n);
    for i in 0..n {
        offs.push(r.u32(8 + 4 * i, "DVLE offset")? as usize);
    }
    let p = 8 + 4 * n;
    if r.bytes(p, 4, "DVLP magic")? != b"DVLP" {
        return Err(Error(format!("no DVLP at {p:#x}")));
    }
    let dvlp_version = r.u32(p + 4, "DVLP version")?;
    let code_off = p + r.u32(p + 8, "code offset")? as usize;
    let code_len = r.u32(p + 12, "code size")? as usize;
    let desc_off = p + r.u32(p + 16, "descriptor offset")? as usize;
    let desc_len = r.u32(p + 20, "descriptor count")? as usize;
    if code_len > 0x1_0000 || desc_len > 0x1_0000 {
        return Err(Error("DVLP sizes out of range".into()));
    }
    let mut code = Vec::with_capacity(code_len);
    for i in 0..code_len {
        code.push(r.u32(code_off + 4 * i, "program word")?);
    }
    let mut descs = Vec::with_capacity(desc_len);
    let mut desc_high = Vec::with_capacity(desc_len);
    for i in 0..desc_len {
        descs.push(r.u32(desc_off + 8 * i, "operand descriptor")?);
        desc_high.push(r.u32(desc_off + 8 * i + 4, "operand descriptor")?);
    }
    let mut dvles = Vec::with_capacity(n);
    for &e in &offs {
        dvles.push(parse_dvle(&r, e)?);
    }
    Ok(Shbin {
        dvlp_version,
        program: Program::new(code, descs),
        desc_high,
        dvles,
    })
}

fn parse_dvle(r: &R<'_>, e: usize) -> Result<Dvle, Error> {
    if r.bytes(e, 4, "DVLE magic")? != b"DVLE" {
        return Err(Error(format!("no DVLE at {e:#x}")));
    }
    let table = |at: usize, what: &str| -> Result<(usize, usize), Error> {
        let off = r.u32(e + at, what)? as usize;
        let n = r.u32(e + at + 4, what)? as usize;
        if n > 0x1_0000 {
            return Err(Error(format!("{what}: {n} entries")));
        }
        Ok((e + off, n))
    };
    let stage = match r.u8(e + 6, "shader type")? {
        0 => Stage::Vertex,
        _ => Stage::Geometry,
    };
    let (cst, ncst) = table(0x18, "constant table")?;
    let (lbl, nlbl) = table(0x20, "label table")?;
    let (out, nout) = table(0x28, "output table")?;
    let (uni, nuni) = table(0x30, "uniform table")?;
    let (sym, nsym) = table(0x38, "symbol table")?;
    let sym_end = sym + nsym;
    let mut constants = Vec::with_capacity(ncst);
    for i in 0..ncst {
        let a = cst + 20 * i;
        let ty = r.u16(a, "constant type")?;
        let reg = r.u16(a + 2, "constant register")? as u8;
        constants.push(match ty {
            0 => Constant::Bool {
                reg,
                value: r.u8(a + 4, "bool constant")? != 0,
            },
            1 => {
                let b = r.bytes(a + 4, 4, "int constant")?;
                Constant::Int {
                    reg,
                    value: [b[0], b[1], b[2], b[3]],
                }
            }
            2 => {
                let mut v = [0; 4];
                for (k, x) in v.iter_mut().enumerate() {
                    *x = r.u32(a + 4 + 4 * k, "float constant")? & 0xff_ffff;
                }
                Constant::Float { reg, value: v }
            }
            t => return Err(Error(format!("constant type {t} at {a:#x}"))),
        });
    }
    let mut labels = Vec::with_capacity(nlbl);
    for i in 0..nlbl {
        let a = lbl + 16 * i;
        let so = r.u32(a + 12, "label symbol")? as usize;
        labels.push((
            r.u16(a, "label id")?,
            r.u32(a + 4, "label offset")?,
            r.u32(a + 8, "label size")?,
            r.cstr(sym + so, sym_end, "label symbol")?,
        ));
    }
    let mut outputs = Vec::with_capacity(nout);
    for i in 0..nout {
        let a = out + 8 * i;
        outputs.push(Output {
            semantic: Semantic::from_raw(r.u16(a, "output type")?),
            reg: r.u16(a + 2, "output register")?,
            mask: r.u8(a + 4, "output mask")?,
        });
    }
    let mut uniforms = Vec::with_capacity(nuni);
    for i in 0..nuni {
        let a = uni + 8 * i;
        let so = r.u32(a, "uniform symbol")? as usize;
        uniforms.push(Uniform {
            name: r.cstr(sym + so, sym_end, "uniform symbol")?,
            start: r.u16(a + 4, "uniform start")?,
            end: r.u16(a + 6, "uniform end")?,
        });
    }
    let gsh_mode = match r.u8(e + 0x14, "geometry mode")? {
        0 => GshMode::Point,
        1 => GshMode::Variable,
        2 => GshMode::Fixed,
        n => GshMode::Other(n),
    };
    Ok(Dvle {
        version: r.u16(e + 4, "DVLE version")?,
        stage,
        merge_outmaps: r.u8(e + 7, "merge flag")? != 0,
        main: r.u32(e + 8, "main offset")?,
        endmain: r.u32(e + 12, "endmain offset")?,
        input_mask: r.u16(e + 0x10, "input mask")?,
        output_mask: r.u16(e + 0x12, "output mask")?,
        gsh_mode,
        gsh_fixed_vtx_start: r.u8(e + 0x15, "fixed vertex start")?,
        gsh_variable_vtx_num: r.u8(e + 0x16, "variable vertex count")?,
        gsh_fixed_vtx_num: r.u8(e + 0x17, "fixed vertex count")?,
        constants,
        labels,
        outputs,
        uniforms,
    })
}
