//! GFD files (`.gsh`, Gfx2): the vertex and pixel shaders a GX2 program
//! loads. The container layout (big-endian headers, BLK{ blocks, the }BLK
//! relocation trailer whose patch table lists the pointer fields, and
//! pointer values tagged 0xD06 for data and 0xCA7 for strings) follows
//! wut's `libgfd` (`include/gfd.h`, `src/gfd.c`, zlib licence); the shader
//! structures are wut's `gx2/shaders.h` (`GX2VertexShader` 0x134 bytes,
//! `GX2PixelShader` 0xE8 bytes). Program blocks hold the microcode as
//! little-endian doublewords (§10 of the R700 ISA), returned as `u32`s.

use std::fmt;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

fn err<T>(s: impl Into<String>) -> Result<T, Error> {
    Err(Error(s.into()))
}

pub const MAGIC: u32 = 0x4766_7832; // "Gfx2"
pub const BLOCK_MAGIC: u32 = 0x424C_4B7B; // "BLK{"
pub const RELOC_MAGIC: u32 = 0x7D42_4C4B; // "}BLK"
const TAG_MASK: u32 = 0xFFF0_0000;
const TAG_DATA: u32 = 0xD060_0000;
const TAG_TEXT: u32 = 0xCA70_0000;

/// GFD block types (wut `GFDBlockType`).
pub mod block {
    pub const END_OF_FILE: u32 = 1;
    pub const PADDING: u32 = 2;
    pub const VERTEX_SHADER_HEADER: u32 = 3;
    pub const VERTEX_SHADER_PROGRAM: u32 = 5;
    pub const PIXEL_SHADER_HEADER: u32 = 6;
    pub const PIXEL_SHADER_PROGRAM: u32 = 7;
    pub const GEOMETRY_SHADER_HEADER: u32 = 8;
    pub const GEOMETRY_SHADER_PROGRAM: u32 = 9;
    pub const GEOMETRY_SHADER_COPY_PROGRAM: u32 = 10;
    pub const TEXTURE_HEADER: u32 = 11;
    pub const TEXTURE_IMAGE: u32 = 12;
    pub const TEXTURE_MIPMAP: u32 = 13;
    pub const COMPUTE_SHADER_HEADER: u32 = 14;
    pub const COMPUTE_SHADER_PROGRAM: u32 = 15;
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    pub ty: u32,
    pub id: u32,
    pub index: u32,
    pub data: Vec<u8>,
}

/// GX2ShaderMode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    UniformRegister,
    UniformBlock,
    GeometryShader,
    ComputeShader,
}

