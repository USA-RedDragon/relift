use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const WAIT: u32 = 0xbf8c_c07f;
const PAIR: [u32; 3] = [0xf404_1a80, 0xfa00_0000, WAIT];
const LOW: [u32; 3] = [0xf400_1a80, 0xfa00_0000, WAIT];
const HIGH: [u32; 3] = [0xf400_1ac0, 0xfa00_0004, WAIT];
const VIA: [u32; 3] = [0xf400_0235, 0xfa00_0004, WAIT];
const OFFSET: [u32; 3] = [0xf400_0200, 0xd400_0004, WAIT];
const HIGH_OFFSET: [u32; 3] = [0xf400_0200, 0xd600_0004, WAIT];
const CMP: u32 = 0x7c02_04f2;
const TAIL: [u32; 4] = [0x7e08_0208, 0xf800_180f, 0x0404_0404, 0xbf81_0000];

fn shader(wide: bool, parts: &[&[u32]]) -> Result<PixelAot, String> {
    let words = parts.concat();
    let options = Options {
        wave64: wide,
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    };
    let limits = PixelLimits {
        ranges: 1,
        slots: 0,
        fuel: 8,
    };
    lower_pixel_aot(&words, &options, 0, limits).map_err(|e| e.to_string())
}

fn save(name: &str, p: &PixelAot) {
    if let Some(dir) = std::env::var_os("PIXSMEM_DIR") {
        let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
        relift_cache::write_if_changed(
            &std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            &bytes,
        )
        .unwrap();
    }
}

#[test]
fn waited_vcc_root() {
    let p = shader(true, &[&PAIR, &VIA, &TAIL]).expect("PIX1 waited VCC pointer");
    assert_eq!(p.sites.len(), 2);
    assert_eq!(p.sites[0].dwords, 2);
    save("pointer", &p);
}

#[test]
fn both_offset_words_and_overlapping_descriptor() {
    let descriptor = [0xf408_1a00, 0xfa00_0000, WAIT];
    let buffered = [0xf420_0234, 0xfa00_0004, WAIT];
    let overwrite = [0xf400_1ab5, 0xfa00_0004, WAIT];
    let low_tail = [0x7e08_026a, TAIL[1], TAIL[2], TAIL[3]];
    save(
        "buffer",
        &shader(true, &[&descriptor, &buffered, &TAIL]).unwrap(),
    );
    save(
        "self",
        &shader(true, &[&PAIR, &overwrite, &low_tail]).unwrap(),
    );
    save("offset", &shader(true, &[&LOW, &OFFSET, &TAIL]).unwrap());
    save(
        "high",
        &shader(false, &[&PAIR, &[CMP], &HIGH_OFFSET, &TAIL]).unwrap(),
    );
    let buffered_offset = [0xf420_0206, 0xd600_0000, WAIT];
    let normal = [0xf408_0300, 0xfa00_0000, WAIT];
    let load_high = [0xf400_1ac0, 0xfa00_0010, WAIT];
    save(
        "buffer_offset",
        &shader(true, &[&normal, &load_high, &buffered_offset, &TAIL]).unwrap(),
    );
}

fn refuse(parts: &[&[u32]], why: &str) {
    let error = shader(true, parts).unwrap_err();
    assert!(error.contains(why), "{error}: expected {why}");
}

#[test]
fn data_is_not_a_vote_or_a_mask() {
    let select = [0x0208_04f2, TAIL[1], TAIL[2], TAIL[3]];
    refuse(&[&[CMP], &PAIR, &select], "undefined predicate");
    refuse(&[&[CMP], &HIGH, &select], "undefined predicate");
    refuse(
        &[&PAIR, &[0xbf86_0001, 0xbf80_0000], &VIA, &TAIL],
        "wave vote",
    );
    for next in [VIA, OFFSET, HIGH_OFFSET] {
        refuse(
            &[&PAIR, &[CMP], &next, &TAIL],
            "undefined or wave-dependent",
        );
    }
    for next in [VIA, OFFSET] {
        refuse(&[&PAIR, &HIGH, &next, &TAIL], "undefined or wave-dependent");
    }
}

#[test]
fn required_wait_and_overwrite_hazards() {
    for next in [VIA, OFFSET, HIGH_OFFSET] {
        refuse(
            &[&PAIR[..2], &[0xbf8c_0170], &next, &TAIL],
            "LGKM completion",
        );
    }
    refuse(
        &[&PAIR[..2], &LOW, &OFFSET, &TAIL],
        "pending scalar overwrite",
    );
    refuse(
        &[&LOW[..2], &HIGH, &HIGH_OFFSET, &TAIL],
        "pending VCC sibling",
    );
    refuse(
        &[&PAIR[..2], &[CMP, WAIT], &VIA, &TAIL],
        "predicate overlaps pending",
    );
    let branch = [0xbf07_8000, 0xbf85_0001];
    refuse(
        &[&PAIR[..2], &branch, &[WAIT], &VIA, &TAIL],
        "LGKM completion",
    );
    refuse(
        &[&PAIR, &branch, &[CMP], &VIA, &TAIL],
        "undefined or wave-dependent",
    );
}

#[test]
fn no_other_special_register_or_control() {
    for (x, y) in [
        (0xf400_1b00, 0xfa00_0000),
        (0xf400_1f00, 0xfa00_0000),
        (0xf400_1f80, 0xfa00_0000),
        (0xf400_0236, 0xfa00_0000),
        (0xf400_023f, 0xfa00_0000),
        (0xf420_0235, 0xfa00_0000),
        (0xf400_0200, 0xd800_0000),
        (0xf400_0200, 0xf800_0000),
        (0xf400_0200, 0xfc00_0000),
        (0xf401_1a80, 0xfa00_0000),
        (0xf400_5a80, 0xfa00_0000),
        (0xf400_1a80, 0xfa10_0000),
        (0xf400_1a80, 0xfa00_0001),
    ] {
        let constant = [0x7e08_02f2, TAIL[1], TAIL[2], TAIL[3]];
        assert!(shader(true, &[&PAIR, &[x, y, WAIT], &constant]).is_err());
    }
}
