use super::{CENTER, catalog_inputs};

#[test]
fn implicit_line_sample() {
    let mut code = CENTER[..5].to_vec();
    code.extend([0xbe9e047e, 0xbefe0a7e, 0x7e0402ff, 0.3125f32.to_bits()]);
    code.extend([0xf0800f01, 0x00820402]);
    code.extend_from_slice(&CENTER[14..]);
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 0]);
    let c = launch(&code).expect("implicit 1D sample with one initialized coordinate");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".image_sgpr = 0, .dimension = 0, .inline_sampler = { 8u }"));
    if let Some(dir) = std::env::var_os("RELIFT_VIEWDIMS") {
        let path = std::path::Path::new(&dir).join("line");
        let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
        relift_cache::write_if_changed(&path.with_extension("spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&path.with_extension("inc"), text.as_bytes()).unwrap();
    }
    for bad in [0xf0800f21, 0xf0800f31, 0xf0800f39, 0xf0801f01, 0xf0880f01] {
        code[9] = bad;
        assert!(launch(&code).is_err());
    }
}

#[test]
fn explicit_cube_faces() {
    let directions: [[f32; 3]; 6] = [
        [0.5, -0.1875, 0.1875],
        [-0.5, -0.1875, -0.1875],
        [-0.1875, 0.5, 0.1875],
        [-0.1875, -0.5, -0.1875],
        [-0.1875, -0.1875, 0.5],
        [0.1875, -0.1875, -0.5],
    ];
    for slice in 0..2 {
        for (face, [x, y, z]) in directions.into_iter().enumerate() {
            for level in 0..2 {
                let mut code = CENTER[..5].to_vec();
                code.extend([0xbe9e047e, 0xbefe0a7e]);
                let values = [x, y, z, level as f32];
                for (r, v) in values.into_iter().enumerate() {
                    code.extend([0x7e0002ff | ((r as u32 + 2) << 17), v.to_bits()]);
                }
                for op in [0xd5450006, 0xd5460007, 0xd5440008] {
                    code.extend([op, 0x04120702]);
                }
                code.extend([0x06040cff, 1.5f32.to_bits(), 0x06060eff, 1.5f32.to_bits()]);
                code.extend([0x060810ff, ((8 * slice) as f32).to_bits()]);
                let site = code.len();
                code.extend([0xf0900f18, 0x00820402]);
                code.extend_from_slice(&CENTER[14..]);
                let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 0]);
                let c = launch(&code).expect("explicit cube face with frozen descriptors");
                let (key, (_, spv)) = c.entries.first_key_value().unwrap();
                assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
                let mut text = String::new();
                c.emit(&mut text).unwrap();
                c.emit_indirect(&mut text).unwrap();
                assert!(text.contains(".image_sgpr = 0, .dimension = 3, .inline_sampler = { 8u }"));
                if let Some(dir) = std::env::var_os("RELIFT_VIEWDIMS") {
                    let path = std::path::Path::new(&dir).join(format!("cube{slice}{face}{level}"));
                    let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
                    relift_cache::write_if_changed(&path.with_extension("spv"), &bytes).unwrap();
                    let inc = path.with_extension("inc");
                    relift_cache::write_if_changed(&inc, text.as_bytes()).unwrap();
                }
                code[site] = 0xf09c0f18;
                launch(&code).expect("explicit cube level zero");
                for bad in [0xf0900f38, 0xf0900f30, 0xf0901f18, 0xf0880f18] {
                    code[site] = bad;
                    assert!(launch(&code).is_err());
                }
            }
        }
    }
}
