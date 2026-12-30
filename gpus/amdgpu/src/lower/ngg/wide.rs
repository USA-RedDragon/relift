//! Straight-line X8 snapshots. Only a waited, complete descriptor can be a memory
//! source. A vector value may be broadcast only if independent of the vertex ID.
use super::{Inst, RawWindow, Res, raw::Reads, unsupported};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Word {
    Undefined,
    User,
    Low,
    High,
    Pointer,
    Scalar,
    Mask(bool),
}

struct Proof {
    scalar: [Word; 108],
    vector: [Option<bool>; 256],
    wide: Option<u32>,
    pointer: Option<u32>,
    recipe: [u32; 7],
    issued: u32,
}

impl Proof {
    fn require(&self, reads: &Reads, base: u32, width: u32, word: Word) -> bool {
        base + width <= 108
            && (base..base + width)
                .all(|r| self.scalar[r as usize] == word && !reads.scalar_pending(r as u8))
    }

    fn load(&mut self, i: &Inst, reads: &mut Reads) -> Res<()> {
        let dst = (i.raw[0] >> 6) & 127;
        let root = (i.raw[0] & 63) * 2;
        let off = i.raw[1] & 0xfffff;
        if i.raw[0] & 0x1e000 != 0 || i.raw[1] & 0xfff00003 != 0xfa000000 {
            return unsupported(i, "NGG X8 scalar load controls");
        }
        let (slot, width, word) = match i.name() {
            "S_LOAD_DWORDX8" if self.require(reads, root, 2, Word::User) => {
                self.recipe[0] = root - 7;
                self.wide = Some(dst);
                (1, 8, Word::Low)
            }
            "S_LOAD_DWORDX2" if self.require(reads, root, 2, Word::User) => {
                self.recipe[2] = root - 7;
                self.pointer = Some(dst);
                (3, 2, Word::Pointer)
            }
            "S_BUFFER_LOAD_DWORDX4"
                if self.wide.map(|r| r + 4) == Some(root)
                    && self.require(reads, root, 4, Word::High) =>
            {
                (4, 4, Word::Scalar)
            }
            "S_LOAD_DWORD"
                if self.pointer == Some(root) && self.require(reads, root, 2, Word::Pointer) =>
            {
                (5, 1, Word::Scalar)
            }
            _ => return unsupported(i, "NGG X8 descriptor, pointer or scalar wait"),
        };
        if self.issued & (1 << slot) != 0
            || dst + width > 108
            || !dst.is_multiple_of(width.min(4))
            || (dst..dst + width).any(|r| reads.scalar_pending(r as u8))
        {
            return unsupported(i, "NGG X8 repeated load or scalar destination");
        }
        self.issued |= 1 << slot;
        self.recipe[slot] = off;
        reads.push_scalar(dst as u8..(dst + width) as u8);
        for k in 0..width {
            self.scalar[(dst + k) as usize] = if k >= 4 { Word::High } else { word };
        }
        Ok(())
    }

    fn source(&self, i: &Inst, r: u32, reads: &Reads) -> Res<bool> {
        match r {
            0..=107
                if !reads.scalar_pending(r as u8)
                    && !matches!(self.scalar[r as usize], Word::Undefined | Word::Mask(_)) =>
            {
                Ok(true)
            }
            128..=208 | 240..=248 => Ok(true),
            255 if i.field("LITERAL").is_some() => Ok(true),
            256..=511 if !reads.vector_pending((r - 256) as usize) => {
                if let Some(u) = self.vector[(r - 256) as usize] {
                    Ok(u)
                } else {
                    unsupported(i, "NGG X8 undefined vector")
                }
            }
            _ => unsupported(i, "NGG X8 undefined or pending source"),
        }
    }

