//! Sea Islands §§6.2, 12, 13. The admitted RSRC1 selects MODE=0:
//! flush denorms, no IEEE signaling-NaN mode and no DX10 NaN clamp.
//! Use the VOP3a CLAMP field definition, not the conflicting §6 overview.
//! LLVM SIFoldOperands and Mesa ACO treat OMOD as unsafe for signed
//! zeros. Native gfx1036 normalizes zero before scaling and at CLAMP,
//! not after scaling.
use super::{Module, op};
use relift_gpu_nv::spirv::glsl;

pub(super) fn supports(code: u32) -> bool {
    matches!(code, 0x103..=0x105 | 0x108 | 0x10d..=0x110 | 0x185 | 0x186 | 0x1a0..=0x1a4)
}

fn flush(m: &mut Module, bits: u32) -> u32 {
    let u = m.t_u32();
    let b = m.t_bool();
    let f = m.t_f32();
    let sign = m.c_u32(0x80000000);
    let magnitude = m.c_u32(0x7fffffff);
    let min = m.c_u32(0x800000);
    let zero = m.emit(op::BITWISE_AND, u, &[bits, sign]);
    let mag = m.emit(op::BITWISE_AND, u, &[bits, magnitude]);
    let tiny = m.emit(op::U_LESS_THAN, b, &[mag, min]);
    let result = m.select(u, tiny, zero, bits);
    m.bitcast(f, result)
}

fn input(m: &mut Module, x: u32, abs: bool, neg: bool) -> u32 {
    let u = m.t_u32();
    let mask = m.c_u32(if abs { 0x7fffffff } else { u32::MAX });
    let sign = m.c_u32(if neg { 0x80000000 } else { 0 });
    let mag = m.emit(op::BITWISE_AND, u, &[x, mask]);
    let value = m.emit(op::BITWISE_XOR, u, &[mag, sign]);
    flush(m, value)
}

fn arithmetic(m: &mut Module, op: u16, x: u32, y: u32) -> u32 {
    let f = m.t_f32();
    let u = m.t_u32();
    let value = m.emit(op, f, &[x, y]);
    m.deco(value, 42, &[]);
    let bits = m.bitcast(u, value);
    flush(m, bits)
}

fn choose(m: &mut Module, code: u32, x: u32, y: u32) -> u32 {
    let f = m.t_f32();
    let b = m.t_bool();
    let cmp = if code & 1 != 0 {
        op::F_ORD_LESS_THAN
    } else {
        op::F_ORD_GREATER_THAN_EQUAL
    };
    let first = m.emit(cmp, b, &[x, y]);
    let result = m.select(f, first, x, y);
    if code < 0x10f {
        return result;
    }
    let valid = m.emit(op::F_ORD_EQUAL, b, &[y, y]);
    let value = m.select(f, valid, result, x);
    let valid = m.emit(op::F_ORD_EQUAL, b, &[x, x]);
    m.select(f, valid, value, y)
}

fn cube(m: &mut Module, ext: u32, code: u32, [x, y, z]: [u32; 3]) -> u32 {
    let f = m.t_f32();
    let b = m.t_bool();
    let [ax, ay, az] = [x, y, z].map(|v| m.glsl_op(ext, f, glsl::F_ABS, &[v]));
    let y_first = m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[ay, ax]);
    let zx = m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[az, ax]);
    let zy = m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[az, ay]);
    let z_first = m.emit(op::LOGICAL_AND, b, &[zx, zy]);
    let xy = m.select(f, y_first, y, x);
    let major = m.select(f, z_first, z, xy);
    let zero = m.c_f32(0);
    let negative = m.emit(op::F_ORD_LESS_THAN, b, &[major, zero]);
    match code {
        0x144 => {
            let two = m.c_f32(2f32.to_bits());
            let four = m.c_f32(4f32.to_bits());
            let one = m.c_f32(1f32.to_bits());
            let face = m.select(f, y_first, two, zero);
            let face = m.select(f, z_first, four, face);
            let sign = m.select(f, negative, one, zero);
            arithmetic(m, op::F_ADD, face, sign)
        }
        0x145 => {
            let nx = m.emit(op::F_NEGATE, f, &[x]);
            let nz = m.emit(op::F_NEGATE, f, &[z]);
            let sx = m.select(f, negative, z, nz);
            let sz = m.select(f, negative, nx, x);
            let sxy = m.select(f, y_first, x, sx);
            m.select(f, z_first, sz, sxy)
        }
        0x146 => {
            let ny = m.emit(op::F_NEGATE, f, &[y]);
            let nz = m.emit(op::F_NEGATE, f, &[z]);
            let ty = m.select(f, negative, nz, z);
            let txy = m.select(f, y_first, ty, ny);
            m.select(f, z_first, ny, txy)
        }
        _ => arithmetic(m, op::F_ADD, major, major),
    }
}

