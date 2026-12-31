use relift_gpu_amdgpu::lower::{Options, PixelLimits, Stage, lower_pixel_aot};

fn emit(name: &str, words: &[u32], users: u32, slots: u32, inputs: u32, depth: bool) {
    let options = Options {
        color_format: 4,
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(false),
        ..Options::graphics(Stage::Pixel, users, inputs)
    };
    let limits = PixelLimits {
        ranges: u32::from(inputs == 0x302),
        slots,
        fuel: 8,
    };
    let result = lower_pixel_aot(words, &options, 0, limits).unwrap();
    assert_eq!(result.depth_format, u32::from(depth));
    assert_eq!(result.ps_input_addr, inputs);
    assert_eq!(result.shader_mask, 15);
    assert_eq!(result.channels, [0; 4]);
    assert!(!result.barycentric);
    assert_eq!(result.limits, limits);
    let mut meta = vec![
        users,
        result.user_mask,
        limits.ranges,
        limits.slots,
        limits.fuel,
        result.sites.len() as u32,
        result.uses.len() as u32,
    ];
    for s in result.sites {
        meta.extend([s.id, s.kind, s.node, s.dwords]);
    }
    for u in result.uses {
        meta.extend([
            u.id,
            u.site,
            u.opcode,
            u.dmask,
            u.image_sgpr,
            u.sampler_sgpr.unwrap_or(u32::MAX),
        ]);
    }
    meta.extend_from_slice(words);
    if let Some(dir) = std::env::var_os("PIXVK_DIR") {
        let root = std::path::PathBuf::from(dir);
        for (suffix, data) in [("spv", result.fragment), ("meta", meta)] {
            let bytes: Vec<_> = data.into_iter().flat_map(u32::to_le_bytes).collect();
            relift_cache::write_if_changed(&root.join(format!("{name}.{suffix}")), &bytes).unwrap();
        }
    }
}

#[test]
fn private_triangle() {
    let column = [
        0x7e14_0f02,
        0x3414_1482,
        0xdc30_8000,
        0x0400_000a,
        0xbf8c_0000,
        0xf800_1c0f,
        0x0000_0404,
        0xbf81_0000,
    ];
    emit("column", &column, 2, 0, 0x302, false);
    let material = [
        0xf40c_0200,
        0x0400_0000,
        0xf408_0400,
        0x0400_0020,
        0xbf8c_0000,
        0x7e00_02f0,
        0x7e02_02f0,
        0xf09c_0f08,
        0x0082_0400,
        0xbf8c_0000,
        0xd52f_0008,
        0x0002_0b04,
        0xd52f_0009,
        0x0002_0f06,
        0xf800_1c0f,
        0x0000_0908,
        0xbf81_0000,
    ];
    emit("material", &material, 3, 2, 0x302, false);
    let position = [
        0x7e06_02ff,
        0x8000_0000,
        0x5e08_0702,
        0x7e0a_02ff,
        0x7e35_7c00,
        0xf800_1c0f,
        0x0000_0504,
        0xbf81_0000,
    ];
    emit("position", &position, 2, 0, 0x402, false);
    let depth = [
        0x7e04_02ff,
        0x3e80_0000,
        0x7e06_02ff,
        0x3c00_3800,
        0x7e08_02ff,
        0x3400_0000,
        0xf800_0081,
        2,
        0xf800_1c0f,
        0x0000_0403,
        0xbf81_0000,
    ];
    emit("depth", &depth, 2, 0, 2, true);
}
