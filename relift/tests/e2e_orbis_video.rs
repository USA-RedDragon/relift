//! Authored Jaguar program: clear a padded linear BGRA buffer and present it through PS4 VideoOut.
#[path = "e2e_orbis_video/compute.rs"]
mod compute;
#[path = "tiny/orbis_profile.rs"]
mod orbis_profile;
mod tiny;

use relift_orbis_formats::synth::{self, ImportSpec, Spec};

const WIDTH: u32 = 1920;
const HEIGHT: u32 = 1080;
const PITCH: u32 = 2048;

#[derive(Clone, Copy, PartialEq)]
enum Scene {
    Clear,
    Triangle,
    Attribute,
    Logic(bool),
    Scalar(u32),
    Compare(u32),
    Valu(bool),
    Unary(u32),
    Wide(u32),
    Packed(u32),
    Single(u32),
    Fields(u32),
    FloatCompare(bool, u32),
    Integer(u32, u32, usize),
    Indexed,
    Fetch,
    Texture,
    Filter,
    Blend,
    Mask,
    Scissor,
    CullFront,
    CullBack,
    Depth,
    DepthIndexed,
    DepthIndexAlias,
    DepthFetch,
    DepthFetchAlias,
    ColorFetchAlias,
    DepthCompare,
    DepthReadOnly,
    SubmitDone,
}

/// Sea Islands 13, VOP1/VOP2 and VOP3a (384/256 plus short opcode).
/// Each comparison retains the prior red channel on success or zeros
/// it on failure. The expected bit patterns come from the scalar truth
/// tables, never from a decoded instruction or from the RDNA backend.
fn logic(wide: bool) -> Vec<u32> {
    let a: u32 = 0x8163_efe4;
    let b: u32 = 0x3219_540b;
    let mut code = vec![0x7e0002f2, 0x7e020280, 0x7e0402ff, b, 0xbe8003ff, a];
    for (opcode, expected) in [
        (0x181, a),
        (0x1b7, !a),
        (0x1b8, a.reverse_bits()),
        (0x11b, a & b),
        (0x11c, a | b),
        (0x11d, a ^ b),
    ] {
        let unary = opcode >= 0x180;
        if wide {
            code.extend([
                0xd0000003 | (opcode << 17),
                if unary { 0 } else { 0x102 << 9 },
            ]);
        } else if unary {
            code.extend([0x7e0600ff | ((opcode - 0x180) << 9), a]);
        } else {
            code.extend([((opcode - 0x100) << 25) | 0x604ff, a]);
        }
        code.extend([0x7d0406ff, expected, 0x00000080]);
    }
    code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    code
}

/// Sea Islands ch. 12 SOPC and SOPK descriptions, in EQ, LG, GT, GE,
/// LT, LE order. A mismatch clears s2 permanently. Compare the same bits
/// as signed and unsigned, and sign-extend only signed immediates.
fn scalar(a: u32) -> Vec<u32> {
    let b = 0xffff8000u32;
    let mut code = vec![0xbe8003ff, a, 0xbe8103ff, b, 0xbe8203f2];
    for (base, left, right) in [
        (0xbf000100, i64::from(a as i32), i64::from(b as i32)),
        (0xbf060100, i64::from(a), i64::from(b)),
        (0xb1808000, i64::from(a as i32), -32768),
        (0xb4808000, i64::from(a), 32768),
    ] {
        for (index, expected) in [
            left == right,
            left != right,
            left > right,
            left >= right,
            left < right,
            left <= right,
        ]
        .into_iter()
        .enumerate()
        {
            if base == 0xb4808000 && index == 5 {
                continue;
            }
            let shift = if base >> 24 == 0xbf { 16 } else { 23 };
            let instruction = base + ((index as u32) << shift);
            if shift == 16 && (index as u32 & 1) == (a >> 31) {
                if a & 1 == 0 {
                    code.extend([instruction | 255, a]);
                } else {
                    code.extend([instruction | 0xff00, b]);
                }
            } else {
                code.push(instruction);
            }
            code.push(if expected { 0x85028002 } else { 0x85020280 });
        }
    }
    code.extend([0x7e000202, 0x7e020280, 0xf800180f, 0x00010100, 0xbf810000]);
    code
}

/// Sea Islands 13-4: check both SDST and SCC after each instruction.
/// BFM and MUL preserve the incoming bit. CSELECT never changes SCC.
fn integer(a: u32, b: u32, part: usize) -> Vec<u32> {
    let mut code = vec![0xbe8003ff, a, 0xbe8103ff, b, 0xbe8303f2];
    let carry = a & 1 != 0;
    let signed_a = a as i32;
    let signed_b = b as i32;
    let (sum, add) = signed_a.overflowing_add(signed_b);
    let (diff, sub) = signed_a.overflowing_sub(signed_b);
    let ab = u64::from(a);
    let bc = u64::from(b) + u64::from(carry);
    let nz = |v: u32| (v, v != 0);
    let tests = [
        (0, a.overflowing_add(b)),
        (1, a.overflowing_sub(b)),
        (2, (sum as u32, add)),
        (3, (diff as u32, sub)),
        (4, ((ab + bc) as u32, ab + bc > u64::from(u32::MAX))),
        (5, (ab.wrapping_sub(bc) as u32, ab < bc)),
        (6, (signed_a.min(signed_b) as u32, signed_a < signed_b)),
        (7, (a.min(b), a < b)),
        (8, (signed_a.max(signed_b) as u32, signed_a > signed_b)),
        (9, (a.max(b), a > b)),
        (14, nz(a & b)),
        (16, nz(a | b)),
        (18, nz(a ^ b)),
        (20, nz(a & !b)),
        (22, nz(a | !b)),
        (24, nz(!(a & b))),
        (26, nz(!(a | b))),
        (28, nz(!(a ^ b))),
        (30, nz(a.wrapping_shl(b))),
        (32, nz(a.wrapping_shr(b))),
        (34, nz(signed_a.wrapping_shr(b) as u32)),
        (36, (((1u32 << (a & 31)) - 1) << (b & 31), carry)),
        (38, (a.wrapping_mul(b), carry)),
        (44, nz(diff.unsigned_abs())),
    ];
    for &(op, (result, flag)) in &tests[part * 8..][..8] {
        if matches!(op, 4 | 5 | 36 | 38) {
            code.push(if carry { 0xbf008080 } else { 0xbf008180 });
        }
        let inst = 0x80020000 | (op << 23);
        if a == 0 {
            code.push(inst | 0x100);
        } else if carry {
            code.extend([inst | 0x1ff, a]);
        } else {
            code.extend([inst | 0xff00, b]);
        }
        code.extend([
            if flag { 0x85038003 } else { 0x85030380 },
            0xbf00ff02,
            result,
            0x85038003,
        ]);
    }
    code.extend([0x7e000203, 0x7e020280, 0xf800180f, 0x00010100, 0xbf810000]);
    code
}

/// AMD Sea Islands table 12.2. Each wrong predicate permanently clears red.
fn predicates(base: u32, a: u64, b: u64, form: u32) -> Vec<u32> {
    let a = if form != 2 {
        a
    } else if base == 0xa0 {
        a as i32 as u64
    } else {
        u64::from(a as u32)
    };
    let mut code = vec![0x7e0002f2, 0x7e020280];
    for (reg, bits) in [(2, a), (4, b)] {
        code.extend([
            0x7e0002ff | (reg << 17),
            bits as u32,
            0x7e0202ff | (reg << 17),
            (bits >> 32) as u32,
        ]);
    }
    let order = match base {
        0x80 => (a as i32).cmp(&(b as i32)),
        0xa0 => (a as i64).cmp(&(b as i64)),
        0xc0 => (a as u32).cmp(&(b as u32)),
        0xe0 => a.cmp(&b),
        _ => unreachable!(),
    };
    for (i, pass) in [
        false,
        order.is_lt(),
        order.is_eq(),
        order.is_le(),
        order.is_gt(),
        order.is_ne(),
        order.is_ge(),
        true,
    ]
    .into_iter()
    .enumerate()
    {
        let op = (base + i as u32) << 17;
        if form == 1 {
            code.extend([
                0xd000000c | op,
                0x102 | (0x104 << 9),
                0xd2000000,
                (12 << 18) | if pass { 0x20101 } else { 0x20300 },
            ]);
        } else {
            if form == 2 {
                code.extend([0x7c0008ff | op, a as u32]);
            } else {
                code.push(0x7c000902 | op);
            }
            code.push(if pass { 0x101 } else { 0x300 });
        }
    }
    code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    code
}

