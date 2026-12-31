use relift_gpu_amdgpu::lower::{
    CheckedPixel, CheckedSlice, Options, Stage, lower_pixel_checked_descriptors,
    lower_pixel_checked_images,
};
use relift_gpu_nv::spirv::op;

#[path = "checkeddesc/views.rs"]
mod views;

const LOAD: [u32; 3] = [0xf410_0200, 0xfa00_0000, 0xbf8c_c07f];
const START: [u32; 2] = [0xbe9e_047e, 0xbefe_0a7e];
const EXPLICIT: [u32; 3] = [0xf09c_0f08, 0x0082_0402, 0xbf8c_0000];
const IMPLICIT: [u32; 3] = [0xf080_0f08, 0x0082_0802, 0xbf8c_0000];
const SECOND: [u32; 3] = [0xf40c_0200, 0xfa00_0040, 0xbf8c_c07f];
const END: [u32; 5] = [
    0xbefe_041e,
    0x7e18_0214,
    0xf800_180f,
    0x0b0c_0a04,
    0xbf81_0000,
];

fn options() -> Options {
    let mut o = Options::graphics(Stage::Pixel, 2, 0x302);
    o.ps_live_inputs = Some(0x300);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.wave64 = true;
    o.color_format = 9;
    o.combined_sampler = true;
    o
}

fn program(middle: &[u32]) -> Vec<u32> {
    [&LOAD[..], &START, &EXPLICIT, middle, &IMPLICIT, &END].concat()
}

