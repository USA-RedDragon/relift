use relift_gpu_amdgpu::lower::{
    CheckedSite, Options, Stage, lower_pixel_checked, lower_pixel_checked_images,
};
use relift_gpu_nv::spirv::op;

const FRONT: [u32; 9] = [
    0xbe9e_047e,
    0xbefe_0a7e,
    0xf400_0600,
    0xfa00_0040,
    0xf400_0640,
    0xfa00_0044,
    0xbf8c_c07f,
    0x0608_0418,
    0x060a_0619,
];
const QUAD: [u32; 6] = [
    0x7e0c_02fa,
    0xff00_b104,
    0x080e_0afa,
    0xff00_4e05,
    0x0610_0afa,
    0xff00_1b04,
];
const BACK: [u32; 11] = [
    0xf400_0680,
    0xfa00_0048,
    0xf400_06c0,
    0xfa00_004c,
    0xbf8c_c07f,
    0x0612_101a,
    0x7e14_021b,
    0xbefe_041e,
    0xf800_180f,
    0x0a09_0706,
    0xbf81_0000,
];

fn program() -> Vec<u32> {
    [FRONT.as_slice(), &QUAD, &BACK].concat()
}

fn compile(code: &[u32], image: bool, wide: bool) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, if image { 20 } else { 2 }, 0x302);
    options.ps_live_inputs = image.then_some(0x300);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = wide;
    options.color_format = 9;
    options.combined_sampler = image;
    let result = if image {
        let user = 1 << 30;
        lower_pixel_checked_images(code, &options, &[], &[[user | 8, user | 16]])
    } else {
        lower_pixel_checked(code, &options)
    };
    let (module, sites) = result.map_err(|e| e.to_string())?;
    assert_eq!(
        sites,
        [64, 68, 72, 76].map(|offset| CheckedSite {
            root: 0,
            offset,
            words: 1,
        })
    );
    Ok(module)
}

fn capture(name: &str, module: &[u32]) {
    let mut body = &module[5..];
    let mut broadcasts = 0;
    let mut reports = Vec::new();
    while let Some(&word) = body.first() {
        match word as u16 {
            365 => broadcasts += 1,
            op::ATOMIC_COMPARE_EXCHANGE => reports.push(broadcasts),
            _ => (),
        }
        body = &body[(word >> 16) as usize..];
    }
    assert_eq!(reports, [8, 8, 20, 20]);
    if let Some(dir) = std::env::var_os("CHECKED_DPP_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn checked_quad_neighbors() {
    let mut code = program();
    let module = compile(&code, false, true).expect("checked DPP across immutable reads");
    capture("plain", &module);
    code[0] = 0xbe9e_037e;
    code[1] = 0xbefe_097e;
    code[22] = 0xbefe_031e;
    code[9] = 0x7e0c_02e9;
    code[10] = 0xde54_c104;
    capture("narrow", &compile(&code, false, false).unwrap());
    let mut code = program();
    code[21] = 0x0614_181b;
    code.splice(2..2, [0xf09c_0f08, 0x0082_0c02, 0xbf8c_0000]);
    capture("sample", &compile(&code, true, true).unwrap());
}

#[test]
fn checked_quad_stops() {
    for (index, value, reason) in [
        (1, 0xbf80_0000, "DPP requires full WQM"),
        (6, 0xbf80_0000, "LGKM completion"),
        (10, 0xff00_b160, "undefined helper input"),
        (10, 0xff01_0104, "DPP16 row shift"),
        (10, 0xff01_2104, "DPP16 row rotate"),
        (10, 0xf700_b104, "DPP16 wave bank mask"),
        (10, 0x7f00_b104, "DPP16 wave row mask"),
        (10, 0xff02_b104, "DPP16 reserved bit"),
        (13, 0x4a10_0afa, "checked DPP opcode"),
    ] {
        let mut code = program();
        code[index] = value;
        let err = compile(&code, false, true).unwrap_err();
        assert!(err.contains(reason), "{reason}: {err}");
    }
    let mut code = program();
    code[9] = 0x7e0c_02e9;
    for (word, reason) in [
        (0xde54_c504, "DPP8 cross-quad source"),
        (0xde54_c004, "DPP8 wave quad parity"),
    ] {
        code[10] = word;
        let err = compile(&code, false, true).unwrap_err();
        assert!(err.contains(reason), "{reason}: {err}");
    }
    let mut code = program();
    let skip = 0xbf88_0000 | code.len() as u32;
    code.splice(0..0, [0x7c22_04ff, 2f32.to_bits(), skip]);
    code.extend([0xf800_1890, 0, 0xbf81_0000]);
    let err = compile(&code, false, true).unwrap_err();
    assert!(err.contains("checked DPP cutoff"), "{err}");
}
