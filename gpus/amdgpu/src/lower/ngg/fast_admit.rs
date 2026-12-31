//! A register trace is necessary but not sufficient: check the decoded
//! operands as well as lane scope and preservation of subword writes.

use super::fast_aot;
use crate::Inst;
use crate::lower::Register::{Scalar, Scc, Vector};
use crate::lower::RegisterAccess;
use crate::lower::tx::{EXEC_LO, VCC_LO};
use crate::lower::valu::{Subword, wave_half};
use crate::table::{Kind, Operand, flag};
use std::collections::BTreeMap;

#[derive(Debug)]
pub(super) struct Failure {
    pub(super) code: &'static str,
    pub(super) detail: Option<String>,
}

impl From<&'static str> for Failure {
    fn from(code: &'static str) -> Self {
        Self { code, detail: None }
    }
}

impl std::fmt::Display for Failure {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.detail.as_deref().unwrap_or(self.code))
    }
}

pub(super) fn arithmetic(i: &Inst) -> bool {
    let enc = i.encoding().name.trim_start_matches("ENC_");
    (enc.starts_with("VOP") || enc.starts_with("SOP"))
        && (enc != "SOPP" || i.name() == "S_NOP")
        && i.op().flags & (flag::BRANCH | flag::TERMINATOR | flag::INDIRECT) == 0
        && !i.name().starts_with("S_WAITCNT")
}

pub(super) struct Form {
    pub(super) row: RegisterAccess,
    pub(super) bytes: u8,
}

/// OrdinaryGraph has re-decoded all nodes for PS5. Include every raw word,
/// not just the table index: literals, aliases and modifiers affect the proof.
#[derive(Default)]
pub(super) struct Cache(BTreeMap<[u32; crate::decode::MAX_WORDS], Form>);

impl Cache {
    pub(super) fn admit(&mut self, i: &Inst) -> Result<&Form, Failure> {
        use std::collections::btree_map::Entry;
        match self.0.entry(i.raw) {
            Entry::Occupied(entry) => Ok(entry.into_mut()),
            Entry::Vacant(entry) => {
                let row = fast_aot::observe_form(i).map_err(|reason| Failure {
                    code: width(i).err().unwrap_or("observer"),
                    detail: Some(reason),
                })?;
                let bytes = validate(i, &row)?;
                Ok(entry.insert(Form { row, bytes }))
            }
        }
    }
}

fn validate(i: &Inst, row: &RegisterAccess) -> Result<u8, &'static str> {
    let bytes = width(i)?;
    let expected = operands(i, bytes)?;
    if expected.read != row.read || expected.write != row.write {
        return Err("operandMismatch");
    }
    Ok(bytes)
}

fn saves_exec(name: &str) -> bool {
    name.contains("SAVEEXEC") || name.contains("WREXEC")
}

/// Physical lane transfers have a full word operand for retirement, not
/// an EXEC-wide definition. Readiness applies the selector separately.
fn width(i: &Inst) -> Result<u8, &'static str> {
    let name = i.name();
    let enc = i.encoding().name;
    if !arithmetic(i)
        || enc.contains("DPP")
        || name.contains("MOVREL")
        || name.starts_with("V_PERMLANE")
        || name == "V_WRITELANE_B32" && super::fast_lane::physical(i).is_none()
        || crate::lower::ps5_zero_ballot(i).is_some()
    {
        return Err("effect");
    }
    if saves_exec(name) && i.field("SDST").is_some_and(|d| d >= EXEC_LO) {
        return Err("overlap");
    }
    if matches!(name, "V_READLANE_B32" | "V_READFIRSTLANE_B32")
        && (enc.contains("SDWA") || !matches!(i.field("SRC0"), Some(256..=511)))
    {
        return Err("effect");
    }
    if wave_half::handles(i) {
        return wave_half::written_bytes(i).ok_or("effect");
    }
    if enc.contains("SDWA") && !name.starts_with("V_CMP") {
        let (dst, unused) = Subword::sdwa_destination(i, true)?;
        return Ok(dst.written_bytes(unused));
    }
    if i.op()
        .operands
        .iter()
        .any(|o| o.output && o.kind == Kind::Vgpr && o.bits == 16)
    {
        let low_only = crate::lower::valu::half::accepts(i) && i.op().opcode < 843;
        if low_only && i.field("OP_SEL").unwrap_or(0) != 0 {
            return Err("halfSelector");
        }
        return Ok(if i.field("OP_SEL").unwrap_or(0) & 8 == 0 {
            3
        } else {
            12
        });
    }
    Ok(15)
}