/// Sea Islands 1.3 ch. 13, VOP2 and VOP3a. A failed check clears red
/// permanently. Keep shifts modulo 32, including the BFM width and offset.
fn valu(stripe: u32, vertex: bool) -> Vec<u32> {
    let (a, b, c): (u32, u32, u32) = [
        (0, 0, 0),
        (0x80000001, 31, 0xffffffff),
        (31, 0xffffffe0, 42),
        (0xffffffff, 0x80000001, 31),
        (0x13579bce, 0xfffffffc, 0x13579bce),
    ][stripe as usize % 5];
    let mut code = vec![
        0x7e0002f2, 0x7e020280, 0x7e0402ff, a, 0x7e0602ff, b, 0x7e0802ff, c,
    ];
    if vertex {
        code.insert(0, 0x7e0c0300);
    }
    let x = a as i32;
    let y = b as i32;
    let binary = [
        (0x111, x.min(y) as u32),
        (0x112, x.max(y) as u32),
        (0x113, a.min(b)),
        (0x114, a.max(b)),
        (0x115, a.wrapping_shr(b)),
        (0x116, b.wrapping_shr(a)),
        (0x117, x.wrapping_shr(b) as u32),
        (0x118, y.wrapping_shr(a) as u32),
        (0x119, a.wrapping_shl(b)),
        (0x11a, b.wrapping_shl(a)),
        (0x11e, ((1u32 << (a & 31)) - 1) << (b & 31)),
        (0x122, a.count_ones().wrapping_add(b)),
    ];
    let mut signed = [x, y, c as i32];
    let mut unsigned = [a, b, c];
    signed.sort_unstable();
    unsigned.sort_unstable();
    let long = [
        (0x152, signed[0] as u32),
        (0x153, unsigned[0]),
        (0x155, signed[2] as u32),
        (0x156, unsigned[2]),
        (0x158, signed[1] as u32),
        (0x159, unsigned[1]),
        (0x169, a.wrapping_mul(b)),
        (0x16b, x.wrapping_mul(y) as u32),
    ];
    let group = stripe / 5;
    let ops: &[(u32, u32)] = if group < 6 {
        &binary.as_chunks::<6>().0[(group % 2) as usize]
    } else {
        &long.as_chunks::<4>().0[(group - 6) as usize]
    };
    for &(op, expected) in ops {
        match group {
            0 | 1 => code.push(((op - 0x100) << 25) | 0x000a0702),
            2 | 3 => code.extend([((op - 0x100) << 25) | 0x000a06ff, a]),
            _ => {
                let third = if (0x152..=0x159).contains(&op) {
                    0x104 << 18
                } else {
                    0
                };
                code.extend([0xd0000005 | (op << 17), 0x102 | (0x103 << 9) | third]);
            }
        }
        code.extend([0x7d040aff, expected, 0x00000080]);
    }
    if vertex {
        code.extend([
            0x7d040c81, 0x000800f3, 0x7d040c82, 0x000a00f3, 0x7e0e02f2, 0xf80008cf, 0x07010504,
            0xbf810000,
        ]);
    } else {
        code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    }
    assert!(code.len() <= 64);
    code
}
/// Sea Islands 6.2 and 12.1. Check the destination bit independently
/// of the masked VGPR write; restore the original EXEC before exporting.
fn float_compare(stripe: u32, vertex: bool, part: u32) -> Vec<u32> {
    let form = stripe % 24;
    let wide = form < 16;
    let update = part != 0;
    let (a, b) = match form {
        16 => (0x80000000, 0),
        17 => (0x7fc00001, 0x3f800000),
        18 => (0xff800000, 0x7f800000),
        19 => (0x00000001, 0),
        20 => (0x3f800000, 0xffc00001),
        21 => (0x40000000, 0xbf800000),
        22 => (0x7f800000, 0x7f800000),
        23 => (0xbf800000, 0x3f800000),
        _ => (0xc0000000, 0xbf800000),
    };
    let value = |bits: u32, i: u32| {
        let mut f = f32::from_bits(bits);
        if f.is_subnormal() {
            f = 0.;
        }
        if wide && form & (1 << i) != 0 {
            f = f.abs();
        }
        if wide && form & (4 << i) != 0 {
            f = -f;
        }
        f
    };
    let x = value(a, 0);
    let y = value(b, 1);
    let ordered = !x.is_nan() && !y.is_nan();
    let lg = ordered && x != y;
    let truth = [
        false,
        x < y,
        x == y,
        x <= y,
        x > y,
        lg,
        x >= y,
        ordered,
        false,
        !ordered || x < y,
        !lg,
        !ordered || x <= y,
        !ordered || x > y,
        x != y,
        !ordered || x >= y,
        true,
    ];
    let mut code = vec![0x7e0002f2, 0x7e020280, 0x7e0402ff, a, 0x7e0602ff, b];
    if vertex {
        code.insert(0, 0x7e0c0300);
    }
    if update {
        code.push(0xbe8e047e);
    }
    let n = if update { 4 } else { 8 };
    let start = part.saturating_sub(1) * 8 + n * (stripe / 24);
    for i in start..start + n {
        if i == 8 {
            continue;
        }
        let expected = truth[i as usize];
        let op = (i + if update { 16 } else { 0 }) << 17;
        if update {
            code.push(0x7e080280);
        }
        if wide {
            code.extend([
                0xd000000c | op | ((form & 3) << 8),
                0x102 | (0x103 << 9) | ((form >> 2) << 29),
            ]);
        } else if form & 1 == 0 {
            code.push(0x7c000702 | op);
        } else {
            code.extend([0x7c0006ff | op, a]);
        }
        if update {
            code.extend([0x7e080281, 0xbefe040e]);
        }
        if wide {
            code.extend([
                0xd2000000,
                (12 << 18) | if expected { 0x20101 } else { 0x20300 },
            ]);
        } else {
            code.push(if expected { 0x101 } else { 0x300 });
        }
        if update {
            code.extend([0x7d040880 | u32::from(expected), 0x00000080]);
        }
    }
    if vertex {
        code.extend([
            0x7d040c81, 0x000800f3, 0x7d040c82, 0x000a00f3, 0x7e0e02f2, 0xf80008cf, 0x07010504,
            0xbf810000,
        ]);
    } else {
        code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    }
    assert!(code.len() <= 64);
    code
}

