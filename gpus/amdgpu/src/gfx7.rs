//! Sea Islands ISA rev 1.3, ch. 13: legacy VOP1, VOP2, VOPC, EXP and SOPP.
//! A straight-line region cannot change EXEC or observe another lane. A
//! Vulkan invocation therefore carries one active lane's VGPRs and VCC bit,
//! independent of the host subgroup size. No scalar or cross-lane reads.

use relift_gpu_nv::spirv::{Module, inst, op};

fn reg(v: &[u32; 256], index: u8) -> Result<u32, String> {
    match v[index as usize] {
        0 => Err(format!("gfx7: undefined v{index}")),
        value => Ok(value),
    }
}

fn source(m: &mut Module, v: &[u32; 256], src: u32) -> Result<u32, String> {
    let bits = match src {
        128..=192 => src - 128,
        193..=208 => 192u32.wrapping_sub(src),
        240..=247 => [0.5f32, -0.5, 1., -1., 2., -2., 4., -4.][(src - 240) as usize].to_bits(),
        256..=511 => return reg(v, src as u8),
        _ => return Err(format!("gfx7: unsupported source {src}")),
    };
    Ok(m.c_u32(bits))
}

/// Sea Islands ch. 13. SOPP repeats encode delay only; no NOP reads
/// a register, changes EXEC, or issues a memory operation. VOP1 SRC0
/// selector 255 encodes a trailing literal even though V_NOP ignores it.
fn nop_words(word: u32) -> usize {
    if word >> 16 == 0xbf80 {
        1
    } else if word & 0xfe01fe00 == 0x7e000000 {
        1 + usize::from(word & 511 == 255)
    } else if word >> 17 == 0xd3000000 >> 17 || word >> 18 == 0xd8500000 >> 18 {
        2
    } else {
        0
    }
}

/// Bound discovery at an instruction boundary, not an ignored operand word.
pub fn program_words(code: &[u32]) -> Option<usize> {
    let mut i = 0;
    while let Some(&word) = code.get(i) {
        if word >> 16 == 0xbf81 {
            return Some(i + 1);
        }
        i += match word {
            0xf800180f | 0xf80008cf => 2,
            _ => nop_words(word).max(1),
        };
    }
    None
}

/// Lower a complete wave64 program with one full POS0 or valid-mask MRT0
/// export. Vertex v0 is the unadjusted vertex index for auto-index draws.
pub fn lower(code: &[u32], pixel: bool) -> Result<Vec<u32>, String> {
    let [body @ .., export, channels, 0xbf810000..=0xbf81ffff] = code else {
        return Err("gfx7: expected final export and s_endpgm".into());
    };
    if *export != if pixel { 0xf800180f } else { 0xf80008cf } {
        return Err(format!("gfx7: unsupported export {export:#x}"));
    }
    let mut m = Module::new();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let main = m.id();
    let uint = m.t_u32();
    let boolean = m.t_bool();
    let float = m.t_f32();
    let vec4 = m.t_vec(float, 4);
    let ptr = m.t_ptr(3, vec4);
    let output = m.global(ptr, 3);
    let mut entry = vec![if pixel { 4 } else { 0 }, main, 0x6e69616d, 0, output];
    let mut v = [0; 256];
    let mut vcc = None;
    let void = m.t_void();
    let ty = m.t_fn(void);
    m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    let label = m.id();
    m.emit_void(op::LABEL, &[label]);
    if pixel {
        m.deco(output, 30, &[0]);
        inst(&mut m.modes, op::EXECUTION_MODE, &[main, 7]);
    } else {
        m.deco(output, 11, &[0]);
        let ptr = m.t_ptr(1, uint);
        let index = m.global(ptr, 1);
        m.deco(index, 11, &[42]);
        entry.push(index);
        v[0] = m.emit(op::LOAD, uint, &[index]);
    }
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    let mut words = body.iter();
    while let Some(&word) = words.next() {
        match nop_words(word) {
            1 => continue,
            2 => {
                words.next().ok_or("gfx7: truncated two-word nop")?;
                continue;
            }
            _ => {}
        }
        let dst = (word >> 17) as u8 as usize;
        let src1 = (word >> 9) as u8;
        let a = source(&mut m, &v, word & 511)?;
        if word & 0xfe01fe00 == 0x7e000200 {
            v[dst] = a;
        } else if word & 0xfffe0000 == 0x7d040000 {
            vcc = Some(m.emit(op::I_EQUAL, boolean, &[a, reg(&v, src1)?]));
        } else if word >> 25 == 0 {
            let bit = vcc.ok_or("gfx7: undefined VCC")?;
            v[dst] = m.select(uint, bit, reg(&v, src1)?, a);
        } else {
            return Err(format!("gfx7: unsupported instruction {word:#x}"));
        }
    }
    let mut rgba = [0; 4];
    for (value, index) in rgba.iter_mut().zip(channels.to_le_bytes()) {
        *value = m.bitcast(float, reg(&v, index)?);
    }
    let result = m.emit(op::COMPOSITE_CONSTRUCT, vec4, &rgba);
    m.emit_void(op::STORE, &[output, result]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    Ok(m.finish())
}
