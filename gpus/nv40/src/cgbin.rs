//! The RSXS shader container (`.vpo`, `.fpo`) as PSL1GHT's rsx-cgc writes
//! it (`rsx_shader_program.h`): a 64-byte big-endian header with the unit's
//! own header in it, then the microcode, the parameter table, the vertex
//! program's literal constants and the string table.

use crate::Error;

/// `"RSXS"`.
pub const MAGIC: u32 = 0x5253_5853;

/// Which unit the program is for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Profile {
    Vertex,
    Fragment,
}

/// One entry of the parameter table.
#[derive(Clone, Debug, PartialEq)]
pub struct Parameter {
    pub name: String,
    pub semantic: String,
    pub default: Option<[f32; 4]>,
    /// A fragment program uniform's constant slots: byte offsets from the
    /// start of the microcode.
    pub ucode_offsets: Vec<u32>,
    pub index: u16,
    pub ty: u8,
    pub rows: u8,
    pub cols: u8,
    /// `RSX_SHADER_RES_*`: 1 constant, 2 texture unit, 3 attribute, ...
    pub res: u8,
    /// 1 varying, 2 uniform.
    pub var: u8,
    /// Bit 0 output, bit 1 referenced.
    pub flags: u8,
}

/// A vertex program's literal constant, loaded with the program.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Constant {
    pub index: u32,
    pub value: [u32; 4],
}

/// A parsed container; `ucode` borrows the file.
#[derive(Clone, Debug)]
pub struct Container<'a> {
    pub profile: Profile,
    pub ucode: &'a [u8],
    pub parameters: Vec<Parameter>,
    pub constants: Vec<Constant>,
    /// Vertex: input mask (bit n: ATTRn). Fragment: input mask.
    pub input_mask: u32,
    /// Vertex: output mask. Fragment: 0.
    pub output_mask: u32,
    /// Vertex: first instruction slot. Fragment: 0.
    pub instruction_slot: u16,
    /// Temporaries used.
    pub register_count: u8,
    /// Fragment: `RSX_SHADER_FP_*` (1 kill, 2 depth, 4 colour in H0).
    pub fp_flags: u8,
}

fn be32(b: &[u8], at: usize) -> Result<u32, Error> {
    b.get(at..at + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or_else(|| Error::invalid(format!("container truncated at {at:#x}")))
}

fn be16(b: &[u8], at: usize) -> Result<u16, Error> {
    b.get(at..at + 2)
        .map(|s| u16::from_be_bytes([s[0], s[1]]))
        .ok_or_else(|| Error::invalid(format!("container truncated at {at:#x}")))
}

fn byte(b: &[u8], at: usize) -> Result<u8, Error> {
    b.get(at)
        .copied()
        .ok_or_else(|| Error::invalid(format!("container truncated at {at:#x}")))
}

fn string(b: &[u8], strings: usize, off: u32) -> Result<String, Error> {
    let at = strings + off as usize;
    let rest = b
        .get(at..)
        .ok_or_else(|| Error::invalid("string out of range"))?;
    let end = rest
        .iter()
        .position(|&c| c == 0)
        .ok_or_else(|| Error::invalid("unterminated string"))?;
    Ok(String::from_utf8_lossy(&rest[..end]).into_owned())
}

/// Parses a container.
pub fn parse(b: &[u8]) -> Result<Container<'_>, Error> {
    if be32(b, 0)? != MAGIC {
        return Err(Error::invalid("not an RSXS container"));
    }
    if be16(b, 4)? != 1 {
        return Err(Error::invalid("unknown RSXS version"));
    }
    let profile = match be16(b, 6)? {
        1 => Profile::Vertex,
        2 => Profile::Fragment,
        p => return Err(Error::invalid(format!("unknown profile {p}"))),
    };
    let size = be32(b, 8)? as usize;
    if size > b.len() {
        return Err(Error::invalid("container shorter than its size"));
    }
    let b = &b[..size];
    let uc = be32(b, 12)? as usize;
    let ucs = be32(b, 16)? as usize;
    let ucode = b
        .get(uc..uc + ucs)
        .ok_or_else(|| Error::invalid("microcode out of range"))?;
    if !ucs.is_multiple_of(16) {
        return Err(Error::invalid("microcode is not whole instructions"));
    }
    let params = be32(b, 20)? as usize;
    let nparam = be16(b, 24)? as usize;
    let nconst = be16(b, 26)? as usize;
    let consts = be32(b, 28)? as usize;
    let strings = be32(b, 32)? as usize;
    let h = 36;
    let (input_mask, output_mask, instruction_slot, register_count, fp_flags) = match profile {
        Profile::Vertex => (
            be32(b, h)?,
            be32(b, h + 4)?,
            be16(b, h + 14)?,
            byte(b, h + 16)?,
            0,
        ),
        Profile::Fragment => (be32(b, h)?, 0, 0, byte(b, h + 10)?, byte(b, h + 11)?),
    };
    let mut parameters = Vec::with_capacity(nparam);
    for i in 0..nparam {
        let p = params + 28 * i;
        let dv = be32(b, p + 8)? as usize;
        let default = if dv == 0 {
            None
        } else {
            let mut v = [0f32; 4];
            for (k, x) in v.iter_mut().enumerate() {
                *x = f32::from_bits(be32(b, dv + 4 * k)?);
            }
            Some(v)
        };
        let uo = be32(b, p + 12)? as usize;
        let nuo = be16(b, p + 16)? as usize;
        let mut ucode_offsets = Vec::with_capacity(nuo);
        for k in 0..nuo {
            ucode_offsets.push(be32(b, uo + 4 * k)?);
        }
        parameters.push(Parameter {
            name: string(b, strings, be32(b, p)?)?,
            semantic: string(b, strings, be32(b, p + 4)?)?,
            default,
            ucode_offsets,
            index: be16(b, p + 18)?,
            ty: byte(b, p + 20)?,
            rows: byte(b, p + 21)?,
            cols: byte(b, p + 22)?,
            res: byte(b, p + 23)?,
            var: byte(b, p + 24)?,
            flags: byte(b, p + 25)?,
        });
    }
    let mut constants = Vec::with_capacity(nconst);
    for i in 0..nconst {
        let c = consts + 20 * i;
        constants.push(Constant {
            index: be32(b, c)?,
            value: [
                be32(b, c + 4)?,
                be32(b, c + 8)?,
                be32(b, c + 12)?,
                be32(b, c + 16)?,
            ],
        });
    }
    Ok(Container {
        profile,
        ucode,
        parameters,
        constants,
        input_mask,
        output_mask,
        instruction_slot,
        register_count,
        fp_flags,
    })
}
