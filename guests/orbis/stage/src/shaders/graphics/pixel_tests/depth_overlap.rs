use super::catalog_z;
use relift_gpu_amdgpu::lower::{Options, Stage, lower_depth_center};
use relift_gpu_amdgpu::{Decode, Isa};

#[test]
fn depth_sdwa_preserves_low_scalar_until_the_compare() {
    let words = [
        0xf4040100, 0xfa000000, 0xbf8cc07f, 0x7e0c02ff, 0x3f800000, 0x7e0a0280, 0xd51f8105,
        0x00020c04, 0x7e0c0280, 0x7c0900f9, 0x86868404, 0xd5010007, 0x00120b06, 0xf8001881, 7,
        0xbf810000,
    ];
    let launch = |p: &[u32], wave| catalog_z(p, 0, [0x702, 0x702, 2, 0x2c0000, 0, wave], 1);
    let c = launch(&words, 0).expect("explicit low-word GT against zero");
    let key = c.entries.keys().next().unwrap();
    assert_eq!(key.wave, 64);
    assert_eq!(key.mode, 0x2c0000);
    assert_eq!(key.requirements, 4 | 8192);
    assert_eq!(c.pixel_snapshots[key].word_count(), 2);
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_GT_FIXTURE") {
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        let text = text.replace(", false },", ", false, 0, 0, 0 },");
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    let denied = |p: &[u32], wave| {
        let why = launch(p, wave).err().unwrap();
        assert!(why.contains("depth-only observable guest mask"), "{why}");
    };
    denied(&words, 0x8000);
    let mut high = words;
    high[10] |= 1;
    denied(&high, 0);
    for (idx, bit) in [(9, 18), (9, 9), (10, 16), (10, 24)] {
        let mut bad = words;
        bad[idx] ^= 1 << bit;
        assert!(launch(&bad, 0).is_err(), "{idx} {bit}");
    }
    let mut o = Options::graphics(Stage::Pixel, 2, 0);
    o.wave64 = true;
    o.ieee = false;
    o.float_mode = 0xc0;
    o.dx10_clamp = Some(true);
    o.color_format = 0;
    let mut code = words.to_vec();
    code.remove(2);
    let decode = |p: &[u32]| Isa::Ps5.decode_all(p).unwrap();
    let p = decode(&code);
    assert_eq!(
        lower_depth_center(&p, &o).unwrap(),
        super::sampled_words(&c)
    );
    for clamp in [Some(false), None] {
        o.dx10_clamp = clamp;
        assert!(lower_depth_center(&p, &o).is_err());
    }
    o.dx10_clamp = Some(true);
    o.ieee = true;
    assert!(lower_depth_center(&p, &o).is_err());
    o.ieee = false;
    o.ps_input_addr = 0x702;
    o.ps_live_inputs = Some(0x400);
    code.splice(12..12, [0x7c020880, 0x8aea6a7e]);
    code[15] = 4;
    let why = lower_depth_center(&decode(&code), &o).unwrap_err();
    assert!(why.to_string().contains("depth-only observable guest mask"));
}
