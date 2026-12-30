use relift_gpu_amdgpu::lower::{FrozenLoad, Options, Stage, lower_pixel_frozen};

const WORDS: [u32; 13] = [
    0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf4080002, 0xfa000000, 0xbf8cc07f, 0xd52f0000, 0x00000200,
    0xd52f0001, 0x00000602, 0xf8001c0f, 0x00000100, 0xbf810000,
];

const LOADS: [FrozenLoad; 2] = [
    FrozenLoad {
        site: 0,
        dst: 4,
        words: 2,
        offset: 0,
        guarded: false,
    },
    FrozenLoad {
        site: 2,
        dst: 0,
        words: 4,
        offset: 2,
        guarded: false,
    },
];

fn compile(words: &[u32], loads: &[FrozenLoad], inputs: u32) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, 2, inputs);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    lower_pixel_frozen(words, &options, loads).map_err(|e| e.to_string())
}

#[test]
fn frozen_recipe_order_and_span() {
    compile(&WORDS, &LOADS, 0).unwrap();
    let [a, b] = LOADS;
    for wrong in [
        FrozenLoad { site: 3, ..b },
        FrozenLoad { dst: 4, ..b },
        FrozenLoad { words: 2, ..b },
        FrozenLoad { offset: 1, ..b },
        FrozenLoad { guarded: true, ..b },
    ] {
        assert!(compile(&WORDS, &[a, wrong], 0).is_err());
    }
    assert!(compile(&WORDS, &[b, a], 0).is_err());
    assert!(compile(&WORDS, &[a], 0).is_err());
    assert!(compile(&WORDS, &[a, b, b], 0).is_err());
}

#[test]
fn frozen_primitive_is_live_at_interpolation() {
    let mut words = WORDS.to_vec();
    words.splice(6..6, [0xbefc0302, 0xc8080000, 0xc8090001]);
    words[9] = 0xd52f0002;
    words[11] = 0xd52f0003;
    words[14] = 0x00000302;
    assert!(compile(&words, &LOADS, 2).is_err_and(|e| e.contains("primitive scalar")));
    let mut loads = LOADS;
    loads[1].dst = 8;
    words[3] = 0xf4080202;
    words[10] = 0x00001208;
    words[12] = 0x0000160a;
    compile(&words, &loads, 2).unwrap();
}

#[test]
fn frozen_users_are_not_ready_at_issue() {
    let mut words = WORDS;
    words[2] = 0xbf8cc17f;
    let pending = "scalar needs LGKM completion before read";
    assert!(compile(&words, &LOADS, 0).is_err_and(|e| e.ends_with(pending)));
    let mut early = WORDS.to_vec();
    early.insert(5, 0x7e040200);
    assert!(compile(&early, &LOADS, 0).is_err_and(|e| e.ends_with(pending)));
    let mut clobber = WORDS.to_vec();
    clobber.insert(5, 0xbe800380);
    assert!(compile(&clobber, &LOADS, 0).is_err_and(|e| e.contains("scalar destination")));
    clobber.swap(5, 6);
    compile(&clobber, &LOADS, 0).unwrap();
}
