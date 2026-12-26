//! SCE relocations and the ARM relocation codes they carry.
//!
//! A `PT_SCE_RELA` segment is a stream of entries, each starting with a
//! format nibble. Format 0 is 12 bytes: word 0 holds the format (bits 0-3),
//! the symbol segment (4-7), the ARM relocation code (8-15), the data
//! segment (16-19), a second code (20-27) and its distance (28-31); word 1 is
//! the addend and word 2 the offset in the data segment. Format 1 is 8 bytes:
//! word 0 holds the format, symbol segment, code and data segment as above
//! and the low 12 offset bits (20-31); word 1 holds the high offset bits
//! (0-19) and a 12-bit addend (20-31). The addend is unsigned and is the
//! whole offset of the target from its segment base (the encoder stores the
//! symbol value plus the explicit addend); symbol segment 0xF means no base.
//! The way the two offset parts of format 1 combine is inferred from the
//! field widths. Entries with a second code are reported as unsupported: no
//! verified source describes the distance unit.
//!
//! The ARM codes are the ELF for the ARM Architecture ones; the numbers come
//! from the `object` crate. [`apply`] computes from `target`, the final
//! value of symbol plus addend, and `place`, the final address of the word.
//! The format 0 layout and the addend convention were checked against
//! every relocation VitaSDK 2026.08 wrote for its samples (each result
//! equals the word the linker had resolved).

use object::elf as e;

const R_ARM_NONE: u32 = e::R_ARM_NONE.0;
const R_ARM_ABS32: u32 = e::R_ARM_ABS32.0;
const R_ARM_REL32: u32 = e::R_ARM_REL32.0;
const R_ARM_THM_CALL: u32 = e::R_ARM_THM_PC22.0;
const R_ARM_CALL: u32 = e::R_ARM_CALL.0;
const R_ARM_JUMP24: u32 = e::R_ARM_JUMP24.0;
const R_ARM_TARGET1: u32 = e::R_ARM_TARGET1.0;
const R_ARM_TARGET2: u32 = e::R_ARM_TARGET2.0;
const R_ARM_V4BX: u32 = e::R_ARM_V4BX.0;
const R_ARM_PREL31: u32 = e::R_ARM_PREL31.0;
const R_ARM_MOVW_ABS_NC: u32 = e::R_ARM_MOVW_ABS_NC.0;
const R_ARM_MOVT_ABS: u32 = e::R_ARM_MOVT_ABS.0;
const R_ARM_THM_MOVW_ABS_NC: u32 = e::R_ARM_THM_MOVW_ABS_NC.0;
const R_ARM_THM_MOVT_ABS: u32 = e::R_ARM_THM_MOVT_ABS.0;

use crate::bytes::u32_at;
use crate::error::{Error, Result};

/// The symbol segment value meaning no segment base.
pub const NO_SEGMENT: u8 = 0xf;

/// One SCE relocation entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SceReloc {
    /// Segment whose base the target is relative to, or [`NO_SEGMENT`].
    pub symseg: u8,
    /// ARM relocation code.
    pub code: u8,
    /// Segment holding the word.
    pub datseg: u8,
    /// Offset of the word in `datseg`.
    pub offset: u32,
    /// Offset of the target from the base of `symseg`.
    pub addend: u32,
}

/// Parses the entries of one `PT_SCE_RELA` segment.
///
/// # Errors
///
/// The stream is cut short, has an unknown format, or carries a second code.
pub fn parse(data: &[u8]) -> Result<Vec<SceReloc>> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < data.len() {
        let w0 = u32_at(data, at, "SCE relocation")?;
        let w1 = u32_at(data, at + 4, "SCE relocation")?;
        let symseg = ((w0 >> 4) & 0xf) as u8;
        let code = ((w0 >> 8) & 0xff) as u8;
        let datseg = ((w0 >> 16) & 0xf) as u8;
        match w0 & 0xf {
            0 => {
                if w0 >> 20 != 0 {
                    return Err(Error::Unsupported("SCE relocation with a second code"));
                }
                let offset = u32_at(data, at + 8, "SCE relocation")?;
                out.push(SceReloc {
                    symseg,
                    code,
                    datseg,
                    offset,
                    addend: w1,
                });
                at += 12;
            }
            1 => {
                out.push(SceReloc {
                    symseg,
                    code,
                    datseg,
                    offset: (w0 >> 20) | ((w1 & 0xf_ffff) << 12),
                    addend: w1 >> 20,
                });
                at += 8;
            }
            _ => return Err(Error::Invalid("SCE relocation format")),
        }
    }
    Ok(out)
}

