use super::{Inst, Tx, glsl, op};

#[derive(Clone, Copy)]
pub(super) struct Shape {
    pub(super) axes: usize,
    pub(super) coords: usize,
    pub(super) spv: u32,
    pub(super) array: bool,
    pub(super) fast: [Option<u32>; 4],
}

const fn shape_of(
    axes: usize,
    coords: usize,
    spv: u32,
    array: bool,
    fast: [Option<u32>; 4],
) -> Shape {
    Shape {
        axes,
        coords,
        spv,
        array,
        fast,
    }
}

/// RDNA 2 §8.2.1 DIM, §8.2.4 table 43. Cube addresses already carry
/// projected X,Y and a face, not an unprojected direction vector.
/// FAST binding classes are [LOAD, SAMPLE_LZ, SAMPLE_L, GATHER4_LZ]. Do not
/// coalesce views that happen to have the same SPIR-V representation.
pub(super) const SHAPES: [Shape; 8] = [
    shape_of(1, 1, 0, false, [Some(0), Some(6), None, None]),
    shape_of(2, 2, 1, false, [Some(1), Some(2), Some(8), Some(8)]),
    shape_of(3, 3, 2, false, [Some(3), Some(4), None, None]),
    shape_of(2, 3, 1, true, [None, Some(5), Some(5), None]),
    shape_of(1, 2, 0, true, [None, None, None, None]),
    shape_of(2, 3, 1, true, [None, Some(7), None, None]),
    shape_of(2, 3, 1, false, [None, None, None, None]),
    shape_of(2, 4, 1, true, [None, None, None, None]),
];

pub(super) fn shape(dim: u32, i: &Inst) -> Result<Shape, &'static str> {
    match dim {
        0 if i.op().opcode == 32 && i.raw[1] >> 30 == 0 => (),
        1 | 2 | 5 => (),
        3 if matches!(i.op().opcode, 36 | 39) && i.raw[1] >> 30 == 0 => (),
        3 => return Err("unsupported image view dimension: cube needs FP32 SAMPLE_L or LZ"),
        0 | 4 => return Err("unsupported image view dimension: 1D"),
        _ => return Err("unsupported image view dimension: multisampled"),
    }
    Ok(SHAPES[dim as usize])
}

/// RDNA 2 §§8.2.4, 12.12 and Mesa d31140da prepare_cube_coords:
/// S,T are biased by 1.5 after division by twice the major magnitude.
/// Undo the extra unit, retaining face orientation. Each run of six faces
/// occupies eight address codes but only six physical array layers.
pub(super) fn cube(t: &mut Tx, float: u32, body: &mut [u32]) {
    let one = t.m.c_f32(1.0f32.to_bits());
    for coord in &mut body[..2] {
        *coord = t.m.emit(op::F_SUB, float, &[*coord, one]);
    }
    let eighth = t.m.c_f32(0.125f32.to_bits());
    let two = t.m.c_f32(2.0f32.to_bits());
    let index = t.m.emit(op::F_MUL, float, &[body[2], eighth]);
    let slice = t.ext(float, glsl::FLOOR, &[index]);
    let holes = t.m.emit(op::F_MUL, float, &[slice, two]);
    body[2] = t.m.emit(op::F_SUB, float, &[body[2], holes]);
}
