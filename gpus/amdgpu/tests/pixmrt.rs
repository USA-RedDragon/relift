use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const END: u32 = 0xbf81_0000;
const HALF: u32 = 0x7e08_02f0;
const MIX: u32 = 0x149;
const SETUP: [u32; 5] = [HALF, 0x7e0a_02ff, 0x3c00_3800, 0x7e0c_02ff, 0x4000_bc00];
const OUTPUTS: [u32; 9] = [
    0xf800_0081,
    4,
    0xf800_1021,
    3,
    0xf800_041f,
    0x0605,
    0xf800_080f,
    0x0204_0302,
    END,
];

fn compile(words: &[u32], color_format: u32) -> Result<PixelAot, String> {
    let launch = Options {
        color_format,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        wave64: true,
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    };
    let limits = PixelLimits {
        ranges: 0,
        slots: 0,
        fuel: 1,
    };
    lower_pixel_aot(words, &launch, 0, limits).map_err(|e| e.to_string())
}

fn dump(name: &str, p: &PixelAot) {
    if let Some(dir) = std::env::var_os("PIXMRT_DIR") {
        let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            &bytes,
        )
        .unwrap();
    }
}

#[test]
fn mixed_depth_and_color() {
    let p = compile(&[&SETUP[..], &OUTPUTS].concat(), MIX).expect("PIX1 mixed exports");
    assert_eq!(p.shader_mask, 0x1ff, "PIX1 location-ordered channels");
    dump("mixed", &p);
}

#[test]
fn requirements_by_location() {
    let p = compile(&[HALF, 0xf800_1881, 4, END], 0).unwrap();
    assert_eq!((p.color_format, p.depth_format, p.shader_mask), (0, 1, 0));
    dump("depth", &p);
    for n in 1..=8 {
        let mut words = Vec::new();
        let mut format = 0;
        for i in (0..n).rev() {
            let vm = u32::from(i + 1 == n) << 12;
            let done = u32::from(i == 0) << 11;
            words.extend([0xf800_0001 | vm | done | (i << 4), 2]);
            format |= 1 << (4 * i);
        }
        words.push(END);
        let p = compile(&words, format).unwrap();
        assert_eq!(
            (p.color_format, p.depth_format, p.shader_mask),
            (format, 0, format)
        );
    }
    let mut words = [&SETUP[..], &OUTPUTS].concat();
    words[9] = 0xf800_0413;
    words[10] = 0xff05;
    let p = compile(&words, MIX).unwrap();
    assert_eq!(
        (p.color_format, p.depth_format, p.shader_mask),
        (MIX, 1, 0x13f)
    );
}

#[test]
fn retirement_and_exhaustion_precede_all_exports() {
    let mut words = SETUP.to_vec();
    words.extend([
        0xbe9e_047e,
        0xbefe_0a7e,
        0x7c02_04f2,
        0x8a9e_6a1e,
        0xbf84_000a,
        0xbefe_041e,
    ]);
    words.extend(OUTPUTS);
    words.extend([0xf800_1890, 0, END]);
    dump("retire", &compile(&words, MIX).unwrap());
    let mut words = SETUP.to_vec();
    words.extend([
        0xbe86_0384,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
    ]);
    words.extend(OUTPUTS);
    dump("fault", &compile(&words, MIX).unwrap());
}

#[test]
fn column_fault_before_export() {
    let mut words = SETUP.to_vec();
    words.extend([
        0x7e14_0f02,
        0x3414_1482,
        0xdc30_8000,
        0x0700_000a,
        0xbf8c_0000,
    ]);
    let mut tail = OUTPUTS;
    tail[3] = 7;
    words.extend(tail);
    let launch = Options {
        color_format: MIX,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    };
    let limits = PixelLimits {
        ranges: 1,
        slots: 0,
        fuel: 1,
    };
    let p = lower_pixel_aot(&words, &launch, 0, limits).unwrap();
    dump("column", &p);
    words.splice(14..14, WAIT_MOVE);
    let p = lower_pixel_aot(&words, &launch, 0, limits).unwrap();
    dump("gap-column", &p);
}