fn get16(mem: &[u8], at: usize, code: u8) -> Result<u16> {
    mem.get(at..at + 2)
        .map(|b| u16::from_le_bytes([b[0], b[1]]))
        .ok_or(Error::Reloc(code, "site outside the segment"))
}

fn get32(mem: &[u8], at: usize, code: u8) -> Result<u32> {
    mem.get(at..at + 4)
        .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
        .ok_or(Error::Reloc(code, "site outside the segment"))
}

fn put16(mem: &mut [u8], at: usize, v: u16) {
    mem[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

fn put32(mem: &mut [u8], at: usize, v: u32) {
    mem[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn field24(code: u8, delta: i64) -> Result<u32> {
    let words = delta >> 2;
    if !(-(1 << 23)..(1 << 23)).contains(&words) {
        return Err(Error::Reloc(code, "branch out of range"));
    }
    Ok((words as u32) & 0x00ff_ffff)
}

fn arm_branch(code: u8, mem: &mut [u8], at: usize, target: u32, place: u32) -> Result<()> {
    let ins = get32(mem, at, code)?;
    let delta = i64::from(target.wrapping_sub(place) as i32);
    let word = if ins >> 28 == 0xf {
        if u32::from(code) == R_ARM_JUMP24 {
            return Err(Error::Reloc(code, "a BLX has no R_ARM_JUMP24 form"));
        }
        let half = ((delta >> 1) & 1) as u32;
        0xfa00_0000 | (half << 24) | field24(code, delta & !1)?
    } else {
        if delta & 3 != 0 {
            return Err(Error::Reloc(code, "ARM target is not word aligned"));
        }
        (ins & 0xff00_0000) | field24(code, delta)?
    };
    put32(mem, at, word);
    Ok(())
}

fn thumb_call(mem: &mut [u8], at: usize, target: u32, place: u32) -> Result<()> {
    let code = R_ARM_THM_CALL as u8;
    let hw1 = get16(mem, at, code)?;
    let hw2 = get16(mem, at + 2, code)?;
    if hw1 & 0xf800 != 0xf000 || hw2 & 0x8000 == 0 || hw2 & 0x5000 == 0 {
        return Err(Error::Reloc(code, "site is not a BL, BLX or B.W"));
    }
    let bl = hw2 & 0x1000 != 0;
    let x = i64::from(target.wrapping_sub(place) as i32);
    let delta = if bl { x & !1 } else { (x + 2) & !3 };
    if !(-(1 << 24)..(1 << 24)).contains(&delta) {
        return Err(Error::Reloc(code, "branch out of range"));
    }
    let d = delta as u32;
    let s = (d >> 24) & 1;
    let i1 = (d >> 23) & 1;
    let i2 = (d >> 22) & 1;
    let j1 = (i1 ^ 1) ^ s;
    let j2 = (i2 ^ 1) ^ s;
    let imm10 = (d >> 12) & 0x3ff;
    let imm11 = (d >> 1) & 0x7ff;
    put16(mem, at, (0xf000 | (s << 10) | imm10) as u16);
    put16(
        mem,
        at + 2,
        ((u32::from(hw2) & 0xd000) | (j1 << 13) | (j2 << 11) | imm11) as u16,
    );
    Ok(())
}

fn arm_mov16(code: u8, mem: &mut [u8], at: usize, imm: u32, top: bool) -> Result<()> {
    let ins = get32(mem, at, code)?;
    let want = if top { 0x0340_0000 } else { 0x0300_0000 };
    if ins & 0x0ff0_0000 != want {
        return Err(Error::Reloc(code, "site is not a MOVW or MOVT"));
    }
    let imm = imm & 0xffff;
    put32(
        mem,
        at,
        (ins & 0xfff0_f000) | ((imm >> 12) << 16) | (imm & 0xfff),
    );
    Ok(())
}

fn thumb_mov16(code: u8, mem: &mut [u8], at: usize, imm: u32, top: bool) -> Result<()> {
    let hw1 = get16(mem, at, code)?;
    let hw2 = get16(mem, at + 2, code)?;
    let want = if top { 0xf2c0 } else { 0xf240 };
    if hw1 & 0xfbf0 != want {
        return Err(Error::Reloc(code, "site is not a Thumb MOVW or MOVT"));
    }
    let imm = imm & 0xffff;
    let i = (imm >> 11) & 1;
    put16(
        mem,
        at,
        ((u32::from(hw1) & 0xfbf0) | (i << 10) | (imm >> 12)) as u16,
    );
    put16(
        mem,
        at + 2,
        ((u32::from(hw2) & 0x8f00) | (((imm >> 8) & 7) << 12) | (imm & 0xff)) as u16,
    );
    Ok(())
}

/// Applies one ARM relocation to the bytes of `mem` at `at`.
///
/// `target` is the final value of symbol plus addend as the toolchain
/// stores it (VitaSDK's `vita-elf-create` keeps the ELF addend, so a branch
/// target already carries the pipeline offset: 8 for ARM, 4 for Thumb) and
/// `place` the final address of the word. Branches take the ELF formula
/// `target - place` into the instruction the linker chose (BL, BLX or a
/// Thumb B.W tail call, which VitaSDK also marks `R_ARM_THM_CALL`), as
/// measured on VitaSDK 2026.08 output; a BLX rounds the distance up to a word as the BFD linker does. `R_ARM_TARGET1` and `R_ARM_TARGET2`
/// act as `R_ARM_ABS32` (that toolchain links both as absolute words).
/// `R_ARM_PREL31` keeps the low 31 bits of `target - place` and bit 31 of
/// the word.
///
/// # Errors
///
/// The code is not handled, the site does not hold the expected instruction,
/// or the value does not fit.
pub fn apply(code: u8, mem: &mut [u8], at: usize, target: u32, place: u32) -> Result<()> {
    match u32::from(code) {
        R_ARM_NONE | R_ARM_V4BX => Ok(()),
        R_ARM_ABS32 | R_ARM_TARGET1 | R_ARM_TARGET2 => {
            get32(mem, at, code)?;
            put32(mem, at, target);
            Ok(())
        }
        R_ARM_REL32 => {
            get32(mem, at, code)?;
            put32(mem, at, target.wrapping_sub(place));
            Ok(())
        }
        R_ARM_PREL31 => {
            let ins = get32(mem, at, code)?;
            let delta = target.wrapping_sub(place);
            put32(mem, at, (ins & 0x8000_0000) | (delta & 0x7fff_ffff));
            Ok(())
        }
        R_ARM_CALL | R_ARM_JUMP24 => arm_branch(code, mem, at, target, place),
        R_ARM_THM_CALL => thumb_call(mem, at, target, place),
        R_ARM_MOVW_ABS_NC => arm_mov16(code, mem, at, target, false),
        R_ARM_MOVT_ABS => arm_mov16(code, mem, at, target >> 16, true),
        R_ARM_THM_MOVW_ABS_NC => thumb_mov16(code, mem, at, target, false),
        R_ARM_THM_MOVT_ABS => thumb_mov16(code, mem, at, target >> 16, true),
        _ => Err(Error::Reloc(code, "unsupported relocation code")),
    }
}
