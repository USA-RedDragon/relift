use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_checked};

const READ: [u32; 6] = [
    0xf400_0100,
    0xfa00_3ffc,
    0xf400_0140,
    0xfa00_4000,
    0xbf8c_c07f,
    0x7e08_0204,
];
const END: u32 = 0xbf81_0000;
const COLOR: [u32; 2] = [0xf800_180f, 0x0302_0203];
const NULL: [u32; 2] = [0xf800_1890, 0];

fn compile(format: u32, parts: &[&[u32]]) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = format;
    let (module, sites) =
        lower_pixel_checked(&parts.concat(), &options).map_err(|e| e.to_string())?;
    assert_eq!(sites.len(), 2);
    assert_eq!((sites[0].offset, sites[1].offset), (0x3ffc, 0x4000));
    Ok(module)
}

fn capture(name: &str, format: u32, parts: &[&[u32]]) {
    let module = compile(format, parts).unwrap_or_else(|e| panic!("{name}: {e}"));
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn checked_mrt() {
    capture(
        "mrt",
        0x949,
        &[
            &[0xf800_102f, 0x0302_0203],
            &READ,
            &[0x7e0a_0205, 0xf800_041f, 0x0000_0504],
            &[0xf800_080f, 0x0203_0302, END],
        ],
    );
}

#[test]
fn checked_packed() {
    capture(
        "packed",
        4,
        &[&READ, &[0x7e0a_0205, 0xf800_1c0f, 0x0000_0405, END]],
    );
}

#[test]
fn checked_trailing() {
    capture("trailing", 9, &[&COLOR, &READ, &[0x7e04_0205, END]]);
}

#[test]
fn checked_null() {
    capture("null", 9, &[&READ, &NULL, &[END]]);
}

#[test]
fn checked_disabled() {
    capture("disabled", 9, &[&READ, &[0xbefe_0480, 0xf800_1800, 0, END]]);
    capture(
        "guarded",
        9,
        &[
            &[0x7c22_04ff, 2f32.to_bits(), 0xbf88_0009],
            &COLOR,
            &READ,
            &[END, 0xbefe_0480, 0xf800_1800, 0, END],
        ],
    );
    let bad = [0xbf06_8004, 0xbf85_0001, 0xbefe_0480, 0xf800_1800, 0, END];
    let err = compile(9, &[&READ, &bad]).unwrap_err();
    assert!(err.contains("disabled"), "{err}");
    let err = compile(9, &[&READ, &[0xbefe_0380, 0xf800_1800, 0, END]]).unwrap_err();
    assert!(err.contains("disabled"), "{err}");
}

#[test]
fn checked_split() {
    capture(
        "split",
        9,
        &[
            &READ,
            &[0xbf06_8004, 0xbf85_0003],
            &COLOR,
            &[END],
            &NULL,
            &[END],
        ],
    );
}

#[test]
fn checked_masks() {
    let restored = [0xbe86_047e, 0xbefe_0a7e, 0xbefe_0406];
    compile(9, &[&restored, &COLOR, &READ, &[END]]).unwrap();
    let err = compile(9, &[&restored[..2], &COLOR, &restored[2..], &READ, &[END]]).unwrap_err();
    assert!(err.contains("WQM export"), "{err}");
    for (middle, reason) in [
        (0xbf85_0001, "WQM join"),
        (0xbe87_0380, "undefined saved mask"),
    ] {
        let err = compile(
            9,
            &[
                &restored[..2],
                &[0xbf06_8000, middle, restored[2]],
                &COLOR,
                &READ,
                &[END],
            ],
        )
        .unwrap_err();
        assert!(err.contains(reason), "{reason}: {err}");
    }
    compile(4, &[&READ, &[0xf800_1c03, 0xffff_ff04, END]]).unwrap();
    compile(1, &[&READ, &[0xf800_1801, 0xffff_ff04, END]]).unwrap();
    let mut body = READ.to_vec();
    for target in (0..8).rev() {
        let flags = match target {
            7 => 0x1000,
            0 => 0x800,
            _ => 0,
        };
        body.extend([0xf800_0001 | flags | target << 4, 4]);
    }
    compile(0x1111_1111, &[&body, &[END]]).unwrap();
}

#[test]
fn checked_export_rejections() {
    for (format, exp, why) in [
        (9, 0xf800_1881, "depth"),
        (9, 0xf800_1882, "stencil"),
        (9, 0xf800_1884, "sample mask"),
        (9, 0xf800_1891, "null"),
        (9, 0xf800_1800, "disabled"),
        (4, 0xf800_180f, "COMPR"),
        (4, 0xf800_1c01, "channel mask"),
        (4, 0xf800_1c0f, "undefined"),
        (9, 0xf800_080f, "VM"),
        (9, 0xf800_100f, "DONE"),
        (9, 0xf800_181f, "outside format"),
        (0x99, 0xf800_180f, "count"),
    ] {
        let err = compile(format, &[&READ, &[exp, 0xffff_ff04, END]]).unwrap_err();
        assert!(err.contains(why), "{why}: {err}");
    }
    let err = compile(9, &[&READ, &COLOR, &COLOR, &[END]]).unwrap_err();
    assert!(err.contains("after DONE"), "{err}");
    let err = compile(9, &[&READ, &NULL, &[0xbf80_0000, END]]).unwrap_err();
    assert!(err.contains("null"), "{err}");
    let err = compile(
        0x99,
        &[
            &READ,
            &[0xf800_100f, 0x0202_0202, 0xf800_080f, 0x0303_0303, END],
        ],
    )
    .unwrap_err();
    assert!(err.contains("repeated"), "{err}");
    let err = compile(
        4,
        &[
            &READ,
            &[0xbf06_8004, 0xbf85_0003],
            &[0xf800_1c03, 0x0000_0004, END],
            &[0xf800_1c0f, 0x0000_0404, END],
        ],
    )
    .unwrap_err();
    assert!(err.contains("differing color masks"), "{err}");
}
