use super::{LOAD, START, capture, lower_pixel_checked_descriptors, op, options};
use relift_gpu_amdgpu::lower::{FrozenLoad, lower_pixel_images};

fn form(opcode: u32, dim: u32, mask: u32, expected: u16) {
    let fetch = matches!(opcode, 0 | 1 | 14);
    let mut words = [&LOAD[..], &START].concat();
    for v in 2..14 {
        words.push(0x7e00_0280 | (v << 17));
    }
    if (48..64).contains(&opcode) || (80..96).contains(&opcode) {
        words.extend([0x7e04_02ff, 1]);
    } else if opcode == 14 {
        words.push(0x7e04_0280);
    } else if opcode == 1 {
        words.push(if dim == 1 { 0x7e08_0280 } else { 0x7e0a_0280 });
    }
    let w = 0xf000_0000 | ((opcode & 127) << 18) | (mask << 8) | (dim << 3) | (opcode >> 7);
    let z = if fetch { 0x0002_1002 } else { 0x0082_1002 };
    words.extend([w, z, 0xbf8c_0000]);
    if opcode == 14 {
        words.push(0x7e20_0d10);
    }
    words.extend([0xbefe_041e, 0xf800_180f, 0x1010_1010, 0xbf81_0000]);
    let o = options();
    let name = format!("view_{opcode}_{dim}_{mask}");
    let checked = lower_pixel_checked_descriptors(&words, &o).expect(&name);
    assert_eq!(checked.descriptors.len(), 1);
    let use_site = checked.descriptors[0];
    assert_eq!(use_site.sampler.is_none(), fetch);
    assert_eq!(use_site.op, 0x10000 | (opcode << 7) | (dim << 4) | mask);
    capture(&name, &checked, &[expected]);
    let load = FrozenLoad {
        site: 0,
        dst: 8,
        words: 16,
        offset: 0,
        guarded: false,
    };
    let sampler = if fetch { u32::MAX } else { 8 };
    let direct = lower_pixel_images(&words, &o, &[load], &[[0, sampler]]).expect(&name);
    if let Some(dir) = std::env::var_os("CHECKED_IMAGE_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("direct_{}.spv", use_site.op));
        let bytes = direct
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn frozen_views() {
    use op::*;
    form(32, 0, 15, IMAGE_SAMPLE_IMPLICIT_LOD);
    for dim in [1, 2, 5] {
        form(0, dim, 15, IMAGE_FETCH);
        form(1, dim, 15, IMAGE_FETCH);
        form(14, dim, 1, IMAGE_QUERY_SIZE_LOD);
        for opcode in 32..64 {
            let compare = opcode & 8 != 0;
            if compare && dim != 1 {
                continue;
            }
            let explicit = matches!(opcode & 7, 2..=4 | 7);
            let expected = match (compare, explicit) {
                (false, false) => IMAGE_SAMPLE_IMPLICIT_LOD,
                (false, true) => IMAGE_SAMPLE_EXPLICIT_LOD,
                (true, false) => IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
                (true, true) => IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
            };
            form(opcode, dim, if compare { 1 } else { 15 }, expected);
        }
    }
    for dim in [1, 5] {
        form(160, dim, 15, IMAGE_SAMPLE_IMPLICIT_LOD);
        for opcode in 64..96 {
            if matches!(opcode & 7, 2 | 3) {
                continue;
            }
            if opcode & 8 == 0 {
                form(opcode, dim, 2, IMAGE_GATHER);
            } else if dim == 1 {
                form(opcode, dim, 1, IMAGE_DREF_GATHER);
            }
        }
    }
    form(36, 3, 15, IMAGE_SAMPLE_EXPLICIT_LOD);
    form(39, 3, 15, IMAGE_SAMPLE_EXPLICIT_LOD);
    form(96, 1, 1, IMAGE_QUERY_LOD);
    form(165, 1, 15, IMAGE_SAMPLE_IMPLICIT_LOD);
}
