use relift_gpu_amdgpu::lower::{
    CheckedBuffer, CheckedSite, Options, Stage, lower_pixel_checked, lower_pixel_checked_buffers,
};

fn options() -> Options {
    let mut o = Options::graphics(Stage::Pixel, 8, 0x302);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.wave64 = true;
    o.color_format = 9;
    o
}

fn program(op: u32, operands: u32) -> Vec<u32> {
    vec![
        0xf408_0300,
        0xfa00_0020,
        0xbf8c_c07f,
        0x7e0c_0202,
        0x7e0e_0203,
        op,
        operands,
        0xbf8c_0000,
        0xf400_0400,
        0xfa00_0040,
        0xbf8c_c07f,
        0x7e10_0210,
        0xf800_180f,
        0x0804_0404,
        0xbf81_0000,
    ]
}

#[test]
fn checked_buffer_pixels() {
    for (name, op, operands, kind, end) in [
        ("indexed", 0xe030_2000, 0x8003_0406, 0, 4),
        ("formatted", 0xe000_2000, 0x8003_0406, 2, 0),
        ("typed", 0xe8b0_2000, 0x8003_0406, 3, 4),
        ("offset", 0xe030_1004, 0x8003_0406, 0, 0),
        ("launch", 0xe030_3000, 0x8001_0406, 0, 0),
        ("scalar", 0xe030_0004, 0x0203_0406, 0, 0),
        ("pair", 0xe034_1000, 0x8003_0406, 0, 0),
    ] {
        let mut words = program(op, operands);
        if name == "pair" {
            words[13] = 0x0804_0504;
        }
        let (module, sites, recipes) = lower_pixel_checked_buffers(&words, &options())
            .unwrap_or_else(|e| panic!("{name}: {e}"));
        assert_eq!(
            sites,
            [
                CheckedSite {
                    root: 0,
                    offset: 32,
                    words: 4
                },
                CheckedSite {
                    root: 0,
                    offset: 64,
                    words: 1
                }
            ]
        );
        assert_eq!(
            recipes,
            [CheckedBuffer {
                site: 4,
                descriptor: if name == "launch" { 4 } else { 12 },
                source: (name != "launch").then_some((0, 0)),
                kind,
                end
            }]
        );
        assert!(
            module
                .windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [33, 134])
        );
        if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
            let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
            let bytes = module
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
    }
}

#[test]
fn checked_buffer_forms() {
    for op in 8..=15 {
        let words = program(0xe000_0000 | op << 18, 0x8003_0406);
        lower_pixel_checked_buffers(&words, &options()).expect("raw width");
    }
    for count in 0..4 {
        for op in [0xe000_2000 | count << 18, 0xe8b0_2000 | count << 16] {
            lower_pixel_checked_buffers(&program(op, 0x8003_0406), &options())
                .expect("format components");
        }
    }
    let mut words = program(0xe030_2004, 0x8004_0406);
    words[0] = 0xf40c_0300;
    words[8] = 0xf400_0500;
    words[11] = 0x7e10_0214;
    let (_, _, recipes) = lower_pixel_checked_buffers(&words, &options()).expect("second tuple");
    assert_eq!(recipes[0].source, Some((0, 4)));
    assert_eq!(recipes[0].end, 8);
}

#[test]
fn checked_buffer_refusals() {
    let words = program(0xe030_2000, 0x8003_0406);
    let err = lower_pixel_checked(&words, &options()).unwrap_err();
    assert!(
        err.to_string()
            .contains("checked buffer directory required")
    );
    let mut full = words.clone();
    full.splice(5..5, words[5..8].repeat(16));
    let err = lower_pixel_checked_buffers(&full, &options()).unwrap_err();
    assert!(err.to_string().contains("checked buffer slot limit"));
    for (k, bad, why) in [
        (0, 0xf400_0300, "split descriptor"),
        (2, 0xbf80_0000, "pending descriptor"),
        (3, 0xbf84_0001, "after control"),
        (3, 0xbe8c_0380, "modified descriptor"),
        (5, 0xe000_3000, "formatted address"),
        (5, 0xe800_2000, "typed format"),
        (5, 0xe070_0000, "visible effect"),
        (6, 0x8005_0406, "unavailable descriptor"),
        (6, 0x8003_041f, "undefined or wave-dependent operand"),
        (6, 0x8083_0406, "cache, LDS or TFE"),
        (7, 0xbf8c_0001, "VM completion"),
    ] {
        let mut p = words.clone();
        p[k] = bad;
        let e = lower_pixel_checked_buffers(&p, &options())
            .unwrap_err()
            .to_string();
        assert!(e.contains(why), "{bad:x} expected {why}: {e}");
    }
}

