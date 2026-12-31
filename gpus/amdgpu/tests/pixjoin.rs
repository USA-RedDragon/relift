use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const LIMITS: PixelLimits = PixelLimits {
    ranges: 0,
    slots: 0,
    fuel: 8,
};
const END: u32 = 0xbf81_0000;
const COLOR: u32 = 0xf800_180f;

fn launch() -> Options {
    Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    }
}

fn dump(name: &str, p: &PixelAot) {
    if let Some(dir) = std::env::var_os("PIXJOIN_DIR") {
        let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            &bytes,
        )
        .unwrap();
    }
}

#[test]
fn center_color() {
    let words = [0x7e08_02f2, COLOR, 0x0404_0302, END];
    let p = lower_pixel_aot(&words, &launch(), 0, LIMITS).unwrap();
    assert_eq!(p.user_mask, 3);
    assert_eq!(p.shader_mask, 15);
    assert!(!p.barycentric);
    assert_eq!(p.channels, [0; 4]);
    let mut body = &p.fragment[5..];
    let mut bindings = Vec::new();
    let mut atomic = false;
    while !body.is_empty() {
        let (op, next) = body.split_at((body[0] >> 16) as usize);
        match op[0] & 65535 {
            71 if op[2] == 33 => bindings.push(op[3]),
            241 => atomic = true,
            _ => (),
        }
        body = next;
    }
    assert_eq!(bindings, [0, 1, 137], "PIX1 dedicated fault binding");
    assert!(atomic);
    dump("center", &p);
    let mut o = launch();
    o.ps_input_addr |= 0x800;
    let error = lower_pixel_aot(&words[1..], &o, 0, LIMITS).unwrap_err();
    assert!(error.to_string().contains("live position W"));
    for bad in [COLOR ^ 0x800, COLOR ^ 0x1000, COLOR ^ 1, COLOR ^ 16] {
        assert!(lower_pixel_aot(&[bad, 0x0302_0302, END], &o, 0, LIMITS).is_err());
    }
}
#[test]
fn shared_nested_fuel() {
    let words = [
        0xbe86_0384,
        0xbe87_0384,
        0x0604_04f2,
        0x8087_8107,
        0xbf07_8207,
        0xbf85_fffc,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fff8,
        COLOR,
        0x0203_0302,
        END,
    ];
    for (fuel, name) in [(6, "nested"), (5, "exhausted")] {
        let p = lower_pixel_aot(&words, &launch(), 0, PixelLimits { fuel, ..LIMITS }).unwrap();
        dump(name, &p);
    }
}
#[test]
fn retired_center() {
    let mut o = launch();
    o.wave64 = true;
    let mut words = [
        0xbe9e_047e,
        0xbefe_0a7e,
        0x7c02_04f2,
        0x8a9e_6a1e,
        0xbf84_0004,
        0xbefe_041e,
        COLOR,
        0x0203_0302,
        END,
        0xf800_1890,
        0,
        END,
    ];
    let p = lower_pixel_aot(&words, &o, 0, LIMITS).unwrap();
    dump("retired", &p);
    words[2] = 0xbf80_0000;
    let error = lower_pixel_aot(&words, &o, 0, LIMITS).unwrap_err();
    assert!(error.to_string().contains("PIX1 reduction mask"));
}
const READ: [u32; 2] = [0xf408_0300, 0xfa00_0000];
const WAIT: u32 = 0xbf8c_0000;

