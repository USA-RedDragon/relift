//! Sea Islands ISA rev 1.3, ch. 13: legacy VOP1, VOP2, VOPC, EXP and SOPP.
//! A straight-line region must restore EXEC and cannot observe another lane. A
//! Vulkan invocation therefore carries one active lane's VGPRs and VCC bit,
//! independent of the host subgroup size. Only locally defined scalar values are read.

/// Lower one CI compute wave. Dispatch exactly one workgroup of 64 guest
/// threads (one host invocation) with seven user SGPRs, MODE 0xc0 and
/// exceptions disabled. Bind the ordinary compute ABI and memory window.
pub fn compute_wave(code: &[u32]) -> Result<Vec<u32>, String> {
    compute_module(code).map(|(spv, _)| spv)
}

pub fn compute_module(code: &[u32]) -> Result<(Vec<u32>, u32), String> {
    crate::lower::compute_wave(code, None).map_err(|e| e.to_string())
}

/// Lower compute with known register allocations for M0-relative moves.
/// The caller must reject any nonzero ABI fault before publishing memory writes.
pub fn compute_wave_with_registers(
    code: &[u32],
    sgprs: u32,
    vgprs: u32,
) -> Result<Vec<u32>, String> {
    crate::lower::compute_wave(code, Some((sgprs, vgprs)))
        .map(|(spv, _)| spv)
        .map_err(|e| e.to_string())
}

pub(crate) mod float;
mod integer;
pub(crate) mod packed;
mod single;
mod sop1;
mod sop2;
mod vopc;

use relift_gpu_nv::spirv::{Module, inst, op};

fn reg(v: &[u32; 256], index: u8) -> Result<u32, String> {
    match v[index as usize] {
        0 => Err(format!("gfx7: undefined v{index}")),
        value => Ok(value),
    }
}