fn reject(words: &[u32], format: u32, reason: &str) {
    let error = compile(words, format).unwrap_err();
    assert!(error.contains(reason), "{error}: expected {reason}");
}

#[test]
fn every_slot_on_every_path() {
    let tail = [0xf800_1001, 2, 0xf800_0811, 4, END];
    let mut p = vec![0xbf07_8000, 0xbf85_0001, HALF];
    p.extend(tail);
    reject(&p, 0x11, "undefined");
    p[1] = 0xbf85_0003;
    reject(&p, 0x11, "control enters export");
    let mut words = [&SETUP[..], &OUTPUTS].concat();
    words.drain(9..11);
    reject(&words, MIX, "MRT export count");
    reject(&words, 0x109, "MRT export count");
    let words = [&SETUP[..], &OUTPUTS].concat();
    reject(&words, 0x109, "SPI_SHADER_COL_FORMAT");
    reject(&words, 0x129, "SPI_SHADER_COL_FORMAT");
    for (index, value, why) in [
        (0, 0xf800_0082, "stencil"),
        (0, 0xf800_0084, "sample mask"),
        (0, 0xf800_0481, "uncompressed"),
        (0, 0xf800_1081, "MRTZ order"),
        (1, 2, "unbounded MRTZ"),
        (2, 0xf800_1821, "MRTZ order"),
        (2, 0xf800_1023, "channel mask"),
        (4, 0xf800_001f, "COMPR"),
        (4, 0xf800_0021, "repeated"),
        (4, 0xf800_0081, "MRTZ repeated"),
        (4, 0xf800_0090, "final color"),
        (5, 0xff05, "undefined"),
        (6, 0xf800_000f, "MRTZ order"),
    ] {
        let mut output = OUTPUTS;
        output[index] = value;
        reject(&[&SETUP[..], &output].concat(), MIX, why);
    }
}

fn disabled_exit(compare: u32, export: u32) -> Vec<u32> {
    let mut words = SETUP.to_vec();
    words.extend([
        0xbe9e_047e,
        0xbefe_0a7e,
        compare,
        0x8a9e_6a1e,
        0xbf84_000a,
        0xbefe_041e,
    ]);
    words.extend(OUTPUTS);
    words.extend([0xbefe_0480, export, 0, END]);
    words
}

#[test]
fn disabled_outputs_only_on_empty_exit() {
    for (name, compare) in [
        ("all", 0x7c02_0480),
        ("some", 0x7c02_04f2),
        ("none", 0x7c02_08f2),
    ] {
        let p =
            compile(&disabled_exit(compare, 0xf800_1880), MIX).expect("PIX1 cleared depth exit");
        assert_eq!(
            (p.shader_mask, p.depth_format, p.color_format),
            (0x1ff, 1, MIX)
        );
        dump(name, &p);
        for target in [0xf800_1800, 0xf800_1c00, 0xf800_1890] {
            let equivalent = compile(&disabled_exit(compare, target), MIX).unwrap();
            assert_eq!(p.fragment, equivalent.fragment);
        }
    }
}

#[test]
fn disabled_is_not_a_second_export_run() {
    let mut after = [&SETUP[..], &OUTPUTS].concat();
    after.pop();
    after.extend([0xf800_1c00, 0, END]);
    reject(&after, MIX, "disabled export after DONE");
    reject(&[0xf800_1890, 0, END], 0, "final color sequence");
    for export in [
        0xf800_0880,
        0xf800_1080,
        0xf800_1881,
        0xf800_1c80,
        0xf800_1810,
    ] {
        reject(&disabled_exit(0x7c02_04f2, export), MIX, "quiet target");
    }
    let good = disabled_exit(0x7c02_04f2, 0xf800_1880);
    for (index, word, why) in [
        (9, 0xbf84_000b, "quiet target"),
        (9, 0xbf85_000a, "exit condition"),
        (20, 0xbefe_0380, "quiet target"),
        (20, 0xbefe_0481, "quiet target"),
    ] {
        let mut altered = good.clone();
        altered[index] = word;
        reject(&altered, MIX, why);
    }
    let mut repeated = good;
    repeated.splice(23..23, [0xf800_1880, 0]);
    reject(&repeated, MIX, "quiet target");
}