#[test]
fn scalar_to_color() {
    let mut words = [READ[0], READ[1], WAIT, 0x7e08_020c, COLOR, 0x0404_0404, END];
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let p = lower_pixel_aot(&words, &launch(), 0, limits).unwrap();
    assert_eq!(p.sites.len(), 1);
    assert_eq!(p.sites[0].dwords, 4);
    dump("scalar", &p);
    words[2] = 0xbf8c_0170;
    let error = lower_pixel_aot(&words, &launch(), 0, limits).unwrap_err();
    assert!(error.to_string().contains("LGKM completion"));
}
#[test]
fn indexed_material() {
    let limits = PixelLimits {
        ranges: 1,
        slots: 2,
        ..LIMITS
    };
    let mut o = launch();
    o.user_sgprs = 3;
    let mut words = [
        0xf40c_0200,
        0x0400_0000,
        0xf408_0400,
        0x0400_0020,
        WAIT,
        0x7e00_02f0,
        0x7e02_02f0,
        0xf09c_0f08,
        0x0082_0400,
        WAIT,
        COLOR,
        0x0706_0504,
        END,
    ];
    let p = lower_pixel_aot(&words, &o, 0, limits).unwrap();
    assert_eq!(p.sites.len(), 3);
    assert_eq!(p.uses.len(), 1);
    assert_eq!((p.uses[0].site, p.uses[0].id), (3, 1));
    assert_eq!(p.uses[0].sampler_sgpr, Some(16));
    dump("material", &p);
    assert_eq!(p.slot_views, [1, 1]);
    for dim in [5u32, 0, 2, 3] {
        let mut typed = words.to_vec();
        typed[7] = 0xf09c_0f00 | dim << 3;
        typed.insert(7, 0x7e04_0280);
        let module = lower_pixel_aot(&typed, &o, 0, limits).unwrap();
        assert_eq!(module.slot_views, [dim, dim]);
        assert_eq!(module.uses[0].dim, dim);
        module.require_views(&[dim]).unwrap();
        let why = module.require_views(&[1]).unwrap_err().to_string();
        assert!(why.contains(&format!("PIX1 unsupported view DIM {dim}")));
        let mut malformed = module;
        malformed.uses[0].dim = 1;
        assert!(malformed.require_views(&[dim]).is_err());
        malformed.slot_views.clear();
        assert!(malformed.require_views(&[dim]).is_err());
    }
    let mut skip = words.to_vec();
    skip.splice(
        7..7,
        [
            0x7e08_02f2,
            0x7e0a_02f2,
            0x7e0c_02f2,
            0x7e0e_02f2,
            0xbf07_8002,
            0xbf85_0003,
        ],
    );
    dump("skip", &lower_pixel_aot(&skip, &o, 0, limits).unwrap());
    let mut repeated = words.to_vec();
    repeated.splice(10..10, [0x8086_8106, 0xbf07_8206, 0xbf85_fffa]);
    repeated.insert(7, 0xbe86_0384);
    dump(
        "repeat",
        &lower_pixel_aot(&repeated, &o, 0, limits).unwrap(),
    );
    for (idx, why) in [(4, "LGKM"), (9, "VM completion")] {
        let mut bad = words;
        bad[idx] = 0xbf8c_0171;
        let e = lower_pixel_aot(&bad, &o, 0, limits).unwrap_err();
        assert!(e.to_string().contains(why), "{e}");
    }
    words[7] = 0xf080_0f08;
    assert!(
        lower_pixel_aot(&words, &o, 0, limits)
            .unwrap_err()
            .to_string()
            .contains("derivative")
    );
}
#[test]
fn pixel_index_and_skipped_younger_issue() {
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let mut words = vec![
        0x7e14_0f02,
        0x3414_1482,
        0xdc30_8000,
        0x0400_000a,
        WAIT,
        COLOR,
        0x0404_0404,
        END,
    ];
    let p = lower_pixel_aot(&words, &launch(), 0, limits).unwrap();
    assert_eq!(p.sites[0].kind, 3);
    dump("column", &p);
    words.splice(
        4..5,
        [
            0xbf07_8000,
            0xbf85_0002,
            0xdc30_8000,
            0x0500_000a,
            0xbf8c_3f71,
            0x7e0c_0304,
            WAIT,
        ],
    );
    let error = lower_pixel_aot(&words, &launch(), 0, limits).unwrap_err();
    assert!(error.to_string().contains("VM completion"), "{error}");
    words[8] = WAIT;
    lower_pixel_aot(&words, &launch(), 0, limits).unwrap();

    words.drain(4..6);
    words[6] = 0xbf8c_3f71;
    lower_pixel_aot(&words, &launch(), 0, limits).expect("PIX1 ordered first load");
    for (wait, use_word) in [(0xbf8c_3f72, 0x7e0c_0304), (0xbf8c_3f71, 0x7e0c_0305)] {
        words[6] = wait;
        words[7] = use_word;
        let error = lower_pixel_aot(&words, &launch(), 0, limits).unwrap_err();
        assert!(error.to_string().contains("VM completion"), "{error}");
    }
}