fn image(scene: Scene, parity: bool) -> Vec<u8> {
    let triangle = scene != Scene::Clear;
    let attributes = 2 * synth::BASE as u32 + 0x4000;
    let addresses = attributes + 64;
    let status = attributes + 128;
    let pixels = attributes + 0x4000;
    let mut data = vec![0u8; (0x4000 + HEIGHT * PITCH * 4) as usize];
    let (words, remainder) = data.as_chunks_mut::<4>();
    assert!(remainder.is_empty());
    for (word, value) in words
        .iter_mut()
        .zip([0x8000_0000, 1, 0, WIDTH, HEIGHT, PITCH])
    {
        *word = value.to_le_bytes();
    }
    data[40..64].fill(0xa5);
    data[64..72].copy_from_slice(&u64::from(pixels).to_le_bytes());
    let depth = pixels + HEIGHT * PITCH * 4;
    if matches!(
        scene,
        Scene::Depth
            | Scene::DepthCompare
            | Scene::DepthReadOnly
            | Scene::DepthFetch
            | Scene::DepthFetchAlias
            | Scene::ColorFetchAlias
            | Scene::DepthIndexed
            | Scene::DepthIndexAlias
    ) {
        let start = data.len();
        data.resize(start + (HEIGHT * PITCH * 4) as usize, 0);
        let (tiles, remainder) = data[start..].as_chunks_mut::<4>();
        assert!(remainder.is_empty());
        if scene == Scene::DepthCompare {
            for (i, tile) in tiles.as_chunks_mut::<64>().0.iter_mut().enumerate() {
                let x = i as u32 % (PITCH / 8) * 8;
                let z = [0.0f32, 0.5, 1.0][(x / (WIDTH / 24) % 3) as usize];
                tile.fill(z.to_le_bytes());
            }
        } else {
            tiles.fill(0.5f32.to_le_bytes());
            let blocked = start + ((PITCH / 8 + 2) * 256 + 27 * 4) as usize;
            data[blocked..blocked + 4].fill(0);
        }
    }
    let slots = 0x4000 + data.len() as u32;
    let call = |code: &mut Vec<u8>, index: u32| {
        code.extend([0xff, 0x15]);
        code.extend((slots + 8 * index - code.len() as u32 - 4).to_le_bytes());
    };
    let mut code = Vec::new();
    if parity {
        let rip = |code: &mut Vec<u8>, op: &[u8], target: i32| {
            code.extend(op);
            code.extend((target - code.len() as i32 - 4).to_le_bytes());
        };
        data[0x3008] = 0x40;
        rip(&mut code, &[0x48, 0x8d, 5], 160);
        rip(&mut code, &[0x48, 0x89, 5], 0x7000);
        code.extend([0xbf, 4, 0, 0, 0]);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x7000);
        code.extend([0x31, 0xd2]);
        call(&mut code, 7);
        code.extend([0x64, 0x48, 0x8b, 0x0c, 0x25, 0, 0, 0, 0]);
        rip(&mut code, &[0x48, 0x8d, 0x3d], 0x7020);
        code.extend([0x31, 0xf6, 0x45, 0x31, 0xc0]);
        rip(&mut code, &[0x48, 0x8d, 0x15], 128);
        call(&mut code, 8);
        rip(&mut code, &[0x48, 0x8b, 0x3d], 0x7020);
        rip(&mut code, &[0x48, 0x8d, 0x35], 0x7028);
        call(&mut code, 9);
        rip(&mut code, &[0x8b, 0x3d], 0x7028);
        code.extend([0x83, 0xff, 37]);
        rip(&mut code, &[0x0f, 0x84], 224);
        code.extend([0xbf, 91, 0, 0, 0]);
        call(&mut code, 5);
        code.resize(128, 0xcc);
        code.extend([0x64, 0x48, 0x8b, 4, 0x25, 0, 0, 0, 0, 0x48, 0x39, 0xf8]);
        code.extend([0x74, 2, 15, 11, 0x31, 0xc0, 0xc3]);
        code.resize(160, 0xcc);
        code.extend([
            0x83, 0xff, 4, 0x74, 2, 15, 11, 0x83, 0x3e, 4, 0x74, 2, 15, 11,
        ]);
        rip(&mut code, &[0x48, 0x8d, 5], 208);
        code.extend([0x48, 0x89, 0x82, 176, 0, 0, 0, 0xc3]);
        code.resize(208, 0xcc);
        code.extend([0xb8, 37, 0, 0, 0, 0xc3]);
        code.resize(224, 0xcc);
    }
    code.extend([0x53, 0xbf, 255, 0, 0, 0, 0x31, 0xf6, 0x31, 0xd2, 0x31, 0xc9]);
    call(&mut code, 0);
    code.extend([0x89, 0xc3]);
    if scene == Scene::Attribute {
        data.copy_within(..40, 0xa0);
        data[..40].fill(0xa5);
        code.extend([0x48, 0x83, 0xec, 8, 0x68]);
        code.extend(PITCH.to_le_bytes());
        code.push(0xbf);
        code.extend(attributes.to_le_bytes());
        code.extend([
            0xbe, 0, 0, 0, 0x80, 0xba, 1, 0, 0, 0, 0x31, 0xc9, 0x41, 0xb8,
        ]);
        code.extend(WIDTH.to_le_bytes());
        code.extend([0x41, 0xb9]);
        code.extend(HEIGHT.to_le_bytes());
        call(&mut code, 5);
        code.extend([0x48, 0x83, 0xc4, 16, 0xbf]);
        code.extend(attributes.to_le_bytes());
        code.push(0xbe);
        code.extend((attributes + 0xa0).to_le_bytes());
        code.extend([0xb9, 40, 0, 0, 0, 0xf3, 0xa6, 0x74, 2, 15, 11]);
    }
    code.extend([0x89, 0xdf, 0x31, 0xf6, 0xba]);
    code.extend(addresses.to_le_bytes());
    code.extend([0xb9, 1, 0, 0, 0, 0x41, 0xb8]);
    code.extend(attributes.to_le_bytes());
    call(&mut code, 1);
    code.push(0xbf);
    code.extend(pixels.to_le_bytes());
    code.extend([
        0xb8,
        0,
        if matches!(scene, Scene::Blend | Scene::Mask) {
            255
        } else {
            0
        },
        if triangle { 0 } else { 255 },
        255,
        0xba,
    ]);
    code.extend(HEIGHT.to_le_bytes());
    let row = code.len();
    code.push(0xb9);
    code.extend(WIDTH.to_le_bytes());
    code.extend([0xf3, 0xab, 0x48, 0x81, 0xc7]);
    code.extend(((PITCH - WIDTH) * 4).to_le_bytes());
    code.extend([0xff, 0xca, 0x75]);
    code.push((row as isize - code.len() as isize - 1) as u8);
    if triangle {
        let vs = attributes + 0x100;
        let ps = attributes + 0x200;
        let mut words = |off: usize, words: &[u32]| {
            let (slots, remainder) = data[off..].as_chunks_mut::<4>();
            assert!(remainder.is_empty());
            for (slot, word) in slots.iter_mut().zip(words) {
                *slot = word.to_le_bytes();
            }
        };
        words(
            0x100,
            &[
                0x7e0202f2, 0x7e040280, 0x7d040081, 0x000802f3, 0x7d040082, 0x000a02f3, 0xf80008cf,
                0x01020504, 0xbf810000,
            ],
        );
        words(
            0x200,
            &[
                0xbf8c1f7f, 0xbf800007, 0x7e0202f2, 0x7e000000, 0xd3000000, 0, 0x7e040280,
                0xd8500000, 0, 0xf800180f, 0x01020201, 0xbf810000,
            ],
        );
        if let Scene::Integer(a, b, part) = scene {
            words(0x200, &integer(a, b, part));
        }
        if let Scene::Scalar(a) = scene {
            words(0x200, &scalar(a));
        }
        if let Scene::Logic(wide) = scene {
            words(0x200, &logic(wide));
        }
        let x = 960f32.to_bits();
        let y = 540f32.to_bits();
        let mut packets = vec![
            0xc0047600,
            0x48,
            vs >> 8,
            0,
            1,
            0,
            0xc0047600,
            8,
            ps >> 8,
            0,
            0,
            0,
            0xc0017900,
            0x242,
            4,
            0xc0066900,
            0x318,
            pixels >> 8,
            PITCH / 8 - 1,
            PITCH * HEIGHT / 64 - 1,
            0,
            0xea8,
            0,
            0xc0026900,
            0x8e,
            if scene == Scene::Mask { 1 } else { 15 },
            15,
            0xc0026900,
            0xc,
            if scene == Scene::Scissor {
                (73 << 16) | 117
            } else {
                0
            },
            if scene == Scene::Scissor {
                (719 << 16) | 1291
            } else {
                (HEIGHT << 16) | WIDTH
            },
            0xc0066900,
            0x10f,
            x,
            x,
            y,
            y,
            1f32.to_bits(),
            0,
            0xc0016900,
            0x1c3,
            4,
            0xc0016900,
            0x1c5,
            9,
            0xc0016900,
            0x202,
            0xcc0010,
            0xc0016900,
            0x204,
            1 << 19,
            0xc0016900,
            0x206,
            0x43f,
        ];
        if scene == Scene::Mask {
            words(0x200, &[0x7e0202f2, 0xf800180f, 0x01010101, 0xbf810000]);
        }
        if scene == Scene::Blend {
            packets.extend([0xc0016900, 0x1e0, 0x40000101]);
        }
        if matches!(scene, Scene::Texture | Scene::Filter) {
            let filter = scene == Scene::Filter;
            words(
                0x200,
                &[
                    0x7e0002f1, 0x7e0202f0, 0xf09c0f00, 0x00400400, 0xbf8c0170, 0xf800180f,
                    0x07060504, 0xbf810000,
                ],
            );
            words(0x800, &[0xff0000ff; 64 * 3]);
            words(0x904, &[0xff00ff00]);
            if filter {
                words(0x900, &[0xff000001]);
            }
            packets.extend([
                0xc00e7600,
                0x0a,
                0x41,
                12 << 1,
                (attributes + 0x800) >> 8,
                10 << 20,
                2 | (if filter { 1 } else { 2 } << 14),
                if filter { 0x90800f2e } else { 0x90800fac },
                63 << 13,
                0,
                0,
                0,
                if filter { 2 } else { 0 },
                0,
                if filter { 5 << 20 } else { 0 },
                0,
            ]);
        }
        if matches!(
            scene,
            Scene::Fetch | Scene::DepthFetch | Scene::DepthFetchAlias | Scene::ColorFetchAlias
        ) {
            words(
                0x100,
                &[
                    0xbe862104, 0xf80008cf, 0x04030201, 0xbf810000, 0xe00c2000, 0x80000100,
                    0xbf8c0f70, 0xbe802006,
                ],
            );
            let vertices = [1.0f32, -1., 0., 1., -1., -1., 0., 1., 1., 1., 0., 1.];
            words(0x600, &vertices.map(f32::to_bits));
            packets.extend([
                0xc0077600,
                0x4b,
                6 << 1,
                match scene {
                    Scene::DepthFetchAlias => depth + 4,
                    Scene::ColorFetchAlias => pixels + 4,
                    _ => attributes + 0x600,
                },
                16 << 16,
                3,
                0x77fac,
                vs + 16,
                0,
            ]);
        }
        if matches!(
            scene,
            Scene::Depth
                | Scene::DepthCompare
                | Scene::DepthReadOnly
                | Scene::DepthFetch
                | Scene::DepthFetchAlias
                | Scene::ColorFetchAlias
                | Scene::DepthIndexed
                | Scene::DepthIndexAlias
        ) {
            words(
                0x700,
                &[0x7e0202f2, 0x7e040280, 0xf800180f, 0x01020102, 0xbf810000],
            );
            packets.extend([
                0xc0096900,
                0x0f,
                2 << 4,
                (5 << 20) | 3,
                0,
                depth >> 8,
                0,
                depth >> 8,
                0,
                (PITCH / 8 - 1) | ((HEIGHT / 8 - 1) << 11),
                PITCH * HEIGHT / 64 - 1,
            ]);
            if scene != Scene::DepthCompare {
                packets.extend([
                    0xc0016900,
                    0x200,
                    if scene == Scene::DepthReadOnly {
                        0x12
                    } else {
                        0x16
                    },
                ]);
                if matches!(scene, Scene::DepthIndexed | Scene::DepthIndexAlias) {
                    let index = if scene == Scene::DepthIndexAlias {
                        depth - 2
                    } else {
                        attributes + 0x500
                    };
                    packets.extend([0xc0002a00, 0, 0xc0042700, 3, index, 0, 3, 0]);
                } else {
                    packets.extend([0xc0012d00, 3, 2]);
                }
                packets.extend([0xc0017600, 8, (attributes + 0x700) >> 8]);
            }
        }
        if scene == Scene::DepthCompare {
            words(0x104, &[0x7e0402f0]);
            for func in 0..8 {
                packets.extend([
                    0xc0016900,
                    0x200,
                    (func << 4) | 6,
                    0xc0026900,
                    0xc,
                    func * (WIDTH / 8),
                    (HEIGHT << 16) | ((func + 1) * (WIDTH / 8)),
                    0xc0012d00,
                    3,
                    2,
                ]);
            }
        } else if matches!(scene, Scene::CullFront | Scene::CullBack) {
            let cull = if scene == Scene::CullFront { 1 } else { 2 };
            for face in 0..2 {
                packets.extend([
                    0xc0016900,
                    0x205,
                    cull | (face << 2),
                    0xc0026900,
                    0xc,
                    face * (WIDTH / 2),
                    (HEIGHT << 16) | ((face + 1) * (WIDTH / 2)),
                    0xc0012d00,
                    3,
                    2,
                ]);
            }
        } else if matches!(
            scene,
            Scene::Compare(_)
                | Scene::Wide(_)
                | Scene::Packed(_)
                | Scene::Single(_)
                | Scene::Fields(_)
                | Scene::Unary(_)
                | Scene::Valu(_)
                | Scene::FloatCompare(..)
        ) {
            let pairs = [
                (0, 0),
                (0x8000000080000000, 7),
                (7, 0x8000000080000000),
                (0xffffffff, 1),
                (1, 0xffffffff),
            ];
            let count = match scene {
                Scene::Valu(_) | Scene::Unary(_) | Scene::Wide(_) | Scene::Packed(_) => 40,
                Scene::FloatCompare(..) | Scene::Single(_) | Scene::Fields(_) => 48,
                _ => 15,
            };
            let stripe = WIDTH / count;
            for i in 0..count {
                let offset = 0x1000 + i * 256;
                let program = match scene {
                    Scene::Compare(base) => {
                        let (a, b) = pairs[i as usize % pairs.len()];
                        predicates(base, a, b, i / 5)
                    }
                    Scene::Valu(vertex) => valu(i, vertex),
                    Scene::Unary(part) => unary(i, part),
                    Scene::Wide(part) => wide(i, part),
                    Scene::Packed(part) => packed(i, part),
                    Scene::Single(part) => single(i, part),
                    Scene::Fields(part) => fields(i, part),
                    Scene::FloatCompare(vertex, part) => float_compare(i, vertex, part),
                    _ => unreachable!(),
                };
                words(offset as usize, &program);
                packets.extend([
                    0xc0017600,
                    if matches!(scene, Scene::Valu(true) | Scene::FloatCompare(true, _)) {
                        0x48
                    } else {
                        8
                    },
                    (attributes + offset) >> 8,
                    0xc0026900,
                    0xc,
                    stripe * i,
                    (HEIGHT << 16) | (stripe * (i + 1)),
                    0xc0012d00,
                    3,
                    2,
                ]);
            }
        } else if matches!(
            scene,
            Scene::Indexed | Scene::DepthIndexed | Scene::DepthIndexAlias
        ) {
            words(0x108, &[0x7d040084]);
            words(0x110, &[0x7d040085]);
            words(0x500, &[0x00040000, 0xdead0005]);
            packets.extend([0xc0002a00, 0, 0xc0042700, 3, attributes + 0x500, 0, 3, 0]);
        } else {
            packets.extend([0xc0012d00, 3, 2]);
        }
        words(0x300, &packets);
        words(0xe0, &[attributes + 0x300, 0, packets.len() as u32 * 4]);
        code.extend([0xbf, 1, 0, 0, 0, 0xbe]);
        code.extend((attributes + 0xe0).to_le_bytes());
        code.push(0xba);
        code.extend((attributes + 0xe8).to_le_bytes());
        code.extend([0x31, 0xc9, 0x45, 0x31, 0xc0]);
        call(
            &mut code,
            if parity {
                10
            } else if scene == Scene::Attribute {
                8
            } else {
                7
            },
        );
    }
    if scene == Scene::SubmitDone {
        call(&mut code, 8);
        code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
    }
    code.extend([0x89, 0xdf, 0x31, 0xf6, 0xba, 1, 0, 0, 0, 0xb9, 42, 0, 0, 0]);
    call(&mut code, 2);
    let poll = code.len();
    code.extend([0x89, 0xdf, 0xbe]);
    code.extend(status.to_le_bytes());
    call(&mut code, 3);
    code.extend([0x83, 0x3c, 0x25]);
    code.extend((status + 24).to_le_bytes());
    code.extend([42, 0x75]);
    code.push((poll as isize - code.len() as isize - 1) as u8);
    code.push(0xbf);
    code.extend(3_000_000u32.to_le_bytes());
    call(&mut code, if scene == Scene::Attribute { 7 } else { 6 });
    code.extend([0x89, 0xdf]);
    call(&mut code, 4);
    code.extend([0x89, 0xc7]);
    call(&mut code, if scene == Scene::Attribute { 6 } else { 5 });
    code.extend([0x5b, 0xc3]);
    let library = |name: &str, id, funcs: &[&str]| ImportSpec {
        library: name.into(),
        library_id: id,
        module: name.into(),
        module_id: id,
        funcs: funcs.iter().map(|s| (*s).into()).collect(),
    };
    synth::build_split(
        &Spec {
            code,
            imports: {
                let mut libs = vec![
                    library(
                        "libSceVideoOut",
                        1,
                        &[
                            "sceVideoOutOpen",
                            "sceVideoOutRegisterBuffers",
                            "sceVideoOutSubmitFlip",
                            "sceVideoOutGetFlipStatus",
                            "sceVideoOutClose",
                        ],
                    ),
                    library("libkernel", 2, &["_exit", "sceKernelUsleep"]),
                ];
                if triangle {
                    libs.push(library(
                        "libSceGnmDriver",
                        3,
                        &["sceGnmSubmitCommandBuffers"],
                    ));
                }
                if scene == Scene::Attribute {
                    libs[0].funcs.push("sceVideoOutSetBufferAttribute".into());
                }
                if parity {
                    for name in ["sigaction", "scePthreadCreate", "scePthreadJoin"] {
                        libs[1].funcs.push(name.into());
                    }
                }
                if scene == Scene::SubmitDone {
                    libs[2].funcs.push("sceGnmSubmitDone".into());
                }
                libs
            },
            ..Spec::default()
        },
        &data,
    )
}