fn mullit(m: &mut Module, [x, y, z]: [u32; 3]) -> u32 {
    let f = m.t_f32();
    let b = m.t_bool();
    let zero = m.c_f32(0);
    let sentinel = m.c_f32(0xff7fffff);
    let valid = m.emit(op::F_ORD_GREATER_THAN, b, &[y, sentinel]);
    let lit = m.emit(op::F_ORD_GREATER_THAN, b, &[z, zero]);
    let enabled = m.emit(op::LOGICAL_AND, b, &[valid, lit]);
    let x_zero = m.emit(op::F_ORD_EQUAL, b, &[x, zero]);
    let y_zero = m.emit(op::F_ORD_EQUAL, b, &[y, zero]);
    let either_zero = m.emit(op::LOGICAL_OR, b, &[x_zero, y_zero]);
    let product = arithmetic(m, op::F_MUL, x, y);
    let value = m.select(f, either_zero, zero, product);
    m.select(f, enabled, value, sentinel)
}

pub(super) fn ternary(
    m: &mut Module,
    ext: u32,
    code: u32,
    mut src: [u32; 3],
    word: u32,
    args: u32,
) -> u32 {
    for (i, v) in src.iter_mut().enumerate() {
        *v = input(m, *v, word & (256 << i) != 0, args & (1 << (29 + i)) != 0);
    }
    let result = if code == 0x150 {
        mullit(m, src)
    } else {
        cube(m, ext, code, src)
    };
    output(m, result, word, args)
}

pub(super) fn emit(
    m: &mut Module,
    ext: u32,
    code: u32,
    src: [u32; 2],
    word: u32,
    args: u32,
) -> u32 {
    let f = m.t_f32();
    let value = if matches!(code, 0x185 | 0x186) {
        let operation = if code == 0x185 {
            op::CONVERT_S_TO_F
        } else {
            op::CONVERT_U_TO_F
        };
        m.emit(operation, f, &[src[0]])
    } else {
        let x = input(m, src[0], word & 256 != 0, args & (1 << 29) != 0);
        if code >= 0x1a0 {
            let op = [
                glsl::FLOOR,
                glsl::TRUNC,
                glsl::CEIL,
                glsl::ROUND_EVEN,
                glsl::FLOOR,
            ][(code - 0x1a0) as usize];
            let rounded = m.glsl_op(ext, f, op, &[x]);
            if code == 0x1a0 {
                let b = m.t_bool();
                let fraction = arithmetic(m, op::F_SUB, x, rounded);
                let one = m.c_f32(1f32.to_bits());
                let limit = m.c_f32(0x3f7fffff);
                let endpoint = m.emit(op::F_ORD_EQUAL, b, &[fraction, one]);
                m.select(f, endpoint, limit, fraction)
            } else {
                rounded
            }
        } else {
            let y = input(m, src[1], word & 512 != 0, args & (1 << 30) != 0);
            match code {
                0x103 => arithmetic(m, op::F_ADD, x, y),
                0x104 => arithmetic(m, op::F_SUB, x, y),
                0x105 => arithmetic(m, op::F_SUB, y, x),
                0x108 => arithmetic(m, op::F_MUL, x, y),
                _ => choose(m, code, x, y),
            }
        }
    };
    output(m, value, word, args)
}

fn output(m: &mut Module, mut value: u32, word: u32, args: u32) -> u32 {
    let f = m.t_f32();
    let u = m.t_u32();
    let b = m.t_bool();
    let scale = (args >> 27) & 3;
    if scale != 0 {
        let factor = m.c_f32([1f32, 2., 4., 0.5][scale as usize].to_bits());
        let zero = m.c_f32(0);
        let is_zero = m.emit(op::F_ORD_EQUAL, b, &[value, zero]);
        let scaled = arithmetic(m, op::F_MUL, value, factor);
        value = m.select(f, is_zero, zero, scaled);
    }
    if word & 0x800 != 0 {
        let zero = m.c_f32(0);
        let one = m.c_f32(1f32.to_bits());
        let below = m.emit(op::F_ORD_LESS_THAN_EQUAL, b, &[value, zero]);
        let above = m.emit(op::F_ORD_GREATER_THAN, b, &[value, one]);
        value = m.select(f, below, zero, value);
        value = m.select(f, above, one, value);
    }
    m.bitcast(u, value)
}
