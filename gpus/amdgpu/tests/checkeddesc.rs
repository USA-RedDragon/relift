use relift_gpu_amdgpu::lower::{
    CheckedPixel, CheckedSlice, Options, Stage, lower_pixel_checked_descriptors,
    lower_pixel_checked_images,
};
use relift_gpu_nv::spirv::op;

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