#[test]
fn ps4_linear_clear() {
    show(Scene::Clear);
}

#[test]
fn ps4_gnm_attribute() {
    show(Scene::Attribute);
}

#[test]
fn ps4_gnm_triangle() {
    show(Scene::Triangle);
}

#[test]
fn ps4_gnm_float_compare() {
    for part in 0..3 {
        show(Scene::FloatCompare(false, part));
        show(Scene::FloatCompare(true, part));
    }
}

/// AMD Sea Islands tables 5.5 and 13-3. Every stripe verifies three
/// results, the adjacent SGPR and the updated or preserved SCC.
fn unary(stripe: u32, part: u32) -> Vec<u32> {
    let form = stripe % 4 + 4 * part;
    let mut code = vec![0xbe8403f2];
    for slot in 0..3 {
        let n = stripe / 4 * 3 + slot;
        let op = if n < 28 { n + 3 } else { n + 16 };
        let pair = op <= 24 && op.is_multiple_of(2) || op == 45;
        let wide = matches!(op, 4 | 6 | 8 | 10 | 12 | 28 | 30 | 45);
        let cond = form.is_multiple_of(2);
        let (src, bits): (u32, u64) = match form {
            0 => (0, 0x8040011100000020),
            1 => (0, 0x0000000100000000),
            2 => (
                255,
                if op == 24 {
                    0xffffffffbf810000
                } else {
                    0xbf810000
                },
            ),
            3 => (193, u64::MAX),
            4 => (128, 0),
            5 => (191, 63),
            6 => (
                242,
                if pair {
                    1f64.to_bits()
                } else {
                    1f32.to_bits().into()
                },
            ),
            _ => (0, 0xfffffffeffffffff),
        };
        let overlap = matches!(op, 10 | 45) && src == 0 && form != 1;
        let old = if overlap { bits } else { 0xa5a5a5a55a5a5a5au64 };
        let mask = if pair { u64::MAX } else { u32::MAX.into() };
        let a = bits & mask;
        let width = mask.count_ones();
        let at = |value: u64| {
            if value == 0 {
                u64::from(u32::MAX)
            } else {
                value.trailing_zeros().into()
            }
        };
        let rev = |value: u64| value.reverse_bits() >> (64 - width);
        let quad = |i| u64::from((a >> (4 * i)) & 15u64 != 0u64);
        let expected = match op {
            3 | 4 => a,
            5 | 6 => {
                if cond {
                    a
                } else {
                    old
                }
            }
            7 | 8 => !a & mask,
            9 | 10 => (0..width / 4).map(|i| (15 * quad(i)) << (4 * i)).sum(),
            11 | 12 => rev(a),
            13 | 14 => (width - a.count_ones()).into(),
            15 | 16 => a.count_ones().into(),
            17 | 18 => at(!a & mask),
            19 | 20 => at(a),
            21 | 22 => at(rev(a)),
            23 | 24 => at(rev(if a >> (width - 1) == 0 { a } else { !a & mask })),
            25 => a as i8 as u64,
            26 => a as i16 as u64,
            27 | 28 => old & !(1 << (a & if wide { 63 } else { 31 })),
            29 | 30 => old | (1 << (a & if wide { 63 } else { 31 })),
            44 | 45 => (0..width / 4).map(|i| quad(i) << i).sum(),
            _ => unreachable!(),
        };
        let flag = if matches!(op, 7..=10 | 13..=16 | 44 | 45) {
            expected != 0
        } else {
            cond
        };
        code.extend([
            0xbe8003ff,
            bits as u32,
            0xbe8103ff,
            (bits >> 32) as u32,
            0xbe8203ff,
            old as u32,
            0xbe8303ff,
            (old >> 32) as u32,
            if cond { 0xbf008080 } else { 0xbf008180 },
            0xbe820000 | (op << 8) | if overlap { 2 } else { src },
        ]);
        if src == 255 {
            code.push(bits as u32);
        }
        code.extend([
            if flag { 0x85048004 } else { 0x85040480 },
            0xbf00ff02,
            expected as u32,
            0x85048004,
            0xbf00ff03,
            ((if wide { expected } else { old }) >> 32) as u32,
            0x85048004,
        ]);
    }
    code.extend([0x7e000204, 0x7e020280, 0xf800180f, 0x00010100, 0xbf810000]);
    assert!(code.len() <= 64);
    code
}

/// Sea Islands ch. 13. Four triples of logic ops, shifts and mask,
/// bit comparisons, scalar immediates, and short/long vector encodings.
fn wide(stripe: u32, part: u32) -> Vec<u32> {
    let group = stripe / 5;
    let form = stripe % 5 + 5 * part;
    let (lhs, rhs, sa, sb): (u64, u64, u32, u32) = match form {
        0 => (0xabcdef018080ffff, 0x111111110000001f, 0, 2),
        1 => (0x80000000, 0x123400000020, 255, 2),
        2 => (0x80000000ffffffff, 0xbf81003f, 0, 255),
        3 => (0xbf810000, 0xbf810000, 255, 255),
        4 => (u64::MAX, 63, 193, 191),
        5 => (0, 0, 128, 128),
        6 => (32, 32, 160, 160),
        7 => (1f64.to_bits(), 1f64.to_bits(), 242, 242),
        8 => (1, 1, 253, 253),
        _ => (0x100000000, 0xaaaaaaaa00000041, 0, 2),
    };
    let cond = form.is_multiple_of(2);
    let mut code = vec![
        0xbe8003ff,
        lhs as u32,
        0xbe8103ff,
        (lhs >> 32) as u32,
        0xbe8203ff,
        rhs as u32,
        0xbe8303ff,
        (rhs >> 32) as u32,
        0xbe8603f2,
    ];
    let init = if cond { 0xbf008080 } else { 0xbf008180 };
    let short = |v: u64, src| if src == 242 { 1f32.to_bits() } else { v as u32 };
    let x = short(lhs, sa);
    let y = short(rhs, sb);
    if group < 5 {
        let add = x.overflowing_add(y as i16 as u32).0;
        let cases = [
            (11, if cond { lhs } else { rhs }),
            (15, lhs & rhs),
            (17, lhs | rhs),
            (19, lhs ^ rhs),
            (21, lhs & !rhs),
            (23, lhs | !rhs),
            (25, !(lhs & rhs)),
            (27, !(lhs | rhs)),
            (29, !(lhs ^ rhs)),
            (31, lhs.wrapping_shl(y)),
            (33, lhs.wrapping_shr(y)),
            (
                35,
                ((if sa == 255 {
                    x as i32 as i64
                } else {
                    lhs as i64
                })
                .wrapping_shr(y)) as u64,
            ),
            (37, (1u64.wrapping_shl(x) - 1).wrapping_shl(y)),
        ];
        for &(op, value) in &cases[(3 * group) as usize..(3 * group + 3).min(13) as usize] {
            code.extend([init, 0x80040000 | (op << 23) | (sb << 8) | sa]);
            if sa == 255 || sb == 255 {
                code.push(if sa == 255 { x } else { y });
            }
            let flag = if op == 11 || op == 37 {
                cond
            } else {
                value != 0
            };
            code.extend([
                if flag { 0x85068006 } else { 0x85060680 },
                0xbf00ff04,
                value as u32,
                0x85068006,
                0xbf00ff05,
                (value >> 32) as u32,
                0x85068006,
            ]);
        }
        if group == 4 {
            let k = y as i16 as u32;
            for (op, value, flag) in [
                (0, k, cond),
                (2, if cond { k } else { x }, cond),
                (15, add, (x as i32).overflowing_add(k as i32).1),
            ] {
                code.extend([
                    0xbe8403ff,
                    x,
                    init,
                    0xb0040000 | (op << 23) | (y & 65535),
                    if flag { 0x85068006 } else { 0x85060680 },
                    0xbf00ff04,
                    value,
                    0x85068006,
                ]);
            }
        }
    } else if group == 5 {
        for op in 12..16 {
            let bit = if op < 14 {
                x.wrapping_shr(y) & 1
            } else {
                lhs.wrapping_shr(y) as u32 & 1
            };
            code.extend([init, 0xbf000000 | (op << 16) | (sb << 8) | sa]);
            if sa == 255 || sb == 255 {
                code.push(if sa == 255 { x } else { y });
            }
            code.push(if bit == op & 1 {
                0x85068006
            } else {
                0x85060680
            });
        }
        code.extend([init, 0xbe843400 | sa]);
        if sa == 255 {
            code.push(x);
        }
        code.extend([
            if x != 0 { 0x85068006 } else { 0x85060680 },
            0xbf00ff04,
            (x as i32).unsigned_abs(),
            0x85068006,
        ]);
    } else {
        code.extend([0x7e000206, 0x7e020280, 0x7e0402ff, x, 0x7e0602ff, y, init]);
        let opposite = if x >> 31 == 0 { x } else { !x };
        for (op, bits) in [
            (0x1b9, x.leading_zeros()),
            (0x1ba, x.trailing_zeros()),
            (0x1bb, opposite.leading_zeros()),
            (
                0x109,
                ((x << 8) as i32 >> 8).wrapping_mul((y << 8) as i32 >> 8) as u32,
            ),
            (0x10b, (x & 0xffffff).wrapping_mul(y & 0xffffff)),
        ] {
            let unary = op >= 0x180;
            let src = if form == 0 || (group == 7 && sa == 255) || sa == 253 {
                0x102
            } else {
                sa
            };
            if group == 7 {
                code.extend([
                    0xd0000004 | (op << 17),
                    src | if unary { 0 } else { 0x103 << 9 },
                ]);
            } else {
                code.push(if unary {
                    0x7e080000 | ((op - 0x180) << 9) | src
                } else {
                    ((op - 0x100) << 25) | 0x80600 | src
                });
                if src == 255 {
                    code.push(x);
                }
            }
            code.extend([
                0x7d0408ff,
                if unary && bits == 32 { u32::MAX } else { bits },
                0x00000080,
            ]);
        }
        code.extend([0xf800180f, 0x00010100, 0xbf810000]);
        return code;
    }
    code.extend([0x7e000206, 0x7e020280, 0xf800180f, 0x00010100, 0xbf810000]);
    assert!(code.len() <= 64);
    code
}

