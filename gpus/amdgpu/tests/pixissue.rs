use relift_gpu_amdgpu::lower::pixel_hints::{Kind, Root};
use relift_gpu_amdgpu::lower::{Options, PixelLimits, Stage, lower_pixel_aot};

/// Compare each loaded word as an integer before converting to color. A mismatch
/// clears the red channel, including a one-bit change in an unused parent word.
fn emit(name: &str, prefix: &[u32], ranges: u32) {
    let mut words = prefix.to_vec();
    if ranges != 0 {
        let mut expected = vec![(8u32, 0x0000_3c00), (9, 0x3c00_0000)];
        if ranges == 2 {
            expected.extend([(12, 19), (13, 27), (14, 0x0001_8040), (15, 2)]);
        }
        for (sgpr, value) in expected {
            words.extend([0xbf06_ff00 | sgpr, value, 0x8508_8008]);
        }
        words.extend([0x7e08_0208, 0x7e0a_0209]);
    }
    words.extend([0xf800_1c0f, 0x0000_0504, 0xbf81_0000]);
    let options = Options {
        color_format: 4,
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(false),
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    };
    let limits = PixelLimits {
        ranges,
        slots: 0,
        fuel: 8,
    };
    let prior = lower_pixel_aot(&words, &options, 0, limits).unwrap();
    let (result, demands) = limits.lower_with_demands(&words, &options, 0).unwrap();
    assert_eq!(prior.fragment, result.fragment);
    assert_eq!(prior.sites, result.sites);
    assert_eq!(prior.uses, result.uses);
    assert_eq!(result.shader_mask, 15);
    assert_eq!(result.channels, [0; 4]);
    assert!(!result.barycentric && !result.math_bank && result.uses.is_empty());
    assert_eq!(result.limits, limits);
    assert_eq!(result.sites.len(), ranges as usize);
    assert_eq!(demands.len(), result.sites.len());
    let form = if demands.is_empty() { 1 } else { 2 };
    let mut meta = vec![2, result.user_mask, ranges, 0, limits.fuel, ranges, 0, form];
    for (site, demand) in result.sites.iter().zip(demands) {
        let hint = demand.hint.unwrap();
        assert_eq!(hint.site, demand.site);
        assert_eq!(demand.site, site.id);
        assert_eq!(demand.node, site.node);
        assert_eq!(hint.bytes, 4 * site.dwords);
        assert_eq!(hint.kind, Kind::Pair);
        let (origin, parent, word) = match hint.root {
            Root::User(word) => (1, 0, word),
            Root::Read { site, word } => (2, site, word),
        };
        meta.extend([site.id, site.kind, site.node, site.dwords]);
        meta.extend([
            hint.site,
            demand.node,
            1,
            origin,
            parent,
            word,
            hint.offset,
            hint.bytes,
        ]);
    }
    meta.extend(words);
    if let Some(dir) = std::env::var_os("PIXVK_DIR") {
        let root = std::path::PathBuf::from(dir);
        for (suffix, data) in [("spv", result.fragment), ("meta", meta)] {
            let bytes: Vec<_> = data.into_iter().flat_map(u32::to_le_bytes).collect();
            relift_cache::write_if_changed(&root.join(format!("{name}.{suffix}")), &bytes).unwrap();
        }
    }
}

#[test]
fn no_reads() {
    emit("empty", &[0x7e08_0280, 0x7e0a_0280], 0);
}

#[test]
fn direct() {
    let code = [0xf404_0200, 0xfa00_0044, 0xbf8c_0000];
    emit("direct", &code, 1);
}

#[test]
fn one_hop() {
    let code = [
        0xf408_0300,
        0xfa00_0010,
        0xbf8c_0000,
        0xf404_0207,
        0xfa00_0004,
        0xbf8c_0000,
    ];
    emit("hop", &code, 2);
}

#[test]
fn unresolved_buffer_is_not_empty() {
    let words = [
        0xe024_0001,
        0x1c06_0600,
        0xbf8c_0000,
        0xf800_180f,
        0x0606_0606,
        0xbf81_0000,
    ];
    let options = Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 32, 0x302)
    };
    let limits = PixelLimits {
        ranges: 1,
        slots: 0,
        fuel: 8,
    };
    let (result, demands) = limits.lower_with_demands(&words, &options, 0).unwrap();
    assert_eq!(result.sites.len(), 1);
    assert_eq!(result.sites[0].kind, 2);
    assert_eq!(demands.len(), 1);
    assert_eq!(demands[0].hint, Err("PIX1 hint extent"));
}
