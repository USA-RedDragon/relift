use super::super::lower_pixel_images;
use super::*;
use crate::lower::{Options, Stage};

mod depth;
mod loop_forms;
mod loop_writes;
mod loops;
mod oracle;
mod parameters;
mod whole_quad;

const LOADS: [FrozenLoad; 2] = [
    FrozenLoad {
        site: 0,
        dst: 8,
        words: 8,
        offset: 0,
        guarded: false,
    },
    FrozenLoad {
        site: 1,
        dst: 16,
        words: 4,
        offset: 8,
        guarded: false,
    },
];

const PREFIX: [u32; 9] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbe9e047e, 0xbefe0a7e, 0x7e040280,
    0x7e060280,
];
const TAIL: [u32; 7] = [
    0xbf8c0000, 0xbefe041e, 0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
];
const SAMPLE: [u32; 2] = [0xf0800f09, 0x00820402];

fn check(words: &[u32], images: &[[u32; 2]]) -> Res<Vec<u32>> {
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    options.combined_sampler = true;
    lower_pixel_images(words, &options, &LOADS, images).inspect(|m| capture(m))
}

#[test]
fn computed_image_key_is_site_local() {
    let mut words = [&PREFIX[..], &SAMPLE, &TAIL].concat();
    words.insert(5, 0x88088108);
    let key = (1 << 31) | 8;
    check(&words, &[[key, 8]]).expect("image expression at the sample site");
    for wrong in [0, key - 1, key + 1, u32::MAX] {
        assert!(check(&words, &[[wrong, 8]]).is_err());
    }
    words.swap(4, 5);
    assert!(check(&words, &[[key, 8]]).is_err());
}

#[test]
fn computed_sampler_key_is_site_local() {
    let mut words = [&PREFIX[..], &SAMPLE, &TAIL].concat();
    words.insert(5, 0x88108110);
    let key = (1 << 31) | 8;
    check(&words, &[[0, key]]).expect("waited sampler definition at sample site");
    for wrong in [8, key - 1, key + 1, u32::MAX] {
        assert!(check(&words, &[[0, wrong]]).is_err());
    }
    words[5] = 0xbf800000;
    assert!(check(&words, &[[0, key]]).is_err());
    words[5] = 0x88088108;
    assert!(check(&words, &[[0, key]]).is_err());
}

#[test]
fn frozen_whole_quad_addresses() {
    let words = [&PREFIX[..], &SAMPLE, &TAIL].concat();
    check(&words, &[[0, 8]]).unwrap();
    for images in [&[][..], &[[1, 8]], &[[0, 9]], &[[0, 8], [0, 8]]] {
        assert!(check(&words, images).is_err());
    }
    for (k, word) in [
        (4, 0xbf8cc17f),
        (6, 0xbf800000),
        (7, 0xbf800000),
        (8, 0xbf800000),
        (10, 0x008204ff),
        (10, 0x0082fe02),
        (11, 0xbf8c0001),
    ] {
        let mut bad = words.clone();
        bad[k] = word;
        assert!(check(&bad, &[[0, 8]]).is_err(), "word {k}");
    }
}

#[test]
fn helper_bias_uses_actual_nsa_registers() {
    let addr = [0xf0940f0b, 0x00820402, 0x00000903];
    let mut words = [&PREFIX[..], &addr, &TAIL].concat();
    assert!(check(&words, &[[0, 8]]).is_err());
    words.insert(PREFIX.len(), 0x7e120280);
    let spv = check(&words, &[[0, 8]]).unwrap();
    let mut body = &spv[5..];
    let mut selections = Vec::new();
    let mut implicit = 0;
    while !body.is_empty() {
        let (inst, tail) = body.split_at((body[0] >> 16) as usize);
        use super::super::op;
        match inst[0] as u16 {
            op::SELECTION_MERGE => selections.push(inst[1]),
            op::LABEL if selections.last() == Some(&inst[1]) => {
                selections.pop();
            }
            op::IMAGE_SAMPLE_IMPLICIT_LOD => {
                assert!(selections.is_empty());
                assert_eq!(inst[5], 1);
                implicit += 1;
            }
            op::IMAGE_SAMPLE_EXPLICIT_LOD | op::KILL => panic!("unexpected sample control"),
            _ => (),
        }
        body = tail;
    }
    assert_eq!(implicit, 1);
    words[PREFIX.len() + 1] = 0xf0800f2b;
    assert!(check(&words, &[[0, 8]]).is_err());
    words[PREFIX.len() + 1] = 0xf0800f2a;
    check(&words, &[[0, 8]]).unwrap();
    words[PREFIX.len() + 1] = 0xf0800f1a;
    assert!(
        check(&words, &[[0, 8]])
            .is_err_and(|e| e.to_string().contains("unsupported image view dimension"))
    );
}