/// Sea Islands ch. 13: SOP2 packs offset and width into S1. A field
/// ending beyond the MSB extends from the last bit available. Each
/// comparison preserves red only if both the result and SCC agree.
fn fields(i: u32, part: u32) -> Vec<u32> {
    let x = [0x81ab4567fedcba98u64, 0x7fed000000000000, 0][i as usize / 16];
    let [lo, hi] = [x as u32, (x >> 32) as u32];
    let offset = [
        0, 1, 7, 31, 32, 33, 60, 63, 64, 65, 127, 128, 18, 27, 44, 255,
    ][i as usize % 16];
    let mut code = vec![0xbe8003ff, lo, 0xbe8103ff, hi, 0xbe8603f2];
    if part == 0 {
        code.extend([
            0x7e000206, 0x7e020280, 0x7e040200, 0x7e060201, 0x7e0802ff, offset,
        ]);
        for (op, result) in [
            (0x161, x.wrapping_shl(offset)),
            (0x162, x.wrapping_shr(offset)),
            (0x163, (x as i64).wrapping_shr(offset) as u64),
        ] {
            let src = if i.is_multiple_of(2) { 0x102 } else { 0 };
            code.extend([
                0xd0000005 | (op << 17),
                src | (0x104 << 9),
                0x7d040aff,
                result as u32,
                0x00000080,
                0x7d040cff,
                (result >> 32) as u32,
                0x00000080,
            ]);
        }
    } else {
        let width = [0, 1, 7, 31, 32, 33, 63, 64, 65, 127][part as usize - 1];
        let control = 0xff800000 | (width << 16) | 0xff00 | offset;
        code.extend([0xbe8203ff, control]);
        for op in 39..=42 {
            let wide = op >= 41;
            let bits = if wide { 64 } else { 32 };
            let pos = offset % bits;
            let size = width.min(bits - pos);
            let result = if size == 0 {
                0
            } else {
                let aligned = (x >> pos) << (64 - size);
                if op & 1 == 0 {
                    ((aligned as i64) >> (64 - size)) as u64
                } else {
                    aligned >> (64 - size)
                }
            };
            let literal = i & 1 != 0;
            code.push(0x80040000 | (op << 23) | if literal { 0xff00 } else { 0x0200 });
            if literal {
                code.push(control);
            }
            code.extend([
                if result != 0 { 0x85068006 } else { 0x85060680 },
                0xbf00ff04,
                result as u32,
                0x85068006,
            ]);
            if wide {
                code.extend([0xbf00ff05, (result >> 32) as u32, 0x85068006]);
            }
        }
        code.extend([0x7e000206, 0x7e020280]);
    }
    code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    assert!(code.len() <= 64);
    code
}

#[test]
fn ps4_gnm_fields() {
    for part in 0..=10 {
        show(Scene::Fields(part));
    }
}

/// Sea Islands §§6.2, 12 and 13. Use the CLAMP field definition from
/// the VOP3a table (scale, then saturate). Every long binary modifier
/// combination gets a stripe, followed by all unary and short forms.
/// FRACT uses x-floor(x): RN cancellation gives +0 even at -0;
/// negative denorms flush to -0. Other finite differences are positive.
/// For NaN arithmetic only the class, not a payload, is specified here.
fn indexed_scalar(stripe: u32) -> Vec<u32> {
    let opcode = 0x2e + stripe / 12;
    let i = stripe % 6;
    let second = u32::from(stripe % 12 >= 6);
    let high = second & opcode;
    let odd = second - high;
    let offset = 2 * i + odd;
    let mut code = vec![0x80028080 | offset, 0xbefc0302];
    for reg in 0..8 {
        code.push(0xbe80038a + (reg << 16) + reg);
    }
    code.push(0xbe800002 | (opcode << 8));
    let (dst, expected) = if opcode < 0x30 {
        (
            0,
            if odd == 0 {
                [12, 14, 16, 10, 10, 10]
            } else {
                [13, 15, 17, 10, 10, 10]
            },
        )
    } else {
        (offset % 8, [12, 12, 12, 12, 10 + odd, 12 + odd])
    };
    code.extend([
        0x7e040200 | (dst + high),
        0x7d040480 | (expected[i as usize] + high),
        0x7e0002f2,
        0x7e020280,
        0x00000080,
        0xf800180f,
        0x00010100,
        0xbf810000,
    ]);
    code
}

#[test]
fn ps4_gnm_relative_scalar() {
    show(Scene::Single(20));
}

fn indexed_move(stripe: u32) -> Vec<u32> {
    let k = stripe % 8;
    let op = 0x42 + stripe / 8 % 3;
    let mut code = vec![
        0x7e00028a,
        0x7e02028b,
        0x7e04028c,
        0x7e06028d,
        0x80028080 | k,
        0xbefc0302,
    ];
    if stripe < 24 {
        code.push(0x7e000101 | (op << 9));
    } else {
        code.extend([0xd0000000 | ((op + 0x180) << 17), 0x101]);
    }
    let dst = if op == 0x43 { 0 } else { k % 4 };
    let answer = match op {
        0x42 => [11, 11, 11, 11, 10, 11, 12, 13],
        0x43 => [11, 12, 13, 10, 10, 10, 10, 10],
        _ => [11, 12, 13, 10, 10, 11, 12, 13],
    }[k as usize];
    code.extend([
        0x7d040080 | (dst << 9) | answer,
        0x7e0002f2,
        0x7e020280,
        0x00000080,
        0xf800180f,
        0x00010100,
        0xbf810000,
    ]);
    code
}

#[test]
fn ps4_gnm_relative_vector() {
    show(Scene::Single(19));
}