fn span(row: &mut RegisterAccess, code: u32, words: u32, write: bool) -> Result<(), &'static str> {
    match code {
        125 => {}
        0..=127 if code + words <= 128 && !(code == 124 && words > 1) => {
            for n in code..code + words {
                row.record(Scalar(n), write);
            }
        }
        256..=511 if code + words <= 512 => {
            for n in code..code + words {
                row.record(Vector(n - 256), write);
            }
        }
        251 if !write => return span(row, VCC_LO, 2, false),
        252 if !write => return span(row, EXEC_LO, 2, false),
        253 if !write => row.record(Scc, false),
        128..=208 | 240..=248 | 255 if !write => {}
        _ => return Err("operandSpan"),
    }
    Ok(())
}

/// Decode the table operand independently of the emitter. SDWA reuses
/// VSRC fields for scalar codes and SDST for a selectable compare mask.
fn code(i: &Inst, o: &Operand) -> Result<Option<u32>, &'static str> {
    let sdwa = i.encoding().name.contains("SDWA");
    match o.kind {
        Kind::Exec => return Ok(Some(EXEC_LO)),
        Kind::Vcc => return Ok(Some(VCC_LO)),
        _ => {}
    }
    let field = o.field.ok_or("operandField")?;
    let value = i.field(field).ok_or("operandField")?;
    Ok(Some(match field {
        "SIMM16" | "LITERAL" => return Ok(None),
        "VSRC0" | "VSRC1" if sdwa => {
            let bit = if field == "VSRC0" { 23 } else { 31 };
            if i.raw[1] & (1 << bit) == 0 {
                value + 256
            } else {
                value
            }
        }
        "VSRC1" => value + 256,
        "VDST" if o.kind == Kind::Vgpr => value + 256,
        "SDST" if sdwa && i.field("SD") == Some(0) => VCC_LO,
        "SDST" | "VDST" | "SSRC0" | "SSRC1" | "SRC0" | "SRC1" | "SRC2" => value,
        _ => return Err("operandField"),
    }))
}

/// SCC is not an operand in the generated table. SOP2 sets it except
/// for products, pack, mask construction and conditional selection.
fn flags(i: &Inst, row: &mut RegisterAccess) {
    let name = i.name();
    let enc = i.encoding().name;
    if name.starts_with("S_CMOV")
        || name.starts_with("S_CSELECT_")
        || matches!(name, "S_ADDC_U32" | "S_SUBB_U32")
    {
        row.record(Scc, false);
    }
    let writes = if enc.contains("SOP2") {
        !["S_MUL_", "S_PACK_", "S_BFM_", "S_CSELECT_"]
            .iter()
            .any(|prefix| name.starts_with(prefix))
    } else {
        enc.contains("SOPC")
            || saves_exec(name)
            || name == "S_ADDK_I32"
            || [
                "S_CMPK_",
                "S_NOT_",
                "S_WQM_",
                "S_BCNT",
                "S_QUADMASK_",
                "S_ABS_",
            ]
            .iter()
            .any(|prefix| name.starts_with(prefix))
    };
    if writes {
        row.record(Scc, true);
    }
}

fn operands(i: &Inst, bytes: u8) -> Result<RegisterAccess, &'static str> {
    let mut row = RegisterAccess::default();
    let name = i.name();
    if name.starts_with("V_") && !matches!(name, "V_READLANE_B32" | "V_WRITELANE_B32" | "V_NOP") {
        span(&mut row, EXEC_LO, 2, false)?;
    }
    if saves_exec(name) {
        let words = if name.ends_with("_B64") { 2 } else { 1 };
        span(&mut row, EXEC_LO, words, false)?;
        span(&mut row, EXEC_LO, words, true)?;
    }
    flags(i, &mut row);
    for op in i.op().operands {
        let Some(base) = code(i, op)? else { continue };
        let words = u32::from(op.bits).div_ceil(32);
        if !(1..=2).contains(&words) {
            return Err("operandWidth");
        }
        let old = op.output
            && match op.field {
                Some("VDST") => bytes != 15 || matches!(name, "V_MAC_F32" | "V_FMAC_F32"),
                Some("SDST") => {
                    name.starts_with("S_CMOV")
                        || name.starts_with("S_BITSET")
                        || matches!(name, "S_ADDK_I32" | "S_MULK_I32")
                }
                _ => false,
            };
        if op.input || old {
            span(&mut row, base, words, false)?;
        }
        if op.output {
            span(&mut row, base, words, true)?;
        }
    }
    if name.starts_with("V_CMPX_")
        && ![Scalar(EXEC_LO), Scalar(EXEC_LO + 1)]
            .iter()
            .all(|r| row.write.contains(r))
    {
        return Err("cmpxMask");
    }
    Ok(row)
}

#[cfg(test)]
mod tests;