#[test]
fn reject_unproved_paths() {
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let pending = [
        READ[0],
        READ[1],
        0xbf07_8000,
        0xbf85_fffc,
        WAIT,
        COLOR,
        0x0203_0302,
        END,
    ];
    let e = lower_pixel_aot(&pending, &launch(), 0, limits).unwrap_err();
    assert!(e.to_string().contains("pending scalar overwrite"), "{e}");
    let branch = [
        0xbf07_8000,
        0xbf85_0001,
        0x7e08_02f2,
        COLOR,
        0x0404_0404,
        END,
    ];
    let e = lower_pixel_aot(&branch, &launch(), 0, LIMITS).unwrap_err();
    assert!(e.to_string().contains("undefined"), "{e}");
    let peer = [0x7e14_02fa, 0xff00_b102, COLOR, 0x0a0a_0a0a, END];
    let e = lower_pixel_aot(&peer, &launch(), 0, LIMITS).unwrap_err();
    assert!(e.to_string().contains("PIX1 unsupported"), "{e}");
    let late = [COLOR, 0x0203_0302, READ[0], READ[1], WAIT, END];
    let e = lower_pixel_aot(&late, &launch(), 0, limits).unwrap_err();
    assert!(e.to_string().contains("final color sequence"), "{e}");
}

#[test]
fn cube_array_depth() {
    let mut o = launch();
    o.user_sgprs = 32;
    let limits = PixelLimits { slots: 4, ..LIMITS };
    let mut words = [
        0x7e00_02f0,
        0x7e02_02f0,
        0x7e04_0280,
        0xf09c_0118,
        0x0040_0400,
        WAIT,
        0xf09c_0228,
        0x00a3_0500,
        WAIT,
        0xbe94_03ff,
        0x0800_2092,
        0xf0bc_0108,
        0x00a6_0600,
        WAIT,
        0xf09c_0818,
        0x0040_0700,
        WAIT,
        COLOR,
        0x0706_0504,
        END,
    ];
    let dynamic = lower_pixel_aot(&words, &o, 0, limits).expect("PIX1 mixed dynamic");
    assert!(dynamic.exact_slots.is_empty());
    assert_eq!(dynamic.slot_views, [3, 5, 257, 3]);
    dump("three_dynamic", &dynamic);
    let direct = limits
        .lower_exact(&words, &o, 0)
        .expect("PIX1 mixed direct");
    assert_eq!(direct.limits.slots, 3);
    assert_eq!(direct.exact_slots, [0, 1, 2, 0]);
    assert_eq!(direct.slot_views, [3, 5, 257]);
    for p in [&dynamic, &direct] {
        p.require_views(&[3, 5, 257]).unwrap();
        assert!(p.require_views(&[3, 5, 1]).is_err());
        p.require_comparison(true, true).unwrap();
        assert!(p.require_comparison(true, false).is_err());
    }
    dump("three_exact", &direct);
    let short = PixelLimits { slots: 2, ..limits };
    let err = lower_pixel_aot(&words, &o, 0, short).unwrap_err();
    assert!(err.to_string().contains("view capacity"));
    let err = short.lower_exact(&words, &o, 0).unwrap_err();
    assert!(err.to_string().contains("exact slot capacity"));
    words[7] = 0x0040_0500;
    let crossed = limits.lower_exact(&words, &o, 0).unwrap();
    assert_eq!(crossed.exact_slots, [0, 1, 2, 0]);
    words[11] |= 5 << 3;
    let err = limits.lower_exact(&words, &o, 0).unwrap_err();
    assert!(err.to_string().contains("image view"));
}

#[test]
fn signed_byte_cube_array() {
    let mut o = launch();
    o.user_sgprs = 32;
    let limits = PixelLimits {
        slots: 2,
        ranges: 1,
        ..LIMITS
    };
    let words = [
        0x7e00_02f0,
        0x7e02_02f0,
        0x7e04_0280,
        0xe024_0001,
        0x1c06_0600,
        WAIT,
        0x7e0c_0b06,
        0xf09c_0118,
        0x0040_0400,
        WAIT,
        0xf09c_0228,
        0x00a3_0500,
        WAIT,
        COLOR,
        0x0006_0504,
        END,
    ];
    let p = limits.lower_exact(&words, &o, 0).expect("PIX1 typed byte");
    assert_eq!(p.sites.len(), 3);
    assert_eq!(p.sites[0].kind, 2);
    assert_eq!(p.exact_slots, [0, 1]);
    assert_eq!(p.slot_views, [3, 5]);
    assert_eq!(p.uses.len(), 2);
    for (i, u) in p.uses.iter().enumerate() {
        assert_eq!((u.id, u.site), (i as u32 + 1, i as u32 + 2));
        assert_eq!((u.opcode, u.dim, u.dmask), (39, p.slot_views[i], 1 << i));
    }
    dump("typed_byte", &p);
}
