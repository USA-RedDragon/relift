use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};

const WAIT: u32 = 0xbf8c_c07f;
const END: [u32; 5] = [WAIT, 0x7e08_020c, 0xf800_180f, 0x0404_0404, 0xbf81_0000];
const TABLE: [u32; 3] = [0xf428_0200, 0xfa00_0004, WAIT];
const VALUE: [u32; 2] = [0xf420_0304, 0x0a00_0004];

fn options() -> Options {
    let mut options = Options::graphics(Stage::Pixel, 6, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    options
}

#[test]
fn scalar_buffer_chain() {
    let words = [TABLE.as_slice(), &VALUE, &END].concat();
    let options = options();
    assert!(lower_pixel_checked(&words, &options).is_err());
    assert!(CheckedSite::lower_batch_v2(&words, &options).is_err());
    let (module, reads) = CheckedSite::lower_roots(&words, &options).expect("scalar buffer chain");
    assert_eq!(reads.len(), 2);
    assert!(reads.iter().all(|r| r.buffer && r.site.offset == 4));
    assert_eq!(reads[0].site.root, 0);
    assert_eq!(reads[0].site.words, 4);
    assert_eq!(reads[0].source, None);
    assert_eq!(reads[0].offset_register, None);
    assert_eq!(reads[1].site.root, 8);
    assert_eq!(reads[1].site.words, 1);
    assert_eq!(reads[1].source, Some((1, 0)));
    assert_eq!(reads[1].offset_register, Some(5));
    assert_eq!(reads[1].delta, None);
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join("scalarbuffer.spv");
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn scalar_buffer_widths() {
    for size in 0..=4 {
        let load = [0xf420_0300 | (size << 18), 0xfa00_0004];
        let program = [load.as_slice(), &END].concat();
        let (_, reads) = CheckedSite::lower_roots(&program, &options()).unwrap();
        assert_eq!(reads.len(), 1);
        assert!(reads[0].buffer);
        assert_eq!(reads[0].site.words, 1 << size);
    }
}

#[test]
fn scalar_buffer_requires_a_complete_descriptor() {
    for load in [
        VALUE,
        [0xf420_0301, 0xfa00_0004],
        [0xf420_0300, 0xfa10_0000],
        [0xf420_0300, 0xfa00_0001],
        [0xf420_0300, 0xf800_0000],
    ] {
        let program = [load.as_slice(), &END].concat();
        assert!(CheckedSite::lower_roots(&program, &options()).is_err());
    }
    let mut program = [TABLE.as_slice(), &VALUE, &END].concat();
    program[0] = 0xf424_0200;
    assert!(CheckedSite::lower_roots(&program, &options()).is_err());
}