impl Mode {
    fn of(v: u32) -> Result<Mode, Error> {
        Ok(match v {
            0 => Mode::UniformRegister,
            1 => Mode::UniformBlock,
            2 => Mode::GeometryShader,
            3 => Mode::ComputeShader,
            _ => return err(format!("shader mode {v}")),
        })
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UniformBlock {
    pub name: String,
    pub offset: u32,
    pub size: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UniformVar {
    pub name: String,
    pub ty: u32,
    pub count: u32,
    pub offset: u32,
    pub block: i32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct InitialValue {
    pub value: [f32; 4],
    pub offset: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LoopVar {
    pub offset: u32,
    pub value: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SamplerVar {
    pub name: String,
    pub ty: u32,
    pub location: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AttribVar {
    pub name: String,
    pub ty: u32,
    pub count: u32,
    pub location: u32,
}

/// What both shader stages carry besides their registers.
#[derive(Clone, Debug, PartialEq, Default)]
pub struct Common {
    pub uniform_blocks: Vec<UniformBlock>,
    pub uniform_vars: Vec<UniformVar>,
    pub initial_values: Vec<InitialValue>,
    pub loop_vars: Vec<LoopVar>,
    pub sampler_vars: Vec<SamplerVar>,
}

/// GX2VertexShader registers (wut `gx2/shaders.h`).
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct VsRegs {
    pub sq_pgm_resources_vs: u32,
    pub vgt_primitiveid_en: u32,
    pub spi_vs_out_config: u32,
    pub num_spi_vs_out_id: u32,
    pub spi_vs_out_id: [u32; 10],
    pub pa_cl_vs_out_cntl: u32,
    pub sq_vtx_semantic_clear: u32,
    pub num_sq_vtx_semantic: u32,
    pub sq_vtx_semantic: [u32; 32],
    pub vgt_strmout_buffer_en: u32,
    pub vgt_vertex_reuse_block_cntl: u32,
    pub vgt_hos_reuse_depth: u32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct VertexShader {
    pub regs: VsRegs,
    pub mode: Mode,
    pub common: Common,
    pub attrib_vars: Vec<AttribVar>,
    pub ring_item_size: u32,
    pub has_stream_out: bool,
    pub stream_out_stride: [u32; 4],
    /// The microcode as doublewords.
    pub program: Vec<u32>,
}

/// GX2PixelShader registers (wut `gx2/shaders.h`).
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct PsRegs {
    pub sq_pgm_resources_ps: u32,
    pub sq_pgm_exports_ps: u32,
    pub spi_ps_in_control_0: u32,
    pub spi_ps_in_control_1: u32,
    pub num_spi_ps_input_cntl: u32,
    pub spi_ps_input_cntls: [u32; 32],
    pub cb_shader_mask: u32,
    pub cb_shader_control: u32,
    pub db_shader_control: u32,
    pub spi_input_z: u32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct PixelShader {
    pub regs: PsRegs,
    pub mode: Mode,
    pub common: Common,
    pub program: Vec<u32>,
}

/// A parsed GFD file.
#[derive(Clone, Debug, PartialEq)]
pub struct File {
    pub major: u32,
    pub minor: u32,
    pub gpu_version: u32,
    pub blocks: Vec<Block>,
    pub vertex_shaders: Vec<VertexShader>,
    pub pixel_shaders: Vec<PixelShader>,
}

fn be(b: &[u8], at: usize) -> Result<u32, Error> {
    b.get(at..at + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or_else(|| Error(format!("read past the end at {at:#x}")))
}

/// A header block's data with its relocation trailer resolved: pointer
/// fields named in the patch table hold offsets into the data.
struct Header<'a> {
    data: &'a [u8],
    patched: Vec<usize>,
}

impl<'a> Header<'a> {
    fn new(data: &'a [u8]) -> Result<Header<'a>, Error> {
        if data.len() < 0x28 {
            return err("header block without a relocation trailer");
        }
        let r = data.len() - 0x28;
        if be(data, r)? != RELOC_MAGIC {
            return err("header block relocation magic");
        }
        let count = be(data, r + 0x20)? as usize;
        let table = be(data, r + 0x24)?;
        if table & TAG_MASK != TAG_DATA {
            return err(format!("patch table offset {table:#x} is not data"));
        }
        let table = (table & !TAG_MASK) as usize;
        let mut patched = Vec::new();
        for k in 0..count {
            let off = be(data, table + 4 * k)?;
            if off == 0 {
                continue;
            }
            let t = off & TAG_MASK;
            if t != TAG_DATA && t != TAG_TEXT {
                return err(format!("patch entry {off:#x}"));
            }
            patched.push((off & !TAG_MASK) as usize);
        }
        Ok(Header { data, patched })
    }

    fn u32(&self, at: usize) -> Result<u32, Error> {
        be(self.data, at)
    }

    /// The offset a pointer field at `at` points to, or None for null.
    fn ptr(&self, at: usize) -> Result<Option<usize>, Error> {
        let v = self.u32(at)?;
        if v == 0 {
            return Ok(None);
        }
        if !self.patched.contains(&at) {
            return err(format!(
                "pointer at {at:#x} ({v:#x}) is not in the patch table"
            ));
        }
        let t = v & TAG_MASK;
        if t != TAG_DATA && t != TAG_TEXT {
            return err(format!("pointer at {at:#x} has tag {v:#x}"));
        }
        Ok(Some((v & !TAG_MASK) as usize))
    }

    fn string(&self, at: usize) -> Result<String, Error> {
        let Some(p) = self.ptr(at)? else {
            return Ok(String::new());
        };
        let s = self
            .data
            .get(p..)
            .ok_or_else(|| Error(format!("string at {p:#x} past the block")))?;
        let n = s
            .iter()
            .position(|&c| c == 0)
            .ok_or_else(|| Error("unterminated string".into()))?;
        Ok(String::from_utf8_lossy(&s[..n]).into_owned())
    }

    /// `count` (at `count_at`) records of `size` bytes from the pointer at
    /// `ptr_at`.
    fn array<T>(
        &self,
        count_at: usize,
        ptr_at: usize,
        size: usize,
        f: impl Fn(&Self, usize) -> Result<T, Error>,
    ) -> Result<Vec<T>, Error> {
        let n = self.u32(count_at)? as usize;
        if n == 0 {
            return Ok(Vec::new());
        }
        let Some(p) = self.ptr(ptr_at)? else {
            return err(format!("{n} records behind a null pointer at {ptr_at:#x}"));
        };
        if n > self.data.len() {
            return err("record count larger than the block");
        }
        (0..n).map(|k| f(self, p + size * k)).collect()
    }

    fn regs<const N: usize>(&self, at: usize) -> Result<[u32; N], Error> {
        let mut r = [0; N];
        for (k, v) in r.iter_mut().enumerate() {
            *v = self.u32(at + 4 * k)?;
        }
        Ok(r)
    }

    /// The common fields from offset `at` (mode .. samplerVars).
    fn common(&self, at: usize) -> Result<(Mode, Common), Error> {
        let mode = Mode::of(self.u32(at)?)?;
        let uniform_blocks = self.array(at + 4, at + 8, 0xC, |h, p| {
            Ok(UniformBlock {
                name: h.string(p)?,
                offset: h.u32(p + 4)?,
                size: h.u32(p + 8)?,
            })
        })?;
        let uniform_vars = self.array(at + 0xC, at + 0x10, 0x14, |h, p| {
            Ok(UniformVar {
                name: h.string(p)?,
                ty: h.u32(p + 4)?,
                count: h.u32(p + 8)?,
                offset: h.u32(p + 0xC)?,
                block: h.u32(p + 0x10)? as i32,
            })
        })?;
        let initial_values = self.array(at + 0x14, at + 0x18, 0x14, |h, p| {
            let v: [u32; 4] = h.regs(p)?;
            Ok(InitialValue {
                value: v.map(f32::from_bits),
                offset: h.u32(p + 0x10)?,
            })
        })?;
        let loop_vars = self.array(at + 0x1C, at + 0x20, 8, |h, p| {
            Ok(LoopVar {
                offset: h.u32(p)?,
                value: h.u32(p + 4)?,
            })
        })?;
        let sampler_vars = self.array(at + 0x24, at + 0x28, 0xC, |h, p| {
            Ok(SamplerVar {
                name: h.string(p)?,
                ty: h.u32(p + 4)?,
                location: h.u32(p + 8)?,
            })
        })?;
        Ok((
            mode,
            Common {
                uniform_blocks,
                uniform_vars,
                initial_values,
                loop_vars,
                sampler_vars,
            },
        ))
    }
}

fn program_words(b: &[u8]) -> Result<Vec<u32>, Error> {
    if !b.len().is_multiple_of(8) {
        return err(format!("program of {} bytes, not whole slots", b.len()));
    }
    Ok(b.as_chunks::<4>()
        .0
        .iter()
        .map(|c| u32::from_le_bytes(*c))
        .collect())
}

fn vertex_shader(h: &[u8], program: &[u8]) -> Result<VertexShader, Error> {
    let h = Header::new(h)?;
    if h.data.len() < 0x134 + 0x28 {
        return err("vertex shader header too small");
    }
    let regs = VsRegs {
        sq_pgm_resources_vs: h.u32(0)?,
        vgt_primitiveid_en: h.u32(4)?,
        spi_vs_out_config: h.u32(8)?,
        num_spi_vs_out_id: h.u32(0xC)?,
        spi_vs_out_id: h.regs(0x10)?,
        pa_cl_vs_out_cntl: h.u32(0x38)?,
        sq_vtx_semantic_clear: h.u32(0x3C)?,
        num_sq_vtx_semantic: h.u32(0x40)?,
        sq_vtx_semantic: h.regs(0x44)?,
        vgt_strmout_buffer_en: h.u32(0xC4)?,
        vgt_vertex_reuse_block_cntl: h.u32(0xC8)?,
        vgt_hos_reuse_depth: h.u32(0xCC)?,
    };
    let size = h.u32(0xD0)? as usize;
    if size != program.len() {
        return err(format!(
            "vertex shader size {size} but program block of {}",
            program.len()
        ));
    }
    let (mode, common) = h.common(0xD8)?;
    let attrib_vars = h.array(0x104, 0x108, 0x10, |h, p| {
        Ok(AttribVar {
            name: h.string(p)?,
            ty: h.u32(p + 4)?,
            count: h.u32(p + 8)?,
            location: h.u32(p + 0xC)?,
        })
    })?;
    Ok(VertexShader {
        regs,
        mode,
        common,
        attrib_vars,
        ring_item_size: h.u32(0x10C)?,
        has_stream_out: h.u32(0x110)? != 0,
        stream_out_stride: h.regs(0x114)?,
        program: program_words(program)?,
    })
}

fn pixel_shader(h: &[u8], program: &[u8]) -> Result<PixelShader, Error> {
    let h = Header::new(h)?;
    if h.data.len() < 0xE8 + 0x28 {
        return err("pixel shader header too small");
    }
    let regs = PsRegs {
        sq_pgm_resources_ps: h.u32(0)?,
        sq_pgm_exports_ps: h.u32(4)?,
        spi_ps_in_control_0: h.u32(8)?,
        spi_ps_in_control_1: h.u32(0xC)?,
        num_spi_ps_input_cntl: h.u32(0x10)?,
        spi_ps_input_cntls: h.regs(0x14)?,
        cb_shader_mask: h.u32(0x94)?,
        cb_shader_control: h.u32(0x98)?,
        db_shader_control: h.u32(0x9C)?,
        spi_input_z: h.u32(0xA0)?,
    };
    let size = h.u32(0xA4)? as usize;
    if size != program.len() {
        return err(format!(
            "pixel shader size {size} but program block of {}",
            program.len()
        ));
    }
    let (mode, common) = h.common(0xAC)?;
    Ok(PixelShader {
        regs,
        mode,
        common,
        program: program_words(program)?,
    })
}

/// Parses a GFD file and its vertex and pixel shaders. Geometry, compute
/// shader and texture blocks are kept as raw [`Block`]s.
pub fn parse(b: &[u8]) -> Result<File, Error> {
    if be(b, 0)? != MAGIC {
        return err("not a GFD file (magic)");
    }
    let hsize = be(b, 4)? as usize;
    let major = be(b, 8)?;
    let minor = be(b, 0xC)?;
    let gpu_version = be(b, 0x10)?;
    if major != 7 {
        return err(format!("GFD version {major}.{minor}; only 7 is known"));
    }
    let mut blocks = Vec::new();
    let mut at = hsize;
    loop {
        if be(b, at)? != BLOCK_MAGIC {
            return err(format!("block magic at {at:#x}"));
        }
        let bh = be(b, at + 4)? as usize;
        let ty = be(b, at + 0x10)?;
        let size = be(b, at + 0x14)? as usize;
        let id = be(b, at + 0x18)?;
        let index = be(b, at + 0x1C)?;
        let data = b
            .get(at + bh..at + bh + size)
            .ok_or_else(|| Error(format!("block at {at:#x} runs past the file")))?
            .to_vec();
        at += bh + size;
        if ty == block::END_OF_FILE {
            break;
        }
        blocks.push(Block {
            ty,
            id,
            index,
            data,
        });
    }
    let find = |ty: u32, index: u32| {
        blocks
            .iter()
            .find(|k| k.ty == ty && k.index == index)
            .map(|k| k.data.as_slice())
    };
    let mut vertex_shaders = Vec::new();
    let mut pixel_shaders = Vec::new();
    for k in &blocks {
        match k.ty {
            block::VERTEX_SHADER_HEADER => {
                let p = find(block::VERTEX_SHADER_PROGRAM, k.index)
                    .ok_or_else(|| Error(format!("vertex shader {} without a program", k.index)))?;
                vertex_shaders.push(vertex_shader(&k.data, p)?);
            }
            block::PIXEL_SHADER_HEADER => {
                let p = find(block::PIXEL_SHADER_PROGRAM, k.index)
                    .ok_or_else(|| Error(format!("pixel shader {} without a program", k.index)))?;
                pixel_shaders.push(pixel_shader(&k.data, p)?);
            }
            _ => {}
        }
    }
    Ok(File {
        major,
        minor,
        gpu_version,
        blocks,
        vertex_shaders,
        pixel_shaders,
    })
}