    fn alu(&mut self, i: &Inst, reads: &Reads) -> Res<()> {
        let name = i.name();
        if matches!(
            name,
            "S_LSHL_B32" | "S_SUB_I32" | "S_MUL_I32" | "S_MUL_HI_U32"
        ) {
            let dst = (i.raw[0] >> 16) & 127;
            self.source(i, i.raw[0] & 255, reads)?;
            self.source(i, i.raw[0] >> 8 & 255, reads)?;
            if dst > 107 || reads.scalar_pending(dst as u8) {
                return unsupported(i, "NGG X8 scalar destination");
            }
            self.scalar[dst as usize] = Word::Scalar;
            return Ok(());
        }
        if !matches!(
            i.encoding().name,
            "ENC_VOP1"
                | "ENC_VOP2"
                | "ENC_VOP3"
                | "ENC_VOPC"
                | "VOP1_INST_LITERAL"
                | "VOP2_INST_LITERAL"
                | "VOP3_INST_LITERAL"
                | "VOPC_INST_LITERAL"
                | "VOP1_VOP_SDWA"
                | "VOP2_VOP_SDWA"
        ) || !matches!(
            name,
            "V_ADD_F32"
                | "V_ADD_NC_U32"
                | "V_AND_B32"
                | "V_CMP_LE_U32"
                | "V_CMP_LT_U32"
                | "V_CNDMASK_B32"
                | "V_CVT_F32_I32"
                | "V_CVT_F32_U32"
                | "V_CVT_U32_F32"
                | "V_LSHLREV_B32"
                | "V_LSHL_ADD_U32"
                | "V_MAC_F32"
                | "V_MAD_F32"
                | "V_MOV_B32"
                | "V_MUL_F32"
                | "V_MUL_HI_U32"
                | "V_MUL_LO_U32"
                | "V_RCP_F32"
                | "V_RCP_IFLAG_F32"
                | "V_READFIRSTLANE_B32"
                | "V_SUBREV_NC_U32"
                | "V_SUB_F32"
                | "V_SUB_NC_U32"
        ) {
            return unsupported(i, &format!("NGG X8 arithmetic form {}", i.encoding().name));
        }
        if matches!(name, "V_RCP_IFLAG_F32" | "V_RCP_F32")
            && (i.encoding().name != "ENC_VOP1" || i.raw[0] & 256 == 0)
        {
            return unsupported(i, "NGG X8 reciprocal requires measured VOP1 VGPR");
        }
        let sdwa = i.encoding().name.ends_with("_SDWA");
        if sdwa && (i.field("DST_SEL") != Some(6) || i.raw[1] & 0x40400000 != 0) {
            return unsupported(i, "NGG X8 partial SDWA destination or reserved controls");
        }
        let dst = i.field("VDST").unwrap_or(106);
        let mut uniform = true;
        for o in i.op().operands.iter().filter(|o| o.input) {
            let Some(f) = o.field else { continue };
            if f == "LITERAL" || o.format == "NUM_M64" {
                continue;
            }
            let Some(r) = i.field(f) else {
                return unsupported(i, "NGG X8 operand");
            };
            uniform &= self.source(
                i,
                match f {
                    "VSRC0" if sdwa && i.raw[1] & (1 << 23) != 0 => r,
                    "VSRC1" if sdwa && i.raw[1] & (1 << 31) != 0 => r,
                    "VSRC0" | "VSRC1" | "VDST" => 256 + r,
                    "SRC0" | "SRC1" | "SRC2" => r,
                    _ => return unsupported(i, "NGG X8 input"),
                },
                reads,
            )?;
        }
        if name == "V_MAC_F32" {
            uniform &= self.source(i, 256 + dst, reads)?;
        }
        if name == "V_CNDMASK_B32" {
            let mask = i.field("SRC2").unwrap_or(106);
            let Some(&Word::Mask(u)) = self.scalar.get(mask as usize) else {
                return unsupported(i, "NGG X8 missing lane comparison");
            };
            if !mask.is_multiple_of(2) || self.scalar[mask as usize + 1] != Word::Mask(u) {
                return unsupported(i, "NGG X8 split mask");
            }
            uniform &= u;
        }
        if name.starts_with("V_CMP_") {
            if dst > 106
                || !dst.is_multiple_of(2)
                || reads.scalar_pending(dst as u8)
                || reads.scalar_pending(dst as u8 + 1)
            {
                return unsupported(i, "NGG X8 comparison mask");
            }
            self.scalar[dst as usize..dst as usize + 2].fill(Word::Mask(uniform));
        } else if name == "V_READFIRSTLANE_B32" {
            if !uniform
                || dst > 107
                || reads.scalar_pending(dst as u8)
                || i.encoding().name != "ENC_VOP1"
                || i.raw[0] & 256 == 0
            {
                return unsupported(i, "NGG X8 first lane not uniform");
            }
            self.scalar[dst as usize] = Word::Scalar;
        } else {
            if reads.vector_pending(dst as usize) {
                return unsupported(i, "NGG X8 pending destination");
            }
            self.vector[dst as usize] = Some(uniform);
        }
        Ok(())
    }
}

pub(super) fn prove(
    p: &[Inst],
    users: u32,
    reads: &mut Reads,
    defined: &mut [bool; 256],
) -> Res<(RawWindow, usize)> {
    if users > 17 {
        return unsupported(&p[0], "NGG X8 snapshot capacity");
    }
    let mut state = Proof {
        scalar: [Word::Undefined; 108],
        vector: [None; 256],
        wide: None,
        pointer: None,
        recipe: [0; 7],
        issued: 0,
    };
    state.scalar[8..8 + users as usize].fill(Word::User);
    state.vector[5] = Some(false);
    state.vector[8] = Some(true);
    for (n, i) in p.iter().enumerate() {
        match i.name() {
            "S_WAITCNT" => reads.wait_packed(i)?,
            "S_NOP" | "S_INST_PREFETCH" => (),
            "EXP" => {
                if state.issued != 0x7a || !reads.ready() {
                    return unsupported(i, "NGG X8 incomplete snapshots or wait");
                }
                *defined = state.vector.map(|v| v.is_some());
                return Ok((
                    RawWindow {
                        wide: state.recipe,
                        ..RawWindow::default()
                    },
                    n,
                ));
            }
            "BUFFER_LOAD_DWORD" => {
                let root = (i.raw[1] >> 16 & 31) * 4;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                if state.issued & 64 != 0
                    || i.raw[0] & 0xfc03f003 != 0xe0002000
                    || i.raw[1] >> 21 != 0x400
                    || state.wide != Some(root)
                    || !state.require(reads, root, 4, Word::Low)
                {
                    return unsupported(i, "NGG X8 indexed low descriptor or wait");
                }
                state.vector[dst] = Some(state.source(i, 256 + (i.raw[1] & 255), reads)?);
                reads.push_vector(dst..dst + 1);
                state.issued |= 64;
                state.recipe[6] = i.raw[0] & 4095;
            }
            _ if i.encoding().name == "ENC_SMEM" => state.load(i, reads)?,
            _ => state.alu(i, reads)?,
        }
    }
    unsupported(&p[0], "NGG X8 missing export")
}
