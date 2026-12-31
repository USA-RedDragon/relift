use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const WAIT: u32 = 0xbf8c_0000;
const SAMPLE: [u32; 4] = [0xf09c_0f08, 0x0082_0400, WAIT, 0x0610_1104];
const END: [u32; 3] = [0xf800_180f, 0x0706_0508, 0xbf81_0000];
const LIMITS: PixelLimits = PixelLimits {
    ranges: 1,
    slots: MAX,
    fuel: 8,
};
const MAX: u32 = 128;

fn launch() -> Options {
    Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 3, 0x302)
    }
}

fn program(slots: u32) -> Vec<u32> {
    let mut words = vec![
        0xf40c_0200,
        0x0400_0000,
        0xf408_0400,
        0x0400_0020,
        WAIT,
        0x7e00_02f0,
        0x7e02_02f0,
        0x7e10_0280,
    ];
    for i in 0..slots {
        if i != 0 {
            words.push(0x8088_8108);
        }
        words.extend(SAMPLE);
    }
    words.extend(SAMPLE);
    words.extend(END);
    words
}

fn inspect(slots: u32, module: &PixelAot) {
    assert_eq!(module.limits.slots, slots);
    assert_eq!(
        module.exact_slots,
        (0..slots).chain([slots - 1]).collect::<Vec<_>>()
    );
    assert_eq!(module.slot_views, vec![1; slots as usize]);
    assert_eq!(module.uses.len(), slots as usize + 1);
    for (i, u) in module.uses.iter().enumerate() {
        assert_eq!(u.id, i as u32 + 1);
        assert_eq!((u.opcode, u.dim, u.dmask), (39, 1, 15));
        assert!(u.sampler_sgpr.is_some());
    }
    let mut ops = &module.fragment[5..];
    let mut bindings = Vec::new();
    let mut samples = 0;
    while !ops.is_empty() {
        let (op, next) = ops.split_at((ops[0] >> 16) as usize);
        match op[0] & 65535 {
            71 if op[2] == 33 => bindings.push(op[3]),
            88 => samples += 1,
            251 => panic!("switch in direct-slot module"),
            _ => (),
        }
        ops = next;
    }
    let mut expected = vec![0, 1, 7, 137];
    expected.extend((0..slots).map(|i| 3 + i + u32::from(i >= 4)));
    expected.sort_unstable();
    bindings.sort_unstable();
    assert_eq!(bindings, expected);
    assert_eq!(samples, slots + 1);
    if let Some(dir) = std::env::var_os("PIXSLOTS_DIR") {
        let bytes: Vec<_> = module
            .fragment
            .iter()
            .flat_map(|x| x.to_le_bytes())
            .collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("slots{slots}.spv")),
            &bytes,
        )
        .unwrap();
    }
}

#[test]
fn exact_bindings() {
    for slots in [1, 16, 17, 32, 61, 64, 65, 80, 96, 112, 127, 128] {
        let module = LIMITS
            .lower_exact(&program(slots), &launch(), 0)
            .expect("PIX1 direct slot class");
        inspect(slots, &module);
    }
}

#[test]
fn long_alias_run() {
    let mut words = program(1);
    words.splice(8..8, SAMPLE.into_iter().cycle().take(127 * SAMPLE.len()));
    let module = LIMITS.lower_exact(&words, &launch(), 0).unwrap();
    assert_eq!(module.exact_slots, vec![0; 129]);
    if let Some(dir) = std::env::var_os("PIXSLOTS_DIR") {
        let bytes: Vec<_> = module
            .fragment
            .iter()
            .flat_map(|x| x.to_le_bytes())
            .collect();
        let path = std::path::PathBuf::from(dir).join("alias.spv");
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
    let mut ops = &module.fragment[5..];
    let mut kills = 0;
    let mut samples = 0;
    while !ops.is_empty() {
        let (op, next) = ops.split_at((ops[0] >> 16) as usize);
        match op[0] & 65535 {
            88 => samples += 1,
            252 => kills += 1,
            _ => (),
        }
        ops = next;
    }
    assert_eq!(samples, 129);
    assert!(kills <= 6, "PIX1 per-read exits: {kills}");
    for index in [0, 64, 128] {
        let mut missing = words.clone();
        missing[8 + index * SAMPLE.len() + 2] = 0xbf80_0000;
        let err = LIMITS.lower_exact(&missing, &launch(), 0).unwrap_err();
        assert!(err.to_string().contains("VM completion"), "{err}");
    }
}

#[test]
fn exact_bounds() {
    for (count, cap, why) in [
        (MAX + 1, MAX, "PIX1 exact slot capacity"),
        (17, 16, "PIX1 exact slot capacity"),
        (1, MAX + 1, "PIX1 limits"),
    ] {
        let limits = PixelLimits {
            slots: cap,
            ..LIMITS
        };
        let err = limits
            .lower_exact(&program(count), &launch(), 0)
            .unwrap_err();
        assert!(err.to_string().contains(why), "{err}");
    }
    let err = lower_pixel_aot(&program(17), &launch(), 0, LIMITS).unwrap_err();
    assert!(err.to_string().contains("PIX1 limits"));
}

#[test]
fn changed_word_splits_slot() {
    for r in 8..20u32 {
        let mut words = program(1);
        words.insert(12, 0x8080_8100 | (r << 16) | r);
        let p = LIMITS.lower_exact(&words, &launch(), 0).unwrap();
        assert_eq!(p.exact_slots, [0, 1], "s{r}");
    }
}

#[test]
fn invariant_and_carried_sources() {
    for (change, expected) in [(0x8087_8107, [0, 0]), (0x8088_8108, [0, 1])] {
        let mut words = program(1);
        words.splice(16..16, [change, 0x8086_8106, 0xbf07_8206, 0xbf85_fff4]);
        words.splice(8..8, [0xbe86_0384, 0xbe87_0384]);
        let p = LIMITS.lower_exact(&words, &launch(), 0).unwrap();
        assert_eq!(p.exact_slots, expected);
    }
}

#[test]
fn conditional_descriptor_edit() {
    for (dst, expected) in [(6u32, [0, 0]), (9, [0, 1])] {
        let mut words = program(1);
        words.splice(12..12, [0xbf07_8002, 0xbf85_0001, 0xbe80_0384 | dst << 16]);
        let p = LIMITS.lower_exact(&words, &launch(), 0).unwrap();
        assert_eq!(p.exact_slots, expected);
    }
}