fn single(stripe: u32, part: u32) -> Vec<u32> {
    if part == 20 {
        return indexed_scalar(stripe);
    }
    if part == 19 {
        return indexed_move(stripe);
    }
    if matches!(part, 7 | 8) {
        let (x, result) = [
            (0x3f800000, 0x00000000),
            (0x80800000, 0x3f7fffff),
            (0x00000000, 0x00000000),
            (0x80000000, 0x00000000),
            (0xbf800000, 0x00000000),
            (0x00800000, 0x00800000),
            (0xbf400000, 0x3e800000),
            (0x3f400000, 0x3f400000),
            (0x80800001, 0x3f7fffff),
            (0x81000000, 0x3f7fffff),
            (0xb2ffffff, 0x3f7fffff),
            (0xb3000000, 0x3f7fffff),
            (0xb3000001, 0x3f7fffff),
            (0xb3800000, 0x3f7fffff),
            (0x807fffff, 0x00000000),
        ][stripe as usize % 15];
        let mut code = check_single_bits(0, 0x1a0, x, 0, result);
        if part == 7 {
            code[6] = 0x7e0a4102;
            code.remove(7);
        }
        return code;
    }
    if matches!(part, 9..=11) {
        let index = ((part - 9) * 48 + stripe) % 128;
        let (op, x, y) = [
            (0x103, 0x80800000, 0x00000000),
            (0x103, 0x00800000, 0x00000000),
            (0x104, 0x80800000, 0x00000000),
            (0x104, 0x00800000, 0x00000000),
            (0x105, 0x00000000, 0x80800000),
            (0x105, 0x00000000, 0x00800000),
            (0x108, 0x80800000, 0x3f800000),
            (0x108, 0x00800000, 0x3f800000),
            (0x10d, 0x80800000, 0x3f800000),
            (0x10d, 0x00800000, 0x3f800000),
            (0x10e, 0x80800000, 0xbf800000),
            (0x10e, 0x00800000, 0xbf800000),
            (0x10f, 0x80800000, 0x3f800000),
            (0x10f, 0x00800000, 0x3f800000),
            (0x110, 0x80800000, 0xbf800000),
            (0x110, 0x00800000, 0xbf800000),
        ][index as usize / 8];
        let bits = if index & 8 == 0 {
            [0x80800000, 0x81000000, 0x81800000, 0x80000000, 0, 0, 0, 0]
        } else {
            [
                0x00800000, 0x01000000, 0x01800000, 0, 0x00800000, 0x01000000, 0x01800000, 0,
            ]
        };
        return check_single_bits(index, op, x, y, bits[index as usize & 7]);
    }
    if matches!(part, 12 | 13) && stripe >= 32 {
        let index = (part - 12) * 16 + stripe - 32;
        let (x, y, z, results) = [
            (
                0x3f800000,
                0x3e800000,
                0x3f000000,
                [0x00000000, 0xbf000000, 0xbe800000, 0x40000000],
            ),
            (
                0x7fc01234,
                0x3f800000,
                0x3f000000,
                [0x00000000, 0xbf000000, 0xbf800000, 0x7fc01234],
            ),
            (
                0x3f800000,
                0xffc01234,
                0x3f000000,
                [0x00000000, 0xbf000000, 0x7fc01234, 0x40000000],
            ),
            (
                0x3f800000,
                0x3f000000,
                0x7fc01234,
                [0x00000000, 0xffc01234, 0xbf000000, 0x40000000],
            ),
            (
                0x7f800000,
                0xff800000,
                0x3f800000,
                [0x40400000, 0x7f800000, 0xbf800000, 0xff800000],
            ),
            (
                0x3f800000,
                0x7f800000,
                0xff800000,
                [0x40a00000, 0xbf800000, 0xff800000, 0xff800000],
            ),
            (
                0xff800000,
                0x7f800000,
                0x7f800000,
                [0x40800000, 0xff800000, 0xff800000, 0x7f800000],
            ),
            (
                0x7fc01234,
                0xffc02345,
                0x7fc03456,
                [0x00000000, 0xffc03456, 0x7fc02345, 0x7fc01234],
            ),
        ][index as usize % 8];
        let op = index / 8;
        return check_triple(0, 0x144 + op, x, y, z, results[op as usize]);
    }
    if part == 12 {
        let (op, x, y, z, mode, result) = [
            (0x144, 0x3f800000, 0x3e800000, 0x3f000000, 0, 0x00000000),
            (0x144, 0xbf800000, 0x00000000, 0x80000000, 0, 0x3f800000),
            (0x144, 0x80000000, 0x3f800000, 0x00000000, 0, 0x40000000),
            (0x144, 0x00000000, 0xbf800000, 0x00000000, 0, 0x40400000),
            (0x144, 0x00000000, 0x80000000, 0x3f800000, 0, 0x40800000),
            (0x144, 0x00000000, 0x00000000, 0xbf800000, 0, 0x40a00000),
            (0x144, 0x3f800000, 0xbf800000, 0x00000000, 0, 0x40400000),
            (0x144, 0x3f800000, 0xbf800000, 0x3f800000, 0, 0x40800000),
            (0x145, 0x3f800000, 0x3e800000, 0x3f000000, 0, 0xbf000000),
            (0x145, 0xbf800000, 0x00000000, 0x80000000, 0, 0x80000000),
            (0x145, 0x80000000, 0x3f800000, 0x00000000, 0, 0x80000000),
            (0x145, 0x00000000, 0xbf800000, 0x00000000, 0, 0x00000000),
            (0x145, 0x00000000, 0x80000000, 0x3f800000, 0, 0x00000000),
            (0x145, 0x00000000, 0x00000000, 0xbf800000, 0, 0x80000000),
            (0x145, 0x3f800000, 0xbf800000, 0x00000000, 0, 0x3f800000),
            (0x145, 0x3f800000, 0xbf800000, 0x3f800000, 0, 0x3f800000),
            (0x146, 0x3f800000, 0x3e800000, 0x3f000000, 0, 0xbe800000),
            (0x146, 0xbf800000, 0x00000000, 0x80000000, 0, 0x80000000),
            (0x146, 0x80000000, 0x3f800000, 0x00000000, 0, 0x00000000),
            (0x146, 0x00000000, 0xbf800000, 0x00000000, 0, 0x80000000),
            (0x146, 0x00000000, 0x80000000, 0x3f800000, 0, 0x00000000),
            (0x146, 0x00000000, 0x00000000, 0xbf800000, 0, 0x80000000),
            (0x146, 0x3f800000, 0xbf800000, 0x00000000, 0, 0x80000000),
            (0x146, 0x3f800000, 0xbf800000, 0x3f800000, 0, 0x3f800000),
            (0x147, 0x3f800000, 0x3e800000, 0x3f000000, 0, 0x40000000),
            (0x147, 0xbf800000, 0x00000000, 0x80000000, 0, 0xc0000000),
            (0x147, 0x80000000, 0x3f800000, 0x00000000, 0, 0x40000000),
            (0x147, 0x00000000, 0xbf800000, 0x00000000, 0, 0xc0000000),
            (0x147, 0x00000000, 0x80000000, 0x3f800000, 0, 0x40000000),
            (0x147, 0x00000000, 0x00000000, 0xbf800000, 0, 0xc0000000),
            (0x147, 0x3f800000, 0xbf800000, 0x00000000, 0, 0xc0000000),
            (0x147, 0x3f800000, 0xbf800000, 0x3f800000, 0, 0x40000000),
        ][stripe as usize % 32];
        return check_triple(mode, op, x, y, z, result);
    }
    if part == 13 {
        let index = stripe % 28;
        let (op, x, y, z) = [
            (0x144, 0x3f800000, 0, 0),
            (0x145, 0, 0, 0xbf800000),
            (0x146, 0, 0, 0xbf800000),
            (0x147, 0, 0, 0x80000000),
        ][index as usize / 7];
        return check_triple(index % 7 + 1, op, x, y, z, 0);
    }
    if matches!(part, 14..=18) {
        let index = ((part - 14) * 48 + stripe) % 206;
        if index < 8 {
            let (x, y, z, mode, answer) = [
                (0x3f800000, 0x40000000, 0x3f800000, 0, 0x40000000),
                (0x3f800000, 0x40000000, 0x00000000, 0, 0xff7fffff),
                (0x3f800000, 0x40000000, 0x80000000, 0, 0xff7fffff),
                (0x3f800000, 0x40000000, 0xbf800000, 0, 0xff7fffff),
                (0xbf800000, 0x40000000, 0x3f800000, 0, 0xc0000000),
                (0x80000000, 0x40000000, 0x3f800000, 0, 0x00000000),
                (0x80000000, 0x40000000, 0x3f800000, 1, 0x00000000),
                (0x80000000, 0x40000000, 0x3f800000, 3, 0x00000000),
            ][index as usize];
            return check_triple(mode, 0x150, x, y, z, answer);
        }
        let i = (index - 8) as usize;
        if i >= 192 || i.is_multiple_of(8) {
            return check_triple(0, 0x150, 0x3f800000, 0x40000000, 0x3f800000, 0x40000000);
        }
        let case = i % 24 - (i % 24 / 8) - 1;
        let (x, y, z) = [
            (0x3f000000, 0xff7fffff, 0x3f800000),
            (0x3f000000, 0xff800000, 0x3f800000),
            (0x3f000000, 0x7fc12345, 0x3f800000),
            (0x3f000000, 0x7f812345, 0x3f800000),
            (0x3f000000, 0xff7ffffe, 0x3f800000),
            (0x3f800000, 0x40000000, 0x7fc12345),
            (0x3f800000, 0x40000000, 0xffc12345),
            (0x3f800000, 0x40000000, 0x7f812345),
            (0x3f800000, 0x40000000, 0xff812345),
            (0x3f800000, 0x40000000, 0x7f800000),
            (0x3f800000, 0x40000000, 0xff800000),
            (0x3f800000, 0x40000000, 0x00800000),
            (0x3f800000, 0x40000000, 0x80800000),
            (0x7f7fffff, 0x40000000, 0x3f800000),
            (0xff7fffff, 0x40000000, 0x3f800000),
            (0x00000000, 0x7f800000, 0x3f800000),
            (0x00000000, 0xff800000, 0x3f800000),
            (0x7f800000, 0x00000000, 0x3f800000),
            (0xff800000, 0x00000000, 0x3f800000),
            (0x3f800000, 0x7f800000, 0x3f800000),
            (0x7fc12345, 0x00000000, 0x3f800000),
        ][case];
        let answers = [
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xfefffffe, 0xff7ffffe, 0xff800000, 0xfe7ffffe, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x40000000, 0x40800000, 0x41000000, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
                0x3f800000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x40000000, 0x40800000, 0x41000000, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
                0x3f800000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x7f800000, 0x7f800000, 0x7f800000, 0x7f800000, 0x3f800000, 0x3f800000, 0x3f800000,
                0x3f800000,
            ],
            [
                0xff800000, 0xff800000, 0xff800000, 0xff800000, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0xff7fffff, 0xff800000, 0xff800000, 0xfeffffff, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
            [
                0x7f800000, 0x7f800000, 0x7f800000, 0x7f800000, 0x3f800000, 0x3f800000, 0x3f800000,
                0x3f800000,
            ],
            [
                0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
                0x00000000,
            ],
        ];
        let mode = i / 24;
        return check_triple(mode as u32, 0x150, x, y, z, answers[case][mode]);
    }
    if part >= 5 {
        let index = (part - 5) * 48 + stripe;
        let (op, x, y) = [
            (0x103, 0x80000000, 0x80000000),
            (0x104, 0x80000000, 0x00000000),
            (0x105, 0x00000000, 0x80000000),
            (0x108, 0x80000000, 0x3f800000),
            (0x10d, 0x80000000, 0x3f800000),
            (0x10e, 0x80000000, 0xbf800000),
            (0x10f, 0x80000000, 0x3f800000),
            (0x110, 0x80000000, 0xbf800000),
            (0x1a1, 0x80000000, 0x00000000),
            (0x1a2, 0x80000000, 0x00000000),
            (0x1a3, 0x80000000, 0x00000000),
            (0x1a4, 0x80000000, 0x00000000),
        ][index as usize / 8];
        let expected = if index & 7 == 0 { 0x80000000 } else { 0 };
        return check_single_bits(index, op, x, y, expected);
    }
    if part == 4 {
        return signed_zero(stripe);
    }
    let i = part * 48 + stripe;
    let (a, b) = match i {
        128 => (-f32::MIN_POSITIVE, 1.),
        131 => (f32::MIN_POSITIVE, 1.),
        132 => (-0., 1.),
        133 => (f32::from_bits(0x80000001), 1.),
        0..=127 | 129 | 130 | 134..=159 => (-0.625f32, -1.875f32),
        171 => (-f32::MIN_POSITIVE, 1.),
        173 => (f32::from_bits(0x80000001), 1.),
        174 => (f32::NAN, -0.25),
        190 => (0.25, f32::NAN),
        _ => [
            (0., -0.),
            (-0., 0.),
            (-2.5, 0.25),
            (2.5, -0.25),
            (-3.5, 1.5),
            (3.5, -1.5),
            (1., 1.),
            (0.125, -0.25),
            (f32::MIN_POSITIVE, 0.5),
            (f32::from_bits(1), 1.),
            (-1.75, 0.75),
            (16_777_216., 1.),
            (0.75, 1.5),
            (-0.125, 0.5),
            (f32::from_bits(0x01000003), 2.),
            (f32::from_bits(0x81000003), -1.),
        ][i as usize % 16],
    };
    let mut code = vec![
        0x7e0002f2,
        0x7e020280,
        0x7e0402ff,
        a.to_bits(),
        0x7e0602ff,
        b.to_bits(),
    ];
    let flush = |x: f32| {
        if x.is_subnormal() {
            0f32.copysign(x)
        } else {
            x
        }
    };
    let binary = [0x103, 0x104, 0x105, 0x108, 0x10d, 0x10e, 0x10f, 0x110];
    let unary = [0x185, 0x186, 0x1a0, 0x1a1, 0x1a2, 0x1a3, 0x1a4];
    let ops: &[u32] = match i {
        0..=127 => &binary,
        128..=159 => &unary,
        174 | 190 => &binary,
        _ if i.is_multiple_of(2) => &binary,
        _ => &unary,
    };
    for &op in ops {
        let single = op >= 0x180;
        let integer = matches!(op, 0x185 | 0x186);
        let scale = if i < 160 { i % 8 } else { 0 };
        let abs = if integer || i >= 160 {
            0
        } else if single {
            (i >> 3) & 1
        } else {
            (i >> 3) & 3
        };
        let neg = if integer || i >= 160 {
            0
        } else if single {
            (i >> 4) & 1
        } else {
            (i >> 5) & 3
        };
        let modify = |x: f32, bit| {
            let x = flush(x);
            let x = if abs & bit != 0 { x.abs() } else { x };
            if neg & bit != 0 { -x } else { x }
        };
        let x = modify(a, 1);
        let y = modify(b, 2);
        let value = match op {
            0x103 => x + y,
            0x104 => x - y,
            0x105 => y - x,
            0x108 => x * y,
            0x10f | 0x110 if y.is_nan() => x,
            0x10d | 0x10f => {
                if x < y {
                    x
                } else {
                    y
                }
            }
            0x10e | 0x110 => {
                if x >= y {
                    x
                } else {
                    y
                }
            }
            0x185 => a.to_bits() as i32 as f32,
            0x186 => a.to_bits() as f32,
            0x1a0 if x - x.floor() == 1. => f32::from_bits(0x3f7fffff),
            0x1a0 => x - x.floor(),
            0x1a1 => x.trunc(),
            0x1a2 => x.ceil(),
            0x1a3 => x.round_ties_even(),
            0x1a4 => x.floor(),
            _ => unreachable!(),
        };
        let base = flush(value);
        let expected = if scale & 3 != 0 && base == 0. {
            0.
        } else {
            flush(base * [1., 2., 4., 0.5][scale as usize % 4])
        };
        let expected = if scale >= 4 {
            if expected <= 0. { 0. } else { expected.min(1.) }
        } else {
            expected
        };
        if i < 160 {
            code.extend([
                0xd0000005 | (op << 17) | (abs << 8) | ((scale >> 2) << 11),
                0x102 | if single { 0 } else { 0x103 << 9 } | ((scale & 3) << 27) | (neg << 29),
            ]);
        } else {
            let prefix = if single {
                0x7e0a0000 | ((op - 0x180) << 9)
            } else {
                ((op - 0x100) << 25) | 0xa0600
            };
            if i < 176 {
                code.push(prefix | 0x102);
            } else {
                code.extend([prefix | 255, a.to_bits()]);
            }
        }
        if expected.is_nan() && op <= 0x108 {
            code.extend([0x360a0aff, 0x7fffffff, 0x7d820aff, 0x7f800000, 0x00000080]);
        } else {
            code.extend([0x7d040aff, expected.to_bits(), 0x00000080]);
        }
    }
    code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    assert!(code.len() <= 64);
    code
}

