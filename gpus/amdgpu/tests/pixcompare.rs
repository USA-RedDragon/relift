use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const WAIT: u32 = 0xbf8c_0000;

fn program(sites: &[(u32, u32)], slots: u32) -> Result<PixelAot, String> {
    let launch = Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 28, 0x302)
    };
    let limits = PixelLimits {
        ranges: 0,
        slots,
        fuel: 8,
    };
    let mut words = Vec::new();
    for reg in 0..4 {
        words.push(0x7e00_0200 | reg << 17 | reg);
    }
    for reg in 4..8 {
        words.push(0x7e00_02f0 | reg << 17);
    }
    for (index, &(code, mask)) in sites.iter().enumerate() {
        let desc = if index != 0 {
            0x00c4_0400
        } else if matches!(code, 1 | 14) {
            0x0001_0400
        } else {
            0x0061_0400
        };
        words.extend([0xf000_0008 | code << 18 | mask << 8, desc, WAIT]);
        if code == 14 {
            for reg in 4..4 + mask.count_ones() {
                words.push(0x7e00_0d00 | reg << 17 | reg);
            }
        }
    }
    words.extend([0xf800_180f, 0x0706_0504, 0xbf81_0000]);
    lower_pixel_aot(&words, &launch, 0, limits).map_err(|e| e.to_string())
}

fn dump(name: &str, module: &PixelAot) {
    if let Some(dir) = std::env::var_os("PIXCOMPARE_DIR") {
        let bytes: Vec<_> = module
            .fragment
            .iter()
            .flat_map(|x| x.to_le_bytes())
            .collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            &bytes,
        )
        .unwrap();
    }
}

#[test]
fn explicit_table() {
    for (name, code, mask, depth, operation) in [
        ("shadow", 47, 1, true, 90),
        ("level", 44, 1, true, 90),
        ("red", 71, 1, false, 96),
        ("gather", 71, 2, false, 96),
        ("blue", 71, 4, false, 96),
        ("alpha", 71, 8, false, 96),
        ("pcf", 79, 1, true, 97),
        ("width", 14, 1, false, 103),
        ("height", 14, 2, false, 103),
        ("extent", 14, 3, false, 103),
        ("size", 14, 11, false, 103),
        ("channel", 1, 1, false, 95),
        ("mip", 1, 15, false, 95),
    ] {
        let p = program(&[(code, mask)], 2).expect("PIX1 comparison family required");
        assert_eq!(p.slot_views, [if depth { 257 } else { 1 }; 2]);
        assert_eq!(p.uses[0].depth_compare(), depth);
        assert_eq!(p.uses[0].dim, 1);
        assert_eq!(p.uses[0].sampler_sgpr, (code > 14).then_some(12));
        assert_eq!(
            p.sites[0].dwords,
            if matches!(code, 71 | 79) {
                4
            } else {
                mask.count_ones()
            }
        );
        let mut body = &p.fragment[5..];
        let mut found = 0;
        while !body.is_empty() {
            let (inst, rest) = body.split_at((body[0] >> 16) as usize);
            let op = inst[0] & 65535;
            assert!(!matches!(op, 87 | 89 | 105));
            found += usize::from(op == operation);
            body = rest;
        }
        assert_eq!(found, 2);
        dump(name, &p);
    }
}

#[test]
fn typed_classes() {
    let sites = [(71, 2), (47, 1)];
    let p = program(&sites, 2).unwrap();
    assert_eq!(p.slot_views, [1, 257]);
    assert_eq!(
        p.require_comparison(false, true),
        Err("PIX1 D32 depth view required")
    );
    assert_eq!(
        p.require_comparison(true, false),
        Err("PIX1 comparison sampler required")
    );
    p.require_comparison(true, true).unwrap();
    assert!(program(&sites, 1).unwrap_err().contains("view capacity"));
    program(&sites[..1], 1)
        .unwrap()
        .require_comparison(false, false)
        .unwrap();
    dump("mixed", &p);
}

#[test]
fn unsupported_forms() {
    for (code, mask, reason) in [
        (40, 1, "derivative"),
        (64, 1, "derivative"),
        (96, 1, "derivative"),
        (68, 1, "gather level"),
        (87, 1, "offset"),
        (47, 2, "D32"),
        (79, 2, "D32"),
        (71, 3, "single component"),
        (14, 4, "unproved depth"),
    ] {
        let error = program(&[(code, mask)], 2).unwrap_err();
        assert!(error.contains(reason), "{code} {error}");
    }
}