#[test]
fn checked_buffer_identity() {
    let mut words = program(0xe030_2000, 0x8003_0406);
    words.splice(5..8, [0x7e08_0202]);
    let (module, sites) = lower_pixel_checked(&words, &options()).unwrap();
    let (other, reads, recipes) = lower_pixel_checked_buffers(&words, &options()).unwrap();
    assert_eq!(module, other);
    assert_eq!(sites, reads);
    assert!(recipes.is_empty());
}

fn late_program(looped: bool) -> Vec<u32> {
    let mut words = vec![0x7e08_0280, 0x7e0c_0202];
    if looped {
        words.push(0xbe8a_0385);
    } else {
        words.extend([0xbf06_8003, 0xbf85_0008]);
    }
    words.extend([0xf408_0300, 0xfa00_0020, 0xbf8c_c07f]);
    if !looped {
        words.extend([0xbf06_8005, 0xbf85_0003]);
    }
    words.extend([0xe030_2000, 0x8003_0406, 0xbf8c_0000]);
    if looped {
        words.extend([0x808a_810a, 0xbf07_820a, 0xbf85_fff7]);
    }
    words.extend([0xf800_180f, 0x0404_0404, 0xbf81_0000]);
    words
}

#[test]
fn checked_late_pixels() {
    for (name, looped, site) in [("forward", false, 8), ("fixed", true, 5)] {
        let words = late_program(looped);
        let (module, sites, recipes) = CheckedBuffer::lower_on_demand(&words, &options())
            .unwrap_or_else(|e| panic!("{name}: {e}"));
        assert_eq!(sites.len(), 1);
        assert_eq!(recipes.len(), 1);
        let mut body = &module[5..];
        let mut exits = 0;
        while let Some(&word) = body.first() {
            exits += usize::from(word as u16 == relift_gpu_nv::spirv::op::KILL);
            body = &body[(word >> 16) as usize..];
        }
        println!("buffer={name} total exits={exits}");
        assert_eq!(exits, 2, "checked buffer exit budget: {name}");
        assert_eq!(recipes[0].site, site);
        assert_eq!(recipes[0].source, Some((0, 0)));
        assert!(lower_pixel_checked_buffers(&words, &options()).is_err());
        if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
            let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
            let bytes = module
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
    }
}

#[test]
fn checked_late_wraparound() {
    let mut words = late_program(true);
    words[2] = 0xbe8a_0380;
    let err = CheckedBuffer::lower_on_demand(&words, &options()).unwrap_err();
    assert_eq!(
        err.to_string(),
        "no lowering yet: pixel loop progress unproved"
    );
}

#[test]
fn checked_late_global() {
    let mut words = late_program(true);
    words.splice(0..0, [0x7e18_0284, 0xdc30_800c, 0x0800_000c, 0xbf8c_3f70]);
    let err = CheckedBuffer::lower_on_demand(&words, &options()).unwrap_err();
    assert_eq!(
        err.to_string(),
        "no lowering yet: pixel loop checked on-demand GLOBAL"
    );
}

#[test]
fn checked_late_refusals() {
    for (index, bad, why) in [
        (3, 0xbf85_0003, "unavailable descriptor"),
        (4, 0xf400_0300, "split descriptor"),
        (5, 0x0800_0020, "dynamic offset"),
        (6, 0xbf80_0000, "pending descriptor"),
        (7, 0xbe8c_0380, "modified descriptor"),
    ] {
        let mut words = late_program(false);
        words[index] = bad;
        let err = CheckedBuffer::lower_on_demand(&words, &options()).unwrap_err();
        assert!(err.to_string().contains(why), "{why}: {err}");
    }
    let mut words = late_program(true);
    words.splice(9..9, [0xf408_0300, 0xfa00_0040, 0xbf8c_c07f]);
    words[14] = 0xbf85_fff7;
    let err = CheckedBuffer::lower_on_demand(&words, &options()).unwrap_err();
    assert!(err.to_string().contains("changing descriptor"), "{err}");
}
