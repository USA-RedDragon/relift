//! Specialize an NGG passthrough wave to a Vulkan vertex entry point.
//! The draw must prove a nonempty non-indexed triangle list in one wave,
//! first vertex and sole instance zero. Both counts are nonzero and at
//! most the wave width, so shifting all ones right by 64-count builds
//! exactly the low lane masks for ES and GS. M0 requests the same counts
//! (Mesa ac_nir_prerast_utils.c, GS_ALLOC_REQ). PRIM consumes untouched v0
//! before vertex work. Either POS1 reads the untouched instance v8 or
//! PARAM0 exports defined XY or XYZW after POS0. Only v5 is
//! defined for POS0 data flow: every accepted vector operation depends
//! solely on VertexIndex, prior lane-local values and inline constants.

use super::tx::{Res, unsupported};
use super::{LowerError, Options, Stage, tx};
use crate::{Decode, Inst, Isa};

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Value {
    #[default]
    Unknown,
    Merged,
    Vertices,
    Primitives,
    PackedPrimitives,
    Allocation,
    VertexShift,
    PrimitiveShift,
}

#[derive(Default)]
struct Wave {
    scalar: Vec<Value>,
    allocated: bool,
    primitive: bool,
    vertices: bool,
    layer: bool,
    position: bool,
}

impl Wave {
    fn scalar(&mut self, i: &Inst) -> Res<()> {
        use Value::*;
        let word = i.raw[0];
        let dst = (word >> 16 & 127) as usize;
        let a = (word & 255) as usize;
        let b = (word >> 8 & 255) as usize;
        let x = self.scalar[a];
        let y = self.scalar[b];
        let v = match i.name() {
            "S_BFE_U32" if x == Merged && b == 255 && i.raw[1] == 0x80008 => Primitives,
            "S_AND_B32" if x == Merged && b == 255 && i.raw[1] == 255 => Vertices,
            "S_LSHL_B32" if x == Primitives && b == 140 => PackedPrimitives,
            "S_OR_B32"
                if matches!(
                    (x, y),
                    (Vertices, PackedPrimitives) | (PackedPrimitives, Vertices)
                ) =>
            {
                Allocation
            }
            "S_SUB_I32" if a == 192 && y == Vertices => VertexShift,
            "S_SUB_I32" if a == 192 && y == Primitives => PrimitiveShift,
            "S_LSHR_B64" if dst == 126 && a == 193 && self.allocated => {
                match (self.primitive, self.vertices, y) {
                    (false, false, PrimitiveShift) => self.primitive = true,
                    (true, false, VertexShift) => self.vertices = true,
                    _ => return unsupported(i, "NGG EXEC mask"),
                }
                return Ok(());
            }
            _ => return unsupported(i, "NGG scalar data flow"),
        };
        if !matches!(dst, 0..=107 | 124) {
            return unsupported(i, "NGG special destination");
        }
        self.scalar[dst] = v;
        Ok(())
    }
}

fn vector(i: &Inst, defined: &mut [bool; 256]) -> Res<()> {
    let word = i.raw[0];
    let src = word & 511;
    let dst = (word >> 17 & 255) as usize;
    let valid = match i.name() {
        "V_MOV_B32" => matches!(src, 128..=208 | 240..=248),
        "V_CVT_F32_I32" => src >= 256 && defined[(src - 256) as usize],
        "V_AND_B32" | "V_LSHLREV_B32" | "V_ADD_NC_U32" => {
            matches!(src, 128..=208) && defined[(word >> 9 & 255) as usize]
        }
        _ => false,
    };
    if !valid || i.words() != 1 || dst == 8 {
        return unsupported(i, "NGG vector form or live input");
    }
    defined[dst] = true;
    Ok(())
}

pub(super) fn lower(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    if o.known_answer
        || o.workgroup.is_some()
        || o.user_sgprs != 0
        || o.float_mode & 3 != 0
        || o.ps_input_addr != 0
        || o.color_format != 0
    {
        return Err(LowerError::Unsupported(
            "NGG launch or rounding mode".into(),
        ));
    }
    let mut wave = Wave {
        scalar: vec![Value::Unknown; 256],
        ..Wave::default()
    };
    wave.scalar[3] = Value::Merged;
    let mut defined = [false; 256];
    defined[5] = true;
    let mut vertex = vec![Isa::Ps5.decode(&[0x7e0a_0300]).expect("v_mov_b32 v5, v0")];
    let mut exported = false;
    let mut parameter = false;
    for (n, i) in p.iter().enumerate() {
        match i.name() {
            "S_INST_PREFETCH" | "S_NOP" | "S_WAITCNT" => (),
            "S_SENDMSG"
                if !wave.allocated
                    && i.raw[0] & 0xffff == 9
                    && wave.scalar[124] == Value::Allocation =>
            {
                wave.allocated = true
            }
            "EXP"
                if i.raw[0] == 0xf8000941
                    && i.raw[1] & 255 == 0
                    && wave.primitive
                    && !wave.vertices
                    && !exported =>
            {
                exported = true
            }
            "EXP"
                if i.raw[0] == 0xf80000d4
                    && i.raw[1] >> 16 & 255 == 8
                    && wave.vertices
                    && !wave.layer
                    && !wave.position =>
            {
                wave.layer = true
            }
            "EXP"
                if i.raw[0] == 0xf80008cf
                    && wave.vertices
                    && !wave.position
                    && i.raw[1].to_le_bytes().iter().all(|&s| defined[s as usize]) =>
            {
                wave.position = true;
                vertex.push(*i);
            }
            "EXP"
                if matches!(i.raw[0], 0xf8000203 | 0xf800020f)
                    && wave.position
                    && !wave.layer
                    && !parameter =>
            {
                let count = if i.raw[0] & 15 == 3 { 2 } else { 4 };
                if !i.raw[1].to_le_bytes()[..count]
                    .iter()
                    .all(|&s| defined[s as usize])
                {
                    return unsupported(i, "NGG PARAM0 reads an undefined VGPR");
                }
                parameter = true;
                vertex.push(*i);
            }
            "S_ENDPGM"
                if n + 1 == p.len() && exported && wave.position && (wave.layer != parameter) =>
            {
                vertex.push(*i);
                return tx::lower(&vertex, &Options::graphics(Stage::Vertex, 0, 0));
            }
            name if name.starts_with("V_") && wave.vertices && !wave.position => {
                vector(i, &mut defined)?;
                vertex.push(*i);
            }
            name if name.starts_with("S_") && !wave.vertices && i.raw[0] >> 30 == 2 => {
                wave.scalar(i)?
            }
            _ => return unsupported(i, "NGG passthrough, allocation or export"),
        }
    }
    Err(LowerError::Unsupported(
        "NGG missing terminal exports".into(),
    ))
}