fn source(m: &mut Module, v: &[u32; 256], s: &[u32; 104], src: u32) -> Result<u32, String> {
    let bits = match src {
        0..=103 if s[src as usize] != 0 => return Ok(s[src as usize]),
        106 | 107 | 126 | 127 | 251 | 252 => return Err("gfx7: cross-lane mask read".into()),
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

/// S_SWAPPC_B64 s[6:7], s[4:5] at entry. The submitter verifies that
/// the target is the fetch routine immediately after S_ENDPGM.
pub fn has_fetch(code: &[u32]) -> bool {
    code.first() == Some(&0xbe862104)
}

/// Sea Islands 12-43. VM_CNT is bits 3:0. A single outstanding
/// read needs threshold zero before use; no EXP or LGKM is pending.
fn wait_vm(word: u32) -> bool {
    word & 0xffff000f == 0xbf8c0000
}

/// One 256-bit T# at s[0:7] and one S# at s[8:11] for a terminal
/// IMAGE_SAMPLE_LZ followed by S_WAITCNT 0, MRT0 and S_ENDPGM.
pub fn has_sample(code: &[u32]) -> bool {
    matches!(code, [.., 0xf09c0f00, _, wait, 0xf800180f, _, _] if wait_vm(*wait))
}

fn defined_gpr(id: u32) -> Result<u32, String> {
    if id == 0 {
        Err("gfx7: undefined indexed GPR".into())
    } else {
        Ok(id)
    }
}

fn at_offset(m: &mut Module, offset: u32, i: usize) -> u32 {
    let flag = m.t_bool();
    let value = m.c_u32(i as u32);
    m.emit(op::I_EQUAL, flag, &[offset, value])
}

fn indexed_read(
    m: &mut Module,
    bank: &[u32],
    base: usize,
    offset: u32,
    step: usize,
) -> Result<u32, String> {
    if let Some(k) = m.const32(offset) {
        return defined_gpr(
            *bank
                .get(base.saturating_add(k as usize))
                .unwrap_or(&bank[0]),
        );
    }
    let u = m.t_u32();
    let mut value = defined_gpr(bank[0])?;
    for (i, &id) in bank.iter().skip(base).enumerate().step_by(step) {
        let read = at_offset(m, offset, i);
        value = m.select(u, read, defined_gpr(id)?, value);
    }
    Ok(value)
}

fn indexed_write(
    m: &mut Module,
    bank: &mut [u32],
    dst: usize,
    offset: u32,
    step: usize,
    value: u32,
) -> Result<(), String> {
    if let Some(k) = m.const32(offset) {
        if let Some(id) = bank.get_mut(dst.saturating_add(k as usize)) {
            *id = value;
        }
    } else {
        let u = m.t_u32();
        for (i, id) in bank.iter_mut().skip(dst).enumerate().step_by(step) {
            let write = at_offset(m, offset, i);
            *id = m.select(u, write, value, defined_gpr(*id)?);
        }
    }
    Ok(())
}

fn indexed_scalar(
    m: &mut Module,
    bank: &mut [u32],
    word: u32,
    offset: u32,
) -> Result<std::ops::Range<usize>, String> {
    let dst = (word >> 16 & 127) as usize;
    let src = word as u8 as usize;
    let opcode = (word >> 8) as u8;
    let step = 1 + usize::from(opcode & 1);
    if dst >= 104
        || src >= 104
        || (step == 2 && ((dst | src) & 1 != 0 || m.const32(offset).is_some_and(|k| k & 1 != 0)))
    {
        return Err("gfx7: invalid relative scalar register or alignment".into());
    }
    let zero = m.c_u32(0);
    let (from, to) = if opcode < 0x30 {
        (offset, zero)
    } else {
        (zero, offset)
    };
    let start = m
        .const32(to)
        .map_or(dst, |k| dst.saturating_add(k as usize))
        .min(bank.len());
    let end = if m.const32(to).is_some() {
        (start + step).min(bank.len())
    } else {
        bank.len()
    };
    if start < end {
        for half in 0..step {
            let value = indexed_read(m, &bank[half..], src, from, step)?;
            indexed_write(m, &mut bank[half..], dst, to, step, value)?;
        }
    }
    Ok(start..end)
}

fn scalar_move(word: u32) -> bool {
    word & 0xff800000 == 0xbe800000 && matches!((word >> 8) as u8, 3..=30 | 44 | 45 | 52)
}

fn scalar_pair(word: u32) -> bool {
    matches!(word >> 16, 0xbf00..=0xbf0f) || matches!(word >> 23, 0x100..=0x12c)
}

/// Sea Islands ch. 12. Both SOPC and SOPK use EQ, LG, GT, GE, LT,
/// LE for each signedness. The unsigned LE immediate description
/// additionally writes D, so it remains outside this SCC-only group.
fn compare(m: &mut Module, index: u32, a: u32, b: u32) -> u32 {
    let name = ["EQ", "LG", "GT", "GE", "LT", "LE"][(index % 6) as usize];
    let op = crate::lower::cmp_op(name, index < 6).expect("scalar predicate");
    let boolean = m.t_bool();
    m.emit(op, boolean, &[a, b])
}

fn literal(word: u32) -> bool {
    if scalar_pair(word) {
        word as u8 == 255 || (word >> 8) as u8 == 255
    } else if scalar_move(word) {
        word as u8 == 255
    } else {
        word >> 31 == 0 && word & 511 == 255
    }
}

/// CI ch. 13, VOP3a uses bits 25:17, not RDNA opcode positions.
fn logic(m: &mut Module, opcode: u32, a: u32, b: Option<u32>) -> Result<u32, String> {
    let uint = m.t_u32();
    Ok(match opcode {
        0x181 => a,
        0x18e | 0x191..=0x194 => packed::convert(m, opcode, a, 0, false),
        0x1b7 => m.emit(op::NOT, uint, &[a]),
        0x1b8 => m.emit(op::BIT_REVERSE, uint, &[a]),
        0x1b9..=0x1bb => sop1::search(m, [21, 19, 23][(opcode - 0x1b9) as usize], [a, a], false),
        0x109 | 0x10b => {
            let extract = if opcode == 0x109 {
                op::BIT_FIELD_S_EXTRACT
            } else {
                op::BIT_FIELD_U_EXTRACT
            };
            let zero = m.c_u32(0);
            let width = m.c_u32(24);
            let [x, y] = [a, b.ok_or("gfx7: missing multiplicand")?]
                .map(|v| m.emit(extract, uint, &[v, zero, width]));
            m.emit(op::I_MUL, uint, &[x, y])
        }
        0x11b..=0x11d => {
            let op = [op::BITWISE_AND, op::BITWISE_OR, op::BITWISE_XOR][(opcode - 0x11b) as usize];
            m.emit(
                op,
                uint,
                &[a, b.ok_or("gfx7: missing second logic operand")?],
            )
        }
        _ => return integer::binary(m, opcode, a, b.ok_or("gfx7: missing vector operand")?),
    })
}

/// Bound discovery at an instruction boundary, not an ignored operand word.
pub fn program_words(code: &[u32]) -> Option<usize> {
    let mut i = 0;
    while let Some(&word) = code.get(i) {
        if word >> 16 == 0xbf81 {
            let end = i + 1 + if has_fetch(code) { 4 } else { 0 };
            return (end <= code.len()).then_some(end);
        }
        i += match word {
            0xf800180f | 0xf80008cf | 0xf09c0f00 => 2,
            _ if word >> 26 == 0x34 || literal(word) => 2,
            _ => nop_words(word).max(1),
        };
    }
    None
}

/// Sea Islands tables 8.5 and 13 (MUBUF): IDXEN only, v0, s[0:3],
/// zero scalar offset, four channels. The submitter bounds each invocation
/// and admits only a linear four-float buffer with identity selectors.
fn fetch(m: &mut Module, entry: &mut Vec<u32>, v: &mut [u32; 256], dst: usize) {
    let uint = m.t_u32();
    let quad = m.t_vec(uint, 4);
    let array = m.t_runtime_array(quad);
    m.deco(array, 6, &[16]);
    let block = m.t_struct_unique(&[array]);
    m.deco(block, 2, &[]);
    m.member_deco(block, 0, 35, &[0]);
    let pt = m.t_ptr(12, block);
    let buffer = m.global(pt, 12);
    m.deco(buffer, 34, &[0]);
    m.deco(buffer, 33, &[1]);
    m.deco(buffer, 24, &[]);
    entry.push(buffer);
    let ptr = m.t_ptr(12, quad);
    let zero = m.c_u32(0);
    let addr = m.emit(op::ACCESS_CHAIN, ptr, &[buffer, zero, v[0]]);
    let value = m.emit(op::LOAD, quad, &[addr]);
    for i in 0..4 {
        v[dst + i] = m.emit(op::COMPOSITE_EXTRACT, uint, &[value, i as u32]);
    }
}

fn sample(
    m: &mut Module,
    entry: &mut Vec<u32>,
    v: &mut [u32; 256],
    args: u32,
) -> Result<(), String> {
    let src = args as u8;
    let dst = (args >> 8) as u8;
    if args >> 16 != 0x40 || src == 255 || dst > 252 {
        return Err("gfx7: unsupported IMAGE_SAMPLE_LZ operands".into());
    }
    let float = m.t_f32();
    let uint = m.t_u32();
    let image = m.t_image([float, 1, 0, 0, 0, 1, 0]);
    let combined = m.t_sampled_image(image);
    let ptr = m.t_ptr(0, combined);
    let var = m.global(ptr, 0);
    m.deco(var, 34, &[1]);
    m.deco(var, 33, &[3]);
    entry.push(var);
    let resource = m.emit(op::LOAD, combined, &[var]);
    let x = m.bitcast(float, reg(v, src)?);
    let y = m.bitcast(float, reg(v, src + 1)?);
    let xy = m.t_vec(float, 2);
    let uv = m.emit(op::COMPOSITE_CONSTRUCT, xy, &[x, y]);
    let zero = m.c_f32(0);
    let rgba = m.t_vec(float, 4);
    let texel = m.emit(
        op::IMAGE_SAMPLE_EXPLICIT_LOD,
        rgba,
        &[resource, uv, 2, zero],
    );
    for i in 0..4 {
        let channel = m.emit(op::COMPOSITE_EXTRACT, float, &[texel, i]);
        v[usize::from(dst) + i as usize] = m.bitcast(uint, channel);
    }
    Ok(())
}

/// Lower a complete wave64 program with one full POS0 or valid-mask MRT0
/// export. Vertex v0 is the unadjusted vertex index for auto-index draws.
pub fn lower(code: &[u32], pixel: bool) -> Result<Vec<u32>, String> {
    let (code, fetch_dst) = if has_fetch(code) {
        let [_, main @ .., 0xe00c2000, operands, wait, 0xbe802006] = code else {
            return Err("gfx7: expected XYZW fetch, wait and s_setpc_b64 s[6:7]".into());
        };
        let dst = (operands >> 8) as u8;
        if pixel || !wait_vm(*wait) || operands & 0xffff00ff != 0x80000000 || dst > 252 {
            return Err("gfx7: unsupported indexed fetch operands".into());
        }
        (main, Some(usize::from(dst)))
    } else {
        (code, None)
    };
    let [body @ .., export, channels, 0xbf810000..=0xbf81ffff] = code else {
        return Err("gfx7: expected final export and s_endpgm".into());
    };
    if *export != if pixel { 0xf800180f } else { 0xf80008cf } {
        return Err(format!("gfx7: unsupported export {export:#x}"));
    }
    let mut m = Module::new();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    let ext = m.id();
    let mut import = vec![ext];
    import.extend(relift_gpu_nv::spirv::str_words("GLSL.std.450"));
    inst(&mut m.head, op::EXT_INST_IMPORT, &import);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let main = m.id();
    let uint = m.t_u32();
    let float = m.t_f32();
    let vec4 = m.t_vec(float, 4);
    let ptr = m.t_ptr(3, vec4);
    let output = m.global(ptr, 3);
    let mut entry = vec![if pixel { 4 } else { 0 }, main, 0x6e69616d, 0, output];
    let mut m0 = None;
    let allocated = if pixel && !has_sample(code) { 4 } else { 8 };
    let mut v = [0; 256];
    let mut s = [0; 104];
    let mut masks = [None; 54];
    let mut saved = None;
    let mut exec = None;
    let mut scc = None;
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
        if let Some(dst) = fetch_dst {
            fetch(&mut m, &mut entry, &mut v, dst);
        }
    }
    let mut words = body.iter();
    while let Some(&word) = words.next() {
        if word >> 16 == 0xbf8c {
            continue;
        }
        match nop_words(word) {
            1 => continue,
            2 => {
                words.next().ok_or("gfx7: truncated two-word nop")?;
                continue;
            }
            _ => {}
        }
        if word & 0xff80ffff == 0xbe80047e {
            let pair = ((word >> 16) & 127) as usize;
            if exec.is_some()
                || pair >= s.len()
                || !pair.is_multiple_of(2)
                || (pair < 12 && has_sample(code))
            {
                return Err("gfx7: unsupported EXEC save".into());
            }
            saved = Some(pair);
            s[pair..pair + 2].fill(0);
            masks[pair / 2] = None;
            continue;
        }
        if let Some(active) = exec {
            if word >> 8 == 0xbefe04 && saved == Some(word as u8 as usize) {
                exec = None;
                continue;
            }
            if word & 0xfe01fe00 != 0x7e000200 {
                return Err("gfx7: expected masked V_MOV_B32 or EXEC restore".into());
            }
            let dst = (word >> 17) as u8;
            let old = reg(&v, dst)?;
            let value = if literal(word) {
                m.c_u32(*words.next().ok_or("gfx7: missing masked literal")?)
            } else {
                source(&mut m, &v, &s, word & 511)?
            };
            v[dst as usize] = m.select(uint, active, value, old);
            continue;
        }
        if word == 0xf09c0f00 && pixel && words.len() == 2 {
            let operands = words.next().ok_or("gfx7: missing MIMG operands")?;
            if !words.next().is_some_and(|&w| wait_vm(w)) {
                return Err("gfx7: expected vmcnt(0) after sample".into());
            }
            sample(&mut m, &mut entry, &mut v, *operands)?;
            continue;
        }
        let dst = (word >> 17) as u8 as usize;
        let src1 = (word >> 9) as u8;
        let short = word >> 25 == 0x3f && matches!(src1, 0x42..=0x44);
        if short || word >> 26 == 0x34 && matches!(word >> 17 & 511, 0x1c2..=0x1c4) {
            let (op, target, src) = if short {
                (u32::from(src1), dst, word & 511)
            } else {
                let args = *words.next().ok_or("gfx7: truncated relative VOP3")?;
                if word & 0x1ff00 != 0 || args > 511 || args == 255 {
                    return Err("gfx7: invalid relative VOP3 operands".into());
                }
                ((word >> 17 & 511) - 0x180, word as u8 as usize, args)
            };
            let offset = m0.ok_or("gfx7: undefined M0")?;
            let value = if op != 0x42 {
                let base = src
                    .checked_sub(256)
                    .ok_or("gfx7: relative source must be vector")?;
                indexed_read(&mut m, &v[..allocated], base as usize, offset, 1)?
            } else if src == 255 {
                m.c_u32(*words.next().ok_or("gfx7: missing relative literal")?)
            } else {
                source(
                    &mut m,
                    &v,
                    &s,
                    if src >= 256 + allocated as u32 {
                        256
                    } else {
                        src
                    },
                )?
            };
            let to = if op == 0x43 { m.c_u32(0) } else { offset };
            indexed_write(&mut m, &mut v[..allocated], target, to, 1, value)?;
            continue;
        }
        if word >> 26 == 0x34 {
            let opcode = (word >> 17) & 511;
            let args = *words.next().ok_or("gfx7: truncated VOP3a")?;
            if matches!(opcode, 0x144..=0x147 | 0x150) {
                if word & 0x1f000 != 0 {
                    return Err("gfx7: reserved three-input VOP3 bits".into());
                }
                let mut scalar = None;
                let mut inputs = [0; 3];
                for (i, input) in inputs.iter_mut().enumerate() {
                    let src = (args >> (9 * i)) & 511;
                    if src <= 103 && scalar.replace(src).is_some_and(|prev| prev != src) {
                        return Err("gfx7: multiple scalar sources".into());
                    }
                    *input = source(&mut m, &v, &s, src)?;
                }
                v[word as u8 as usize] = single::ternary(&mut m, ext, opcode, inputs, word, args);
                continue;
            }
            if single::supports(opcode) {
                let unary = opcode >= 0x180;
                let modifiers = if matches!(opcode, 0x185 | 0x186) {
                    0
                } else if unary {
                    1
                } else {
                    3
                };
                let allowed = if unary { 511 } else { 0x3ffff };
                if word & 0x1f700 & !(modifiers << 8) != 0
                    || args & !(allowed | (3 << 27) | (modifiers << 29)) != 0
                {
                    return Err("gfx7: invalid single precision operands".into());
                }
                let x = args & 511;
                let y = (args >> 9) & 511;
                if !unary && x <= 103 && y <= 103 && x != y {
                    return Err("gfx7: multiple scalar sources".into());
                }
                let a = source(&mut m, &v, &s, x)?;
                let b = if unary { 0 } else { source(&mut m, &v, &s, y)? };
                v[word as u8 as usize] = single::emit(&mut m, ext, opcode, [a, b], word, args);
                continue;
            }
            if (0x191..=0x194).contains(&opcode) {
                if word & 0x1f700 != 0 || args & 0xe7fffe00 != 0 {
                    return Err("gfx7: invalid byte conversion modifiers".into());
                }
                let a = source(&mut m, &v, &s, args & 511)?;
                v[word as u8 as usize] =
                    packed::convert(&mut m, opcode, a, (args >> 27) & 3, word & 0x800 != 0);
                continue;
            }
            let three = integer::ternary(opcode);
            if opcode < 32 {
                if word & 0x1fc00 != 0 || args & 0x9ffc0000 != 0 {
                    return Err("gfx7: invalid float compare modifiers".into());
                }
            } else if word & 0x1ff00 != 0
                || (!three && opcode != 0x100 && args >> 18 != 0)
                || args >> 27 != 0
            {
                return Err("gfx7: unsupported logic modifier or third source".into());
            }
            let target = word as u8 as usize;
            if opcode < 0x100 {
                if target != vopc::VCC
                    && (target >= s.len()
                        || !target.is_multiple_of(2)
                        || (target < 12 && has_sample(code)))
                {
                    return Err("gfx7: invalid compare mask destination".into());
                }
                let bit = if opcode < 32 {
                    let a = source(&mut m, &v, &s, args & 511)?;
                    let b = source(&mut m, &v, &s, (args >> 9) & 511)?;
                    float::compare(&mut m, opcode, a, b, (word >> 8) & 3, args >> 29)
                } else {
                    vopc::emit(&mut m, &v, &s, opcode, [args & 511, args >> 9], None)?
                };
                if saved == Some(target) {
                    saved = None;
                }
                if (16..32).contains(&opcode) {
                    exec = Some(bit);
                }
                masks[target / 2] = Some(bit);
                if target != vopc::VCC {
                    s[target..target + 2].fill(0);
                }
                continue;
            }
            if (0x161..=0x163).contains(&opcode) {
                let src = args & 511;
                if target == 255 || matches!(src, 255 | 511) {
                    return Err("gfx7: invalid vector shift pair".into());
                }
                let pair = if src >= 256 {
                    [reg(&v, src as u8)?, reg(&v, src as u8 + 1)?]
                } else {
                    sop1::operand(&mut m, &s, src as u8, None, scc, true, false)?
                };
                let count = source(&mut m, &v, &s, args >> 9)?;
                let shift = [31, 33, 35][(opcode - 0x161) as usize];
                let result = sop2::shift(&mut m, shift, pair, count);
                v[target..target + 2].copy_from_slice(&result);
                continue;
            }
            if opcode == 0x100 {
                let mask = (args >> 18) as usize;
                let bit = masks
                    .get(mask / 2)
                    .copied()
                    .flatten()
                    .filter(|_| mask.is_multiple_of(2))
                    .ok_or("gfx7: undefined lane mask")?;
                let a = source(&mut m, &v, &s, args & 511)?;
                let b = source(&mut m, &v, &s, (args >> 9) & 511)?;
                v[target] = m.select(uint, bit, b, a);
                continue;
            }
            let a = source(&mut m, &v, &s, args & 511)?;
            if three {
                let b = source(&mut m, &v, &s, (args >> 9) & 511)?;
                let c = source(&mut m, &v, &s, args >> 18)?;
                v[target] = integer::three(&mut m, opcode, a, b, c);
                continue;
            }
            let b = if opcode < 0x180 {
                Some(source(&mut m, &v, &s, args >> 9)?)
            } else {
                None
            };
            v[word as u8 as usize] = logic(&mut m, opcode, a, b)?;
            continue;
        }
        let index = ((word >> 16) & 127) as usize;
        if matches!(word >> 23, 0x160 | 0x162 | 0x16f) {
            if index >= s.len() || (index < 12 && has_sample(code)) {
                return Err("gfx7: unsupported immediate destination".into());
            }
            if saved == Some(index & !1) {
                saved = None;
            }
            masks[index / 2] = None;
            let immediate = m.c_u32(word as i16 as u32);
            s[index] = match word >> 23 {
                0x160 => immediate,
                _ if s[index] == 0 => return Err("gfx7: undefined immediate destination".into()),
                0x162 => m.select(uint, scc.ok_or("gfx7: undefined SCC")?, immediate, s[index]),
                _ => sop2::emit(&mut m, 2, s[index], immediate, &mut scc)?,
            };
            continue;
        }
        if matches!(word >> 23, 0x163..=0x16d) {
            let op = (word >> 23) - 0x163;
            let a = source(&mut m, &v, &s, index as u32)?;
            if index >= s.len() {
                return Err("gfx7: unsupported CMPK destination".into());
            }
            let b = m.c_u32(if op < 6 {
                word as i16 as u32
            } else {
                word & 0xffff
            });
            scc = Some(compare(&mut m, op, a, b));
            continue;
        }
        if scalar_pair(word) {
            let extra = if literal(word) {
                Some(*words.next().ok_or("gfx7: missing scalar literal")?)
            } else {
                None
            };
            let opcode = (word >> 23) & 127;
            let sopc = word >> 16 >= 0xbf00;
            let wide = !sopc
                && matches!(
                    opcode,
                    11 | 15 | 17 | 19 | 21 | 23 | 25 | 27 | 29 | 31 | 33 | 35 | 37 | 41 | 42
                );
            let first = sop1::operand(
                &mut m,
                &s,
                word as u8,
                extra,
                scc,
                if sopc {
                    index >= 14
                } else {
                    wide && opcode != 37
                },
                matches!(opcode, 35 | 42),
            )?;
            let second = sop1::operand(
                &mut m,
                &s,
                (word >> 8) as u8,
                extra,
                scc,
                wide && opcode < 30,
                false,
            )?;
            let (a, b) = (first[0], second[0]);
            if word >> 30 == 2 && word >> 23 <= 0x12c {
                if index >= s.len() || (index < 12 && has_sample(code)) {
                    return Err("gfx7: unsupported scalar destination".into());
                }
                if saved == Some(index & !1) {
                    saved = None;
                }
                masks[index / 2] = None;
                if wide {
                    if !index.is_multiple_of(2) {
                        return Err("gfx7: odd scalar pair destination".into());
                    }
                    s[index..index + 2]
                        .copy_from_slice(&sop2::wide(&mut m, opcode, first, second, &mut scc)?);
                } else {
                    s[index] = sop2::emit(&mut m, opcode, a, b, &mut scc)?;
                }
            } else if index >= 12 {
                scc = Some(sop2::test_bit(&mut m, index, first, b));
            } else {
                scc = Some(compare(&mut m, index as u32, a, b));
            }
            continue;
        }
        if word >> 25 == 0x3e {
            let extra = if literal(word) {
                Some(*words.next().ok_or("gfx7: missing compare literal")?)
            } else {
                None
            };
            let bit = if dst < 32 {
                let a = if let Some(bits) = extra {
                    m.c_u32(bits)
                } else {
                    source(&mut m, &v, &s, word & 511)?
                };
                float::compare(&mut m, dst as u32, a, reg(&v, src1)?, 0, 0)
            } else {
                vopc::emit(
                    &mut m,
                    &v,
                    &s,
                    dst as u32,
                    [word & 511, 256 + u32::from(src1)],
                    extra,
                )?
            };
            if (16..32).contains(&dst) {
                exec = Some(bit);
            }
            masks[vopc::VCC / 2] = Some(bit);
            continue;
        }
        let extra = if literal(word) {
            Some(*words.next().ok_or("gfx7: missing literal")?)
        } else {
            None
        };
        if word & 0xff800000 == 0xbe800000 && matches!((word >> 8) as u8, 0x2e..=0x31) {
            let count = if has_sample(code) { 16 } else { 8 };
            if masks[vopc::VCC / 2].is_some() {
                s[count - 2..count].fill(0);
            }
            let touched = indexed_scalar(
                &mut m,
                &mut s[..count],
                word,
                m0.ok_or("gfx7: undefined M0")?,
            )?;
            for reg in touched {
                if count == 16 && reg < 12 {
                    return Err("gfx7: relative descriptor overwrite".into());
                }
                if saved == Some(reg & !1) {
                    saved = None;
                }
                masks[reg / 2] = None;
                if reg >= count - 2 {
                    masks[vopc::VCC / 2] = None;
                }
            }
            continue;
        }
        if word >> 8 == 0xbefc03 {
            m0 = Some(sop1::operand(&mut m, &s, word as u8, extra, scc, false, false)?[0]);
            continue;
        }
        if scalar_move(word) {
            if index >= s.len() || (index < 12 && has_sample(code)) {
                return Err("gfx7: unsupported scalar destination".into());
            }
            if saved == Some(index & !1) {
                saved = None;
            }
            masks[index / 2] = None;
            sop1::emit(&mut m, word, &mut s, extra, &mut scc)?;
            continue;
        }
        let a = if let Some(bits) = extra {
            m.c_u32(bits)
        } else {
            source(&mut m, &v, &s, word & 511)?
        };
        let unary = word >> 25 == 0x3f;
        let opcode = if unary {
            0x180 + u32::from(src1)
        } else {
            0x100 + (word >> 25)
        };
        if single::supports(opcode) {
            let b = if unary { 0 } else { reg(&v, src1)? };
            v[dst] = single::emit(&mut m, ext, opcode, [a, b], 0, 0);
        } else if unary {
            v[dst] = logic(&mut m, 0x180 + u32::from(src1), a, None)?;
        } else if matches!(word >> 25, 9..=12 | 0x11..=0x1e | 0x22 | 0x30 | 0x31) {
            v[dst] = logic(&mut m, 0x100 + (word >> 25), a, Some(reg(&v, src1)?))?;
        } else if word >> 25 == 0 {
            let bit = masks[vopc::VCC / 2].ok_or("gfx7: undefined VCC")?;
            v[dst] = m.select(uint, bit, reg(&v, src1)?, a);
        } else {
            return Err(format!("gfx7: unsupported instruction {word:#x}"));
        }
    }
    if exec.is_some() {
        return Err("gfx7: export requires restored EXEC".into());
    }
    inst(&mut m.head, op::ENTRY_POINT, &entry);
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