/// gfx1036 wave64, denormals flushed. Rows are OMOD 0 through 3,
/// then repeated with CLAMP. These are not console measurements.
fn signed_zero(stripe: u32) -> Vec<u32> {
    let negative = 0x80000000;
    let min = 0x80800000;
    let (op, x, y, expected) = match stripe / 8 {
        0 => (0x1a1, 0xbf200000, 0, [negative, 0, 0, 0]),
        1 => (0x108, negative, 0x3f800000, [negative, 0, 0, 0]),
        2 => (0x108, min, 0x3f000000, [negative, 0, 0, 0]),
        3 => (
            0x108,
            min,
            0x3f800000,
            [min, 0x81000000, 0x81800000, negative],
        ),
        4 => (0x103, negative, negative, [negative, 0, 0, 0]),
        _ => (0x104, negative, 0, [negative, 0, 0, 0]),
    };
    let result = if stripe & 4 != 0 {
        0
    } else {
        expected[stripe as usize & 3]
    };
    check_single_bits(stripe, op, x, y, result)
}

fn check_triple(mode: u32, op: u32, x: u32, y: u32, z: u32, result: u32) -> Vec<u32> {
    let mut code = check_single_bits(mode, op, x, y, result);
    code[7] |= 0x104 << 18;
    code.splice(6..6, [0x7e0802ff, z]);
    code
}

fn check_single_bits(stripe: u32, op: u32, x: u32, y: u32, result: u32) -> Vec<u32> {
    vec![
        0x7e0002f2,
        0x7e020280,
        0x7e0402ff,
        x,
        0x7e0602ff,
        y,
        0xd0000005 | (op << 17) | ((stripe & 4) << 9),
        0x102 | if op >= 0x1a0 { 0 } else { 0x103 << 9 } | ((stripe & 3) << 27),
        0x7d040aff,
        result,
        0x00000080,
        0xf800180f,
        0x00010100,
        0xbf810000,
    ]
}

#[test]
fn ps4_gnm_console_fract_short() {
    show(Scene::Single(7));
}

#[test]
fn ps4_gnm_console_fract_long() {
    show(Scene::Single(8));
}

#[test]
fn ps4_gnm_console_scale() {
    for part in 9..=11 {
        show(Scene::Single(part));
    }
}

#[test]
fn ps4_gnm_console_lit() {
    for part in 14..=18 {
        show(Scene::Single(part));
    }
}

#[test]
fn ps4_gnm_console_cube() {
    show(Scene::Single(12));
    show(Scene::Single(13));
}

#[test]
fn ps4_gnm_console_zero() {
    for part in [5, 6] {
        show(Scene::Single(part));
    }
}

#[test]
fn ps4_gnm_single() {
    for part in [4, 0, 1, 2, 3] {
        show(Scene::Single(part));
    }
}

/// Sea Islands ch. 12: partial products use bits 47:32, BFE stops at
/// the MSB, and the four SAD accumulations wrap. The byte conversions
/// use all eight combinations of output scaling and saturation.
fn packed(stripe: u32, part: u32) -> Vec<u32> {
    let i = part * 5 + stripe % 5;
    let (a, b, c) = [
        (0u32, 0u32, 0u32),
        (0xffffffff, 0x7fffffff, 0x12345671),
        (0x80000000, 31, 31),
        (0x01808001, 0xffff8001, 17),
        (0x7f010204, 0x14000008, 0xffffffff),
        (0xff77f000, 0x0100000c, 8),
        (0x12345678, 0x879abcde, 0xaabbccdd),
        (0xabcdef01, 0x67123456, 0x89abcdef),
        (0xff800008, 0x7fffff, 0xffffffe0),
        (0xffffffff, 0xffffffff, 0xffffffff),
        (0x007fffff, 0x007fffff, 31),
        (0x00800000, 0x00800000, 12),
        (0x7fff, 0x8000, 0x80000000),
        (0x8001, 0xffff, 0x01010101),
        (0x10000, 0x10001, 0xf0f0f0f0),
        (0x10000000, 0x40000000, 12),
        (0xabcdef81, 0x10203, 15),
        (0x0ff0ff0f, 0x7fffffff, 3),
        (0xffffffff, 1, 2),
        (0x12340001, 0xffffffff, 0xff00ff00),
    ][i as usize];
    let group = stripe / 5;
    let mut code = vec![
        0x7e0002f2, 0x7e020280, 0x7e0402ff, a, 0x7e0602ff, b, 0x7e0802ff, c,
    ];
    let signed = |x: u32| i64::from((x << 8) as i32 >> 8);
    let narrow = |x: u32| (x as i32).clamp(-32768, 32767) as u16 as u32;
    let ps = signed(a) * signed(b);
    let pu = u64::from(a & 0xffffff) * u64::from(b & 0xffffff);
    let off = b & 31;
    let width = (c & 31).min(32 - off);
    let field = (a >> off) & ((1 << width) - 1);
    let sx = if width == 0 {
        0
    } else {
        ((field << (32 - width)) as i32 >> (32 - width)) as u32
    };
    let mut lerp = 0;
    let mut sad = 0;
    for shift in [0, 8, 16, 24] {
        let x = (a >> shift) & 255;
        let y = (b >> shift) & 255;
        lerp |= ((x + y + ((c >> shift) & 1)) >> 1) << shift;
        sad += x.abs_diff(y);
    }
    let binary = [
        (0x10a, (ps >> 32) as u32),
        (0x10c, (pu >> 32) as u32),
        (0x130, a.min(65535) | (b.min(65535) << 16)),
        (0x131, narrow(a) | (narrow(b) << 16)),
    ];
    let long = [
        (0x142, (ps as u32).wrapping_add(c)),
        (0x143, (pu as u32).wrapping_add(c)),
        (0x148, field),
        (0x149, sx),
        (0x14a, (a & b) | (!a & c)),
        (0x14d, lerp),
        (
            0x14e,
            (((u64::from(a) << 32) | u64::from(b)) >> (c & 31)) as u32,
        ),
        (0x15a, c.wrapping_add(sad)),
        (0x15b, c.wrapping_add(sad << 16)),
        (
            0x15c,
            c.wrapping_add((a >> 16).abs_diff(b >> 16) + (a & 65535).abs_diff(b & 65535)),
        ),
        (0x15d, c.wrapping_add(a.abs_diff(b))),
        (0x16a, ((u64::from(a) * u64::from(b)) >> 32) as u32),
        (
            0x16c,
            ((i64::from(a as i32) * i64::from(b as i32)) >> 32) as u32,
        ),
    ];
    let mode = if group == 7 { i % 8 } else { 0 };
    let bytes = [0, 1, 2, 3].map(|j| {
        let v = ((a >> (j * 8)) & 255) as f32 * [1., 2., 4., 0.5][mode as usize % 4];
        (0x191 + j, if mode >= 4 { v.min(1.) } else { v }.to_bits())
    });
    let cases: &[(u32, u32)] = match group {
        0..=2 => &binary,
        3 => &long[..7],
        4 => &long[7..],
        _ => &bytes,
    };
    for &(op, expected) in cases {
        match group {
            0 => code.push(((op - 0x100) << 25) | 0xa0702),
            1 => code.extend([((op - 0x100) << 25) | 0xa06ff, a]),
            5 => code.push(0x7e0a0102 | ((op - 0x180) << 9)),
            6 => code.extend([0x7e0a00ff | ((op - 0x180) << 9), a]),
            7 => code.extend([
                0xd0000005 | (op << 17) | ((mode >> 2) << 11),
                0x102 | ((mode & 3) << 27),
            ]),
            _ => code.extend([
                0xd0000005 | (op << 17),
                0x102
                    | (0x103 << 9)
                    | if (0x142..=0x15d).contains(&op) {
                        0x104 << 18
                    } else {
                        0
                    },
            ]),
        }
        code.extend([0x7d040aff, expected, 0x00000080]);
    }
    if matches!(group, 5 | 6) {
        for n in [i % 16, (i + 8) % 16] {
            let v = ((n << 28) as i32 >> 28) as f32 / 16.;
            if group == 5 {
                code.push(0x7e0a1c80 | n);
            } else {
                code.extend([0x7e0a1cff, n]);
            }
            code.extend([0x7d040aff, v.to_bits(), 0x00000080]);
        }
    }
    code.extend([0xf800180f, 0x00010100, 0xbf810000]);
    assert!(code.len() <= 64);
    code
}

#[test]
fn ps4_gnm_packed() {
    for part in 0..4 {
        show(Scene::Packed(part));
    }
}

#[test]
fn ps4_gnm_wide() {
    show(Scene::Wide(0));
    show(Scene::Wide(1));
}

#[test]
fn ps4_gnm_unary() {
    show(Scene::Unary(0));
    show(Scene::Unary(1));
}

#[test]
fn ps4_gnm_valu() {
    show(Scene::Valu(false));
    show(Scene::Valu(true));
}

#[test]
fn ps4_gnm_compare() {
    for base in [0x80, 0xa0, 0xc0, 0xe0] {
        show(Scene::Compare(base));
    }
}

#[test]
fn ps4_gnm_scalar_integer() {
    for (a, b) in [
        (0, 0),
        (0x7fff_ffff, 1),
        (0x8000_0000, 33),
        (0x8123_4567, 0xffff_ffff),
    ] {
        for part in 0..3 {
            show(Scene::Integer(a, b, part));
        }
    }
}

#[test]
fn ps4_gnm_scalar() {
    for a in [0xffff8000, 0x8000, 0x8001, 0x80000000] {
        show(Scene::Scalar(a));
    }
}

#[test]
fn ps4_gnm_logic() {
    show(Scene::Logic(false));
    show(Scene::Logic(true));
}

#[test]
fn ps4_gnm_indexed() {
    show(Scene::Indexed);
}

#[test]
fn ps4_gnm_fetch() {
    show(Scene::Fetch);
}