fn capture(name: &str, pixel: &CheckedPixel, expected: &[u16]) {
    let mut body = &pixel.module[5..];
    let mut ops = Vec::new();
    while let Some(&word) = body.first() {
        if expected.contains(&(word as u16)) {
            ops.push(word as u16);
        }
        body = &body[(word >> 16) as usize..];
    }
    assert_eq!(ops, expected);
    if let Some(dir) = std::env::var_os("CHECKED_IMAGE_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = pixel
            .module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn contiguous_descriptors() {
    for (name, middle) in [("same", &[][..]), ("two", &SECOND[..])] {
        let code = program(middle);
        let o = options();
        let err = lower_pixel_checked_images(&code, &o, &[], &[[0, 8]; 2]).unwrap_err();
        assert!(err.to_string().contains("descriptor from checked read"));
        let pixel = lower_pixel_checked_descriptors(&code, &o).expect("checked contiguous pair");
        let reload = !middle.is_empty();
        assert_eq!(pixel.sites.len(), if reload { 2 } else { 1 });
        assert_eq!(pixel.descriptors.len(), 2);
        for (k, d) in pixel.descriptors.iter().enumerate() {
            assert_eq!(d.node, [4, if reload { 8 } else { 6 }][k]);
            assert_eq!(d.binding, 3 + k as u32);
            assert_eq!(
                d.image,
                CheckedSlice {
                    site: u32::from(reload && k == 1),
                    first: 0
                }
            );
            assert_eq!(d.sampler, Some(CheckedSlice { site: 0, first: 8 }));
        }
        capture(
            name,
            &pixel,
            &[op::IMAGE_SAMPLE_EXPLICIT_LOD, op::IMAGE_SAMPLE_IMPLICIT_LOD],
        );
    }
}

#[test]
fn uniform_bypass() {
    let mut end = END;
    end[3] = 0x070c_0504;
    let first = [IMPLICIT[0], EXPLICIT[1], IMPLICIT[2]];
    for (name, branch) in [("dead", 0xbf84_0003), ("live", 0xbf85_0003)] {
        let code = [
            &LOAD[..],
            &START,
            &first,
            &SECOND,
            &[0xbf06_8000, branch],
            &IMPLICIT,
            &end,
        ]
        .concat();
        let pixel =
            lower_pixel_checked_descriptors(&code, &options()).expect("uniform descriptor branch");
        assert_eq!(pixel.descriptors[1].node, 10);
        capture(name, &pixel, &[op::IMAGE_SAMPLE_IMPLICIT_LOD; 2]);
    }
}

#[test]
fn slices_inside_one_load() {
    let mut code = program(&[]);
    code[0] = 0xf410_0100;
    let move_word = code.iter_mut().find(|word| **word == END[1]).unwrap();
    *move_word = 0x7e18_0204;
    let pixel = lower_pixel_checked_descriptors(&code, &options()).unwrap();
    assert_eq!(pixel.descriptors[0].image.first, 4);
    assert_eq!(pixel.descriptors[0].sampler.unwrap().first, 12);
}

#[test]
fn checked_fetch_uses_no_sampler() {
    let zero = [0x7e04_0280, 0x7e06_0280];
    let gather = [0xf100_0108, 0x0082_0402, 0xbf8c_0000];
    let fetch = [0xf000_0f08, 0x0002_0802, 0xbf8c_0000];
    let code = [&LOAD[..], &START, &zero, &gather, &fetch, &END].concat();
    let pixel = lower_pixel_checked_descriptors(&code, &options()).expect("samplerless image");
    assert_eq!(pixel.descriptors[0].node, 6);
    assert_eq!(pixel.descriptors[1].node, 8);
    assert_eq!(pixel.descriptors[1].sampler, None);
    capture("fetch", &pixel, &[op::IMAGE_GATHER, op::IMAGE_FETCH]);
}

fn exits(module: &[u32]) -> usize {
    let mut body = &module[5..];
    let mut count = 0;
    while let Some(&word) = body.first() {
        count += usize::from(word as u16 == op::KILL);
        body = &body[(word >> 16) as usize..];
    }
    count
}

#[test]
fn checked_descriptor_exit_budget() {
    for n in [8, 32, 40, 128] {
        let code = program(&EXPLICIT.repeat(n - 2));
        let pixel = lower_pixel_checked_descriptors(&code, &options()).unwrap();
        assert_eq!(pixel.descriptors.len(), n);
        let mut ops = vec![op::IMAGE_SAMPLE_EXPLICIT_LOD; n - 1];
        ops.push(op::IMAGE_SAMPLE_IMPLICIT_LOD);
        capture(&format!("group{n}"), &pixel, &ops);
        let total = exits(&pixel.module);
        println!("images={n} total exits={total}");
        assert_eq!(total, 2, "checked descriptor exit budget: {n}");
    }
}

#[test]
fn descriptor_group_boundaries() {
    let lower = |words: &[u32]| lower_pixel_checked_descriptors(words, &options()).unwrap();
    let alu = lower(&program(&[0x3614_0f02]));
    assert_eq!(exits(&alu.module), 2);
    assert_eq!(exits(&lower(&program(&SECOND)).module), 4);
    let mut code = [&LOAD[..], &START].concat();
    code.extend([0xf40c_0800, SECOND[1]]);
    code.extend(EXPLICIT);
    code.extend([IMPLICIT[0], 0x0088_0802, IMPLICIT[2]]);
    code.extend(END);
    let pixel = lower(&code);
    assert_eq!(pixel.descriptors[1].image.site, 1);
    assert_eq!(exits(&pixel.module), 4);
    code[9] = 0xbf8c_3f70;
    assert!(lower_pixel_checked_descriptors(&code, &options()).is_err());
    let masked = program(&[0x7c22_0f02]);
    assert!(lower_pixel_checked_descriptors(&masked, &options()).is_err());
}

#[test]
fn image_versions_at_use() {
    let edit = [0xbe8f_0380];
    let branch = [0xbf06_8000, 0xbf84_0001, edit[0]];
    let init = [0xbe9a_0385];
    let latch = [edit[0], 0x809a_811a, 0xbf07_821a, 0xbf85_fff6];
    for (name, before, middle, after) in [
        ("reuse", &edit[..], &edit[..], &edit[..]),
        ("arm", &[][..], &branch[..], &[][..]),
        ("turn", &[][..], &init[..], &latch[..]),
    ] {
        let code = [
            before, &LOAD, &START, &EXPLICIT, middle, &SECOND, &IMPLICIT, after, &END,
        ]
        .concat();
        let pixel = lower_pixel_checked_descriptors(&code, &options()).expect("image defined anew");
        assert_eq!(pixel.descriptors[0].image.site, 0);
        assert_eq!(pixel.descriptors[1].image.site, 1);
        assert_eq!(pixel.descriptors[0].node, 4 + before.len());
        assert_eq!(pixel.descriptors[1].node, 8 + before.len() + middle.len());
        capture(
            name,
            &pixel,
            &[op::IMAGE_SAMPLE_EXPLICIT_LOD, op::IMAGE_SAMPLE_IMPLICIT_LOD],
        );
    }
}

#[test]
fn reaching_image_word_refuses() {
    let refuse = |code: &[u32]| {
        let err = lower_pixel_checked_descriptors(code, &options()).unwrap_err();
        assert!(
            err.to_string().contains("image descriptor clobber"),
            "{err}"
        );
    };
    for word in 8..16 {
        let edit = 0xbe80_0380 | (word << 16);
        refuse(&program(&[0xbf06_8000, 0xbf84_0001, edit]));
        let latch = [edit, 0x809a_811a, 0xbf07_821a, 0xbf85_fff9];
        let code = [
            &LOAD[..],
            &START,
            &EXPLICIT,
            &[0xbe9a_0385],
            &IMPLICIT,
            &latch,
            &END,
        ]
        .concat();
        refuse(&code);
    }
    let mut late = SECOND;
    late[1] = LOAD[1];
    late[2] = 0xbf8c_c17f;
    let code = program(&[&[0xbe88_0380][..], &late].concat());
    let err = lower_pixel_checked_descriptors(&code, &options()).unwrap_err();
    assert!(err.to_string().contains("LGKM"), "{err}");
    let fork = [0xbf06_8000, 0xbf84_0003, LOAD[0], LOAD[1], LOAD[2]];
    let err = lower_pixel_checked_descriptors(&program(&fork), &options()).unwrap_err();
    assert!(err.to_string().contains("selected image"), "{err}");
}

#[test]
fn sampler_versions_at_use() {
    for reg in 16..20 {
        let edit = [0xbe80_0380 | (reg << 16)];
        let reload = [0xf408_0400, 0xfa00_0040, LOAD[2]];
        let code = [
            &edit[..],
            &LOAD,
            &START,
            &EXPLICIT,
            &edit,
            &reload,
            &IMPLICIT,
            &edit,
            &END,
        ]
        .concat();
        let pixel =
            lower_pixel_checked_descriptors(&code, &options()).expect("sampler defined anew");
        assert_eq!(pixel.descriptors[0].sampler.unwrap().site, 0);
        assert_eq!(pixel.descriptors[1].sampler.unwrap().site, 1);
        let err = lower_pixel_checked_descriptors(&program(&edit), &options()).unwrap_err();
        assert!(err.to_string().contains("sampler descriptor clobber"));
    }
}

#[test]
fn descriptor_near_misses() {
    for (edit, reason) in [
        (
            &[0xf400_0200, 0xfa00_0040, 0xbf8c_c07f][..],
            "spliced image",
        ),
        (&[0xf400_0400, 0xfa00_0040, 0xbf8c_c07f], "spliced sampler"),
        (&[0xbe90_0380], "computed sampler descriptor clobber"),
        (&[0xbe88_0380], "computed image descriptor clobber"),
        (
            &[0xbf06_8000, 0xbf84_0003, SECOND[0], SECOND[1], SECOND[2]],
            "selected image",
        ),
    ] {
        let err = lower_pixel_checked_descriptors(&program(edit), &options()).unwrap_err();
        assert!(err.to_string().contains(reason), "{err}");
    }
    let mut code = program(&[]);
    code[2] = 0xbf80_0000;
    assert!(lower_pixel_checked_descriptors(&code, &options()).is_err());
}