#[test]
fn helper_sdwa_reads_and_preserves() {
    let add = [0x0608_08f9, 0x0686_06f2];
    let preserve = [0x7e08_02f9, 0x0004_1503];
    for op in [add, preserve] {
        let after = [&PREFIX[..], &SAMPLE, &TAIL[..1], &op, &TAIL[1..]].concat();
        check(&after, &[[0, 8]]).unwrap();
        let before = [&PREFIX[..], &op, &SAMPLE, &TAIL].concat();
        assert!(
            check(&before, &[[0, 8]])
                .is_err_and(|e| e.to_string().contains("image undefined helper input"))
        );
    }
    let clamp = [0x1006_04f9, 0x0686_2600];
    let scaled = [&PREFIX[..8], &clamp, &SAMPLE, &TAIL].concat();
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    options.combined_sampler = true;
    options.dx10_clamp = Some(false);
    capture(&lower_pixel_images(&scaled, &options, &LOADS, &[[0, 8]]).unwrap());
    let no_source = [&PREFIX[..7], &clamp, &SAMPLE, &TAIL].concat();
    assert!(lower_pixel_images(&no_source, &options, &LOADS, &[[0, 8]]).is_err());
}

#[test]
fn restore_ends_helper_and_center_lifetimes() {
    let after = [
        &PREFIX[..],
        &[0xbefe041e, 0x7e040281],
        &SAMPLE,
        &TAIL[..1],
        &TAIL[2..],
    ]
    .concat();
    assert!(check(&after, &[[0, 8]]).is_err_and(|e| {
        e.to_string()
            .contains("coverage unsupported mask, derivative or effect")
    }));
    let pair = [0xc8080000, 0xc8090001];
    for write in [0x7e000280, 0x7e020280] {
        let mut before = [&PREFIX[..], &[write], &pair, &SAMPLE, &TAIL].concat();
        before.insert(5, 0xbefc0302);
        assert!(
            check(&before, &[[0, 8]])
                .is_err_and(|e| e.to_string().contains("image center input clobbered"))
        );
        let mut late = [
            &PREFIX[..],
            &SAMPLE,
            &TAIL[..2],
            &[write],
            &pair,
            &TAIL[2..],
        ]
        .concat();
        late.insert(5, 0xbefc0302);
        assert!(check(&late, &[[0, 8]]).is_err_and(|e| {
            e.to_string()
                .contains("image interpolation or mask after restore")
        }));
    }
}

#[test]
fn implicit_destination_is_not_a_helper_input() {
    for mac in [0x3e04_0703, 0x5604_0703] {
        let before = [
            &PREFIX[..6],
            &PREFIX[7..8],
            &PREFIX[6..7],
            &PREFIX[8..],
            &[mac],
            &SAMPLE,
            &TAIL,
        ]
        .concat();
        assert!(check(&before, &[[0, 8]]).is_err_and(|e| {
            e.to_string()
                .contains("coverage helper cohort or writer order")
        }));
        let absent = [&PREFIX[..7], &PREFIX[8..], &[mac], &SAMPLE, &TAIL].concat();
        assert!(
            check(&absent, &[[0, 8]])
                .is_err_and(|e| e.to_string().contains("image undefined helper input"))
        );
    }
}

fn capture(module: &[u32]) {
    use std::sync::atomic::{AtomicUsize, Ordering};
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    if let Some(dir) = std::env::var_os("RELIFT_IMAGE_SPV") {
        let n = NEXT.fetch_add(1, Ordering::Relaxed);
        let path = std::path::Path::new(&dir).join(format!("gpu{n}.spv"));
        let bytes = module
            .iter()
            .flat_map(|word| word.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn sampled_mrt_in_reverse_order() {
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.combined_sampler = true;
    let mut format = 0;
    for count in 1usize..=8 {
        format = (format << 4) | [9, 4, 1][count % 3];
        options.color_format = format;
        let mut words = [&PREFIX[..], &SAMPLE, &TAIL[..4]].concat();
        for i in (0..count).rev() {
            let (bits, src) = match format >> (i * 4) & 15 {
                1 => (1, 4),
                4 => (0x40f, 0x908),
                _ => (15, 0x07060504),
            };
            let vm = u32::from(i == count - 1) << 12;
            let done = u32::from(i == 0) << 11;
            words.extend([0xf8000000 | vm | done | ((i as u32) << 4) | bits, src]);
        }
        words.push(0xbf810000);
        lower_pixel_images(&words, &options, &LOADS, &[[0, 8]]).expect("reverse sampled MRT");
    }
}