const WAIT_MOVE: [u32; 2] = [0xbf8c_0000, 0x7e06_0302];

#[test]
fn interleaved_exports() {
    let mut words = disabled_exit(0x7c02_04f2, 0xf800_1880);
    words[9] = 0xbf84_000c;
    words.splice(15..15, WAIT_MOVE);
    let p = compile(&words, MIX).expect("PIX1 wait and move between exports");
    assert_eq!((p.shader_mask, p.depth_format), (0x1ff, 1));
    dump("gap-retire", &p);
    let mut words = [&SETUP[..], &OUTPUTS].concat();
    words.insert(7, WAIT_MOVE[0]);
    let p = compile(&words, MIX).unwrap();
    dump("gap-wait", &p);
    let mut words = [&SETUP[..], &OUTPUTS].concat();
    words.splice(9..9, [WAIT_MOVE[0], 0x7e06_02ff, 0x3f00_0000]);
    dump("gap-literal", &compile(&words, MIX).unwrap());
}

#[test]
fn export_gap_does_not_authorize_effects() {
    let pair = [0xf800_1001, 3, 0xf800_0811, 3, END];
    let with = |middle: &[u32]| [&pair[..2], middle, &pair[2..]].concat();
    for gap in [
        &[WAIT_MOVE[1]][..],
        &[0xbf8c_0010, WAIT_MOVE[1]],
        &[WAIT_MOVE[0], 0xbefe_0480],
        &[WAIT_MOVE[0], 0xdc30_8000, 0x0700_0002],
        &[WAIT_MOVE[0], 0xbf82_0000],
    ] {
        reject(&with(gap), 0x11, "final color sequence");
    }
    reject(&with(&[WAIT_MOVE[0], 0x7e06_03fe]), 0x11, "undefined");
    let mut branch = vec![0xbf07_8000, 0xbf85_0002];
    branch.extend(with(&WAIT_MOVE));
    reject(&branch, 0x11, "control enters export");
    let mut after = pair.to_vec();
    after.insert(4, WAIT_MOVE[0]);
    reject(&after, 0x11, "final color sequence");
    let mut reset = [&SETUP[..], &OUTPUTS].concat();
    reset.insert(9, WAIT_MOVE[1]);
    reset.insert(7, WAIT_MOVE[0]);
    reject(&reset, MIX, "final color sequence");
    let mut before = with(&WAIT_MOVE);
    before[0] |= 1 << 11;
    reject(&before, 0x11, "DONE last");
}

#[test]
fn entry_reduction_across_prefetch_with_waited_exports() {
    let program = |hint: u32| {
        let mut words = SETUP.to_vec();
        words.extend([0x7c02_04f2, 0x8a9e_6a7e, hint, 0xbf84_000c, 0xbefe_041e]);
        words.extend(&OUTPUTS[..4]);
        words.extend(WAIT_MOVE);
        words.extend(&OUTPUTS[4..]);
        words.extend([0xbefe_0480, 0xf800_1880, 0, END]);
        words
    };
    let p = compile(&program(0xbfa0_0001), MIX).expect("PIX1 waited exports after capture");
    let nop = compile(&program(0xbf80_0000), MIX).unwrap();
    assert_eq!(p.fragment, nop.fragment);
    assert_eq!((p.shader_mask, p.depth_format), (0x1ff, 1));
    dump("capture-gap", &p);
}
