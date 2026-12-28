//! Sea Islands 6.2, table 12.2 and chapter 13. Integer comparisons do not
//! accept floating-point source modifiers. An invocation tracks its own bit
//! of each compare destination, not the numeric value of a wave ballot.

use super::{Module, op, source};

pub(super) const VCC: usize = 106;

pub(super) fn emit(
    m: &mut Module,
    v: &[u32; 256],
    s: &[u32; 104],
    opcode: u32,
    src: [u32; 2],
    literal: Option<u32>,
) -> Result<u32, String> {
    if opcode & !0x67 != 0x80 {
        return Err(format!("gfx7: unsupported vector compare {opcode:#x}"));
    }
    let signed = opcode & 64 == 0;
    let wide = opcode & 32 != 0;
    let mut operand = |index| {
        if index == 255 {
            let bits = literal.ok_or("gfx7: VOP3a literal")?;
            return Ok::<_, String>((
                m.c_u32(bits),
                m.c_u32(if signed {
                    (bits as i32 >> 31) as u32
                } else {
                    0
                }),
            ));
        }
        let lo = source(m, v, s, index)?;
        let hi = if wide {
            match index {
                0..=102 if index.is_multiple_of(2) => s[(index + 1) as usize],
                256..=510 => v[(index - 255) as usize],
                128..=192 => m.c_u32(0),
                193..=208 => m.c_u32(u32::MAX),
                _ => return Err("gfx7: invalid compare pair".into()),
            }
        } else {
            0
        };
        if wide && hi == 0 {
            return Err("gfx7: undefined high compare operand".into());
        }
        Ok((lo, hi))
    };
    let (a, ah) = operand(src[0])?;
    let (b, bh) = operand(src[1])?;
    let name = match opcode & 7 {
        0 => return Ok(m.c_bool(false)),
        7 => return Ok(m.c_bool(true)),
        i => ["LT", "EQ", "LE", "GT", "LG", "GE"][i as usize - 1],
    };
    let cmp = |sign| crate::lower::cmp_op(name, sign).expect("integer predicate");
    let boolean = m.t_bool();
    let lo = m.emit(cmp(signed && !wide), boolean, &[a, b]);
    if !wide {
        return Ok(lo);
    }
    let equal = m.emit(op::I_EQUAL, boolean, &[ah, bh]);
    let hi = m.emit(cmp(signed), boolean, &[ah, bh]);
    Ok(m.select(boolean, equal, lo, hi))
}