#[test]
fn ps4_gnm_texture() {
    show(Scene::Texture);
}

/// Filtering UNORM8 codes 255 and 1 halfway gives 128, not a half-code tie.
/// The swizzled blue channel encodes to 187.845 in sRGB, rounding to 188.
#[test]
fn ps4_gnm_filter() {
    show(Scene::Filter);
}

#[test]
fn ps4_gnm_mask() {
    show(Scene::Mask);
}

#[test]
fn ps4_gnm_cull_front() {
    show(Scene::CullFront);
}

#[test]
fn ps4_gnm_cull_back() {
    show(Scene::CullBack);
}

#[test]
fn ps4_gnm_scissor() {
    show(Scene::Scissor);
}

#[test]
fn ps4_gnm_submit_done() {
    show(Scene::SubmitDone);
}

#[test]
fn ps4_gnm_blend() {
    show(Scene::Blend);
}

/// Both draws require vertex IDs 0,4,5. Red writes depth zero;
/// the green redraw must fail LESS, as must red at the prefilled pixel.
#[test]
fn ps4_gnm_depth_indexed() {
    show(Scene::DepthIndexed);
}

#[test]
fn ps4_gnm_depth_index_alias() {
    show(Scene::DepthIndexAlias);
}

#[test]
fn ps4_gnm_depth_fetch() {
    show(Scene::DepthFetch);
}

#[test]
fn ps4_gnm_depth_fetch_alias() {
    show(Scene::DepthFetchAlias);
    show(Scene::ColorFetchAlias);
}

#[test]
fn ps4_gnm_depth_compare() {
    show(Scene::DepthCompare);
}

#[test]
fn ps4_gnm_depth_read_only() {
    show(Scene::DepthReadOnly);
}

#[test]
fn ps4_gnm_depth() {
    show(Scene::Depth);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ps4_whole_thread_fault_triangle() {
    let lifted = render(Scene::Triangle, Some(false));
    assert!(!lifted.is_empty(), "lifted triangle produced no frame");
    let native = render(Scene::Triangle, Some(true));
    if native.is_empty() {
        return;
    }
    assert!(native == lifted, "native and lifted frames differ");
}

fn show(scene: Scene) {
    render(scene, None);
}

fn render(scene: Scene, parity: Option<bool>) -> Vec<u8> {
    let triangle = scene != Scene::Clear;
    let root = tiny::scratch(match scene {
        Scene::Clear => "ps4-clear",
        Scene::Triangle if parity.is_some() => "ps4-whole-triangle",
        Scene::Triangle => "ps4-triangle",
        Scene::Attribute => "ps4-attribute",
        Scene::Integer(..) => "ps4-scalar-integer",
        Scene::Scalar(_) => "ps4-scalar",
        Scene::FloatCompare(..) => "ps4-float-compare",
        Scene::Valu(true) => "ps4-valu-vs",
        Scene::Unary(0) => "ps4-unary",
        Scene::Wide(0) => "ps4-wide",
        Scene::Packed(_) => "ps4-packed",
        Scene::Single(20) => "ps4-relative-scalar",
        Scene::Single(19) => "ps4-relative-vector",
        Scene::Single(7) => "ps4-console-fract-short",
        Scene::Single(8) => "ps4-console-fract-long",
        Scene::Single(9..=11) => "ps4-console-scale",
        Scene::Single(14..=18) => "ps4-console-lit",
        Scene::Single(12 | 13) => "ps4-console-cube",
        Scene::Single(5 | 6) => "ps4-console-zero",
        Scene::Single(_) => "ps4-single",
        Scene::Fields(_) => "ps4-fields",
        Scene::Wide(_) => "ps4-wide-more",
        Scene::Unary(_) => "ps4-unary-more",
        Scene::Valu(false) => "ps4-valu-ps",
        Scene::Compare(_) => "ps4-compare",
        Scene::Logic(false) => "ps4-logic-short",
        Scene::Logic(true) => "ps4-logic-wide",
        Scene::Indexed => "ps4-indexed",
        Scene::Fetch => "ps4-fetch",
        Scene::Texture => "ps4-texture",
        Scene::Filter => "ps4-filter",
        Scene::Blend => "ps4-blend",
        Scene::Mask => "ps4-mask",
        Scene::CullFront => "ps4-cull-front",
        Scene::CullBack => "ps4-cull-back",
        Scene::Scissor => "ps4-scissor",
        Scene::Depth => "ps4-depth",
        Scene::DepthIndexed => "ps4-depth-indexed",
        Scene::DepthIndexAlias => "ps4-depth-index-alias",
        Scene::DepthFetch => "ps4-depth-fetch",
        Scene::DepthFetchAlias => "ps4-depth-fetch-alias",
        Scene::ColorFetchAlias => "ps4-color-fetch-alias",
        Scene::DepthCompare => "ps4-depth-compare",
        Scene::DepthReadOnly => "ps4-depth-read-only",
        Scene::SubmitDone => "ps4-submit-done",
    });
    let project = root.join("game");
    let capture = root.join("capture");
    std::fs::create_dir_all(&project).unwrap();
    std::fs::create_dir_all(&capture).unwrap();
    let input = root.join("eboot.bin");
    relift_cache::write_if_changed(&input, &image(scene, parity.is_some())).unwrap();
    let cache = root.join("cache");
    for args in [
        vec!["import", input.to_str().unwrap()],
        match parity {
            Some(true) => vec!["build", "--dev", "--emit.exec", "native"],
            Some(false) => vec!["build", "--dev", "--emit.exec", "lifted"],
            None => vec!["build"],
        },
        vec!["run", "--", "--relift-set", "picture.aa=off"],
    ] {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
        cmd.extend(args);
        let env = [
            ("XDG_DATA_HOME", root.to_str().unwrap()),
            (
                "RELIFT_ORBIS_WHOLE",
                if parity == Some(true) { "1" } else { "0" },
            ),
            ("RELIFT_SHARPENING", "off"),
            ("RELIFT_VIDEO", "offscreen"),
            ("RELIFT_PICTURE_FILTER", "integer"),
            ("RELIFT_UPSCALER", "off"),
            ("RELIFT_PRESENT_CAPTURE", capture.to_str().unwrap()),
        ];
        let out = if parity.is_some() && cmd.contains(&"run") {
            let mut game = relift_proc::command(cache.join("projects/game/build/host/game"));
            if let Some(icd) = [
                "/usr/share/vulkan/icd.d/lvp_icd.json",
                "/usr/share/vulkan/icd.d/lvp_icd.x86_64.json",
            ]
            .into_iter()
            .find(|p| std::path::Path::new(p).is_file())
            {
                game.env("VK_DRIVER_FILES", icd)
                    .env("VK_ICD_FILENAMES", icd)
                    .env("VK_LOADER_LAYERS_DISABLE", "~implicit~");
            }
            game.current_dir(&project)
                .envs(env)
                .args(["--relift-set", "picture.aa=off"])
                .output()
                .unwrap()
        } else {
            tiny::relift_env(&project, &cmd, &env)
        };
        let log = String::from_utf8_lossy(&out.stderr);
        if parity == Some(true)
            && cmd.contains(&"run")
            && let Some(reason) = orbis_profile::native_profile_refusal(&out)
        {
            std::fs::remove_dir_all(root).unwrap();
            relift_build::skip_optional_test(&format!("native PS4 host profile: {reason}"));
            return Vec::new();
        }
        if cmd.contains(&"run")
            && matches!(
                scene,
                Scene::DepthIndexAlias | Scene::DepthFetchAlias | Scene::ColorFetchAlias
            )
        {
            assert!(
                !out.status.success()
                    && log.contains("unsupported CI depth draw with additional resources"),
                "{log}"
            );
            assert!(!capture.join("present-000001-d000001.png").exists());
            return Vec::new();
        }
        assert!(
            out.status.success(),
            "{cmd:?}: {log}{}",
            String::from_utf8_lossy(&out.stdout)
        );
        if cmd.contains(&"run") {
            eprintln!("{log}");
            if let Some(native) = parity {
                assert_eq!(log.contains("native-x64-crossings:"), native);
            }
        }
    }
    let file = std::fs::File::open(capture.join("present-000001-d000001.png")).unwrap();
    let mut reader = png::Decoder::new(std::io::BufReader::new(file))
        .read_info()
        .unwrap();
    let mut bytes = vec![0; reader.output_buffer_size().unwrap()];
    let frame = reader.next_frame(&mut bytes).unwrap();
    assert_eq!((frame.width, frame.height), (WIDTH, HEIGHT));
    let mut first = None;
    let bad = bytes[..frame.buffer_size()]
        .chunks_exact(frame.color_type.samples())
        .enumerate()
        .filter(|(i, p)| {
            let x = *i as u32 % WIDTH;
            let y = *i as u32 / WIDTH;
            let sample_x = if matches!(scene, Scene::Fetch | Scene::DepthFetch) {
                WIDTH - 1 - x
            } else {
                x
            };
            let red =
                !triangle || (2 * sample_x + 1) * HEIGHT + (2 * y + 1) * WIDTH < 2 * WIDTH * HEIGHT;
            let expected = match (red, scene) {
                (_, Scene::CullFront) if x >= WIDTH / 2 => [0, 0, 0],
                (_, Scene::CullBack) if x < WIDTH / 2 => [0, 0, 0],
                (
                    _,
                    Scene::Depth | Scene::DepthReadOnly | Scene::DepthIndexed | Scene::DepthFetch,
                ) if (x, y) == (21, 11) => [0, 0, 0],
                (true, Scene::DepthReadOnly) => [0, 255, 0],
                (true, Scene::DepthCompare) => {
                    let reference = (x / (WIDTH / 24)) % 3;
                    let pass = [
                        false,
                        1 < reference,
                        1 == reference,
                        1 <= reference,
                        1 > reference,
                        1 != reference,
                        1 >= reference,
                        true,
                    ];
                    if pass[(x / (WIDTH / 8)) as usize] {
                        [255, 0, 0]
                    } else {
                        [0, 0, 0]
                    }
                }
                (_, Scene::Scissor) if !(117..1291).contains(&x) || !(73..719).contains(&y) => {
                    [0, 0, 0]
                }
                (false, Scene::Blend | Scene::Mask) => [0, 255, 0],
                (false, _) => [0, 0, 0],
                (true, Scene::Blend | Scene::Mask) => [255, 255, 0],
                (true, Scene::Filter) => [0, 0, 188],
                (true, Scene::Texture) => [0, 255, 0],
                (true, _) => [255, 0, 0],
            };
            let wrong = p[..3] != expected;
            if wrong && first.is_none() {
                first = Some((x, y, red, p[..3].to_vec()));
            }
            wrong
        })
        .count();
    eprintln!("PS4 VideoOut capture: {WIDTH}x{HEIGHT}, {bad} RGB pixel mismatches");
    assert_eq!(bad, 0, "unexpected pixels {first:?}");
    std::fs::remove_dir_all(root).unwrap();
    bytes
}
