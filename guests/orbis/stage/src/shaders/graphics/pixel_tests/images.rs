use super::sampled_catalog as catalog_inputs;

mod compare_alias;
mod depth;
mod exits;
mod launch;
mod loop_forms;
mod mask_or;
mod primitive;
mod unary_sdwa;
mod unorm;

pub(super) const CENTER: [u32; 21] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbefc0302, 0xbe9e047e, 0xbefe0a7e,
    0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xf0800f09, 0x00820402, 0xbf8c0000, 0xbefe041e,
    0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
];

#[test]
fn sampled_partial_reload_keeps_split_versions() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut words = [
        &CENTER[..4],
        &[
            0xf408_0500,
            0xfa00_0030,
            CENTER[4],
            0xbe88_0380,
            0xf408_0200,
            0xfa00_0040,
            CENTER[4],
        ],
        &[0xbe8c_0314, 0xbe8d_0315, 0xbe8e_0316, 0xbe8f_0317],
        &CENTER[5..],
    ]
    .concat();
    let catalog = launch(&words).expect("partial reload and moved image words");
    let mut text = String::new();
    catalog.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".image_sgpr = UINT32_MAX, .image_ids = &(const uint32_t[8]){ 49u, 50u, 51u, 52u, 45u, 46u, 47u, 48u }"));
    words[14] = 0xbe8f_036a;
    assert!(launch(&words).is_err());
}

#[test]
fn sampled_replacement_image_snapshot() {
    let mut words = [
        &CENTER[..5],
        &CENTER[6..8],
        &[0x7e04_0280, 0x7e06_0280],
        &[0x8f0f_8100, CENTER[0], 0xfa00_0030, CENTER[4]],
        &CENTER[12..],
    ]
    .concat();
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x320, 0x320, 2, 0xc0000, 0, 0]);
    let catalog = launch(&words).expect("sampled replacement image descriptor");
    let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
    let snapshot = &catalog.pixel_snapshots[key];
    assert_eq!(snapshot.samples, [[12, 8]]);
    assert_eq!(snapshot.word_count(), 20);
    let mut text = String::new();
    catalog.emit(&mut text).unwrap();
    catalog.emit_indirect(&mut text).unwrap();
    capture(620, spv, &text);
    words[12] = 0xbf8c_c17f;
    assert!(launch(&words).is_err());
}

#[test]
fn sampled_ternary_clamp_amd() {
    let mut code = [
        &CENTER[..5],
        &CENTER[6..8],
        &[0x7e04_0280, 0x7e06_0280],
        &CENTER[12..15],
        &[
            0xd554_8005,
            0x0419_e904,
            0x7e0c_0304,
            0xd54b_8004,
            0x041d_ed04,
            0x0608_08f3,
            0x060a_0af3,
        ],
        &CENTER[15..],
    ]
    .concat();
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x320, 0x320, 2, 0xc0000, 0, 0]);
    let c = launch(&code).expect("clamp MAX3 and FMA before subtraction");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    assert_eq!(c.arithmetic_channels[&key.code], [0; 4]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(213, spv, &text);
    code[16] ^= 16 << 18;
    assert!(launch(&code).is_err());
}

#[test]
fn sampled_launch_word_amd() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 8, 0xc0000, 0, 1]);
    let mut code = CENTER;
    code[5] = 0xbefc_0308;
    code[..6].rotate_right(1);
    let c = launch(&code).expect("perspective M0 survives frozen image load into s8");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    let plan = &c.pixel_snapshots[key];
    assert_eq!(plan.samples, [[0, 8]]);
    assert_eq!(plan.loads.len(), 2);
    assert_eq!(c.arithmetic_channels[&key.code], [3, 0, 0, 0]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 7, .load_count = 1"));
    assert!(!text.contains(".logexp_abi"));
    capture(202, spv, &text);
    code[..6].rotate_left(1);
    assert!(launch(&code).is_err());
}

#[test]
fn sampled_last_i_material() {
    let mut code = CENTER.to_vec();
    code.splice(12..12, [0xc8000400, 0xc8010401]);
    code[18] = 0x5e100500;
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 2]);
    let c = launch(&code).expect("read I before replacing it with PARAM1.x");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.arithmetic_channels[&key.code], [0x13, 0, 0, 0]);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    if let Some(dir) = std::env::var_os("RELIFT_LAST_I") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("last.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("last.inc"), text.as_bytes()).unwrap();
    }
    let mut stale = code.clone();
    stale.splice(14..14, [0xc8200000, 0xc8210001]);
    assert!(launch(&stale).is_err_and(|why| why.contains("input clobbered")));
    code[13] ^= 1 << 8;
    assert!(launch(&code).is_err());
}

#[test]
fn structured_frozen_image_center() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let c = launch(&CENTER).expect("whole-quad frozen center sample");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(
        key.requirements,
        (3 << 30) | (1 << 19) | 8192 | 1024 | 256 | 16 | 2
    );
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    assert_eq!(c.arithmetic_channels[&key.code], [3, 0, 0, 0]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 7, .load_count = 1"));
    assert!(text.contains(".image_sgpr = 0, .dimension = 1, .inline_sampler = { 8u }"));
    for binding in [3, 7] {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2] == 33 && w[3] == binding)
        );
    }
    capture(0, spv, &text);
    for (k, word) in [
        (4, 0xbf8cc17f),
        (7, 0xbf800000),
        (10, 0xbf800000),
        (12, 0xf0800f29),
        (13, 0x00a20402),
        (14, 0xbf8c0001),
        (15, 0xbefe041c),
    ] {
        let mut bad = CENTER;
        bad[k] = word;
        assert!(launch(&bad).is_err(), "word {k}");
    }
    let mut split = CENTER.to_vec();
    split.splice(5..5, [0xf4000240, 0xfa000020, 0xbf8cc07f]);
    let image = ".image_sgpr = UINT32_MAX, .image_ids = &(const uint32_t[8]){ 33u, 45u, 35u, 36u, 37u, 38u, 39u, 40u }, .dimension = 1, .inline_sampler = { 8u }";
    for offset in [32, 48] {
        split[6] = 0xfa000000 | offset;
        let c = launch(&split).expect("waited image word from a shared or distinct offset");
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(&format!("{{ 1, 1, {offset}, 0, 0, 0, 0, 0, false }}")));
        assert!(text.contains(image), "{text}");
    }
    split[7] = 0xbf8cc17f;
    let error = launch(&split).err().expect("pending replacement word");
    assert!(error.contains("unavailable scalar image"), "{error}");
    let mut root = CENTER.to_vec();
    root.insert(0, 0xbe810300);
    let error = launch(&root).err().expect("split descriptor pointer");
    assert!(
        error.contains("split source S_LOAD_DWORDX8 root"),
        "{error}"
    );
    let mut branch = CENTER.to_vec();
    branch.insert(12, 0xbf880002);
    assert!(launch(&branch).is_err());
}

#[test]
fn sampled_wait_after_restore() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let immediate = launch(&CENTER).unwrap();
    let (key, (_, expected)) = immediate.entries.first_key_value().unwrap();
    let mut code = CENTER;
    code.swap(14, 15);
    for (lgkm, vm) in [(0xbf8cc07f, 0xbf8c3f70), (0xbd7d0000, 0xbc7d0000)] {
        code[4] = lgkm;
        code[15] = vm;
        let waited = launch(&code).expect("genwait delayed completion");
        let (other, (_, actual)) = waited.entries.first_key_value().unwrap();
        assert_eq!(other.requirements, key.requirements);
        assert_eq!(waited.pixel_snapshots[other].samples, [[0, 8]]);
        assert_eq!(actual, expected);
    }
    for wrong in [
        0xbf8c3f71, 0xbf8c7f70, 0xbc7d0001, 0xbcfd0000, 0xbbfd0000, 0xbd7d0000,
    ] {
        code[15] = wrong;
        assert!(launch(&code).is_err_and(|why| why.contains("VM completion")));
    }
}

#[test]
fn sampled_trig_table_abi() {
    let launch = |ops: &[u32]| {
        let mut code = CENTER.to_vec();
        code.splice(15..15, ops.iter().copied());
        catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, 1])
    };
    for ops in [
        &[0x7e08_6d07][..],
        &[0x7e08_6b07],
        &[0x7e08_4f07, 0x7e08_6b04, 0x7e0a_6d07, 0x7e0c_5d07],
    ] {
        let c = launch(ops).expect("exact sampled trigonometry");
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        assert_eq!(text.matches(".logexp_abi = 3").count(), 1);
        let (_, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(
            spv.windows(4)
                .filter(|w| w[0] == 0x40047 && w[2..] == [33, 2])
                .count(),
            1
        );
    }
    for op in [0xd5b5_0004, 0xd5b6_0004] {
        for pair in [
            [op | 0x100, 0x107],
            [op | 0x8000, 0x107],
            [op, 0x2000_0107],
            [op, 0x0800_0107],
        ] {
            assert!(launch(&pair).is_err());
        }
    }
    for word in [0x7e08_6a00, 0x7e08_6c00] {
        assert!(launch(&[word]).is_err());
    }
}

#[test]
fn sampled_center_math_table_abi() {
    for (op, abi) in [(39, 1), (42, 0), (51, 0), (37, 1), (46, 2)] {
        let mut code = CENTER.to_vec();
        code.insert(15, 0x7e080107 | (op << 9));
        let c = catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, 1]).expect("post-sample math table");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        capture(op, spv, &text);
        assert_eq!(text.contains(".logexp_abi"), abi != 0);
        if abi != 0 {
            assert!(text.contains(&format!(".logexp_abi = {abi}")));
        }
        assert_eq!(
            spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [33, 2]),
            abi != 0
        );
    }
}

fn capture(op: u32, module: &[u32], catalog: &str) {
    if let Some(dir) = std::env::var_os("RELIFT_IMAGE_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes = module
            .iter()
            .flat_map(|word| word.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join(format!("stage{op}.spv")), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join(format!("stage{op}.inc")), catalog.as_bytes())
            .unwrap();
    }
}

#[test]
fn sampled_split_image_words() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut code = CENTER.to_vec();
    code[0] = 0xf4080200;
    code.splice(4..4, [0xf4080300, 0xfa000010]);
    let c = launch(&code).expect("split image from two waited loads");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[(1 << 31) | 11, 4]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".image_sgpr = UINT32_MAX, .image_ids = &(const uint32_t[8]){ 33u, 34u, 35u, 36u, 41u, 42u, 43u, 44u }"));
    assert!(!text.contains(".pixel_eval ="));
    capture(208, spv, &text);
    code[6] = 0xbf8cc17f;
    assert!(launch(&code).is_err());
    code[6] = 0xbf8cc07f;
    code.splice(12..12, [0xbf068000, 0xbf840001, 0xbe8e0380]);
    assert!(launch(&code).is_err_and(|e| e.contains("unavailable computed image")));
}

#[test]
fn sampled_split_image_loop_version() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut code = [
        &CENTER[..12],
        &[0xbe8e_0380, 0xbe86_0385],
        &[0xf09c0f08, 0x00820402, 0xbf8c0000],
        &[0x0604_04f2, 0x8086_8106, 0xbf07_8206, 0xbf85_fff9],
        &CENTER[15..],
    ]
    .concat();
    let c = launch(&code).expect("one loop-invariant image expression");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[(1 << 31) | 12, 8]]);
    assert!(spv.contains(&0x400f6));
    code[17] = 0x800e_810e;
    assert!(launch(&code).is_err());
}

#[test]
fn sampled_image_expression_words() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut code = CENTER.to_vec();
    code.splice(5..5, [0x80088008, 0xbe8e0380, 0xbe8f030c, 0x80108010]);
    let c = launch(&code).expect("computed image and sampler at one site");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    let site = (1 << 31) | 14;
    assert_eq!(c.pixel_snapshots[key].samples, [[site, site]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains("read_word(data, 33u"));
    assert!(text.contains("u, 37u }, .dimension = 1, .computed_sampler = true"));
    capture(209, spv, &text);
    for bad in [0x88088128, 0x8808816a, 0xbe88036a] {
        code[5] = bad;
        assert!(launch(&code).is_err());
    }
}

#[test]
fn sampled_computed_sampler_words() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut code = CENTER.to_vec();
    code.insert(5, 0x88108110);
    let c = launch(&code).expect("computed sampler from waited words");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    let plan = &c.pixel_snapshots[key];
    assert_eq!(plan.samples, [[0, (1 << 31) | 11]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".computed_sampler = true"));
    assert!(text.contains("u, 42u, 43u, 44u }"));
    assert!(text.contains("read_word(data, 41u"));
    assert!(text.contains(".pixel_eval = pixel_eval"));
    capture(201, spv, &text);
    for word in 0..4 {
        code[5] = 0x88108110 + word * 0x10001;
        let c = launch(&code).expect("each computed sampler component");
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(&format!("read_word(data, {}u", 41 + word)));
    }
    for word in 0..8 {
        code[5] = 0x88088108 + word * 0x10001;
        let c = launch(&code).expect("each computed image component");
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(&format!("read_word(data, {}u", 33 + word)));
    }
    for bad in [0x88108128, 0x8810816a, 0x88088128] {
        code[5] = bad;
        assert!(launch(&code).is_err());
    }
    code[5] = 0x88108110;
    code.swap(4, 5);
    assert!(launch(&code).is_err());
}

#[test]
fn sampled_center_sdwa_after_wait() {
    let mut code = CENTER.to_vec();
    code.splice(15..15, [0x0608_08f9, 0x0686_06f2]);
    let c = catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, 1]).expect("sample with waited SDWA");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(100, spv, &text);
}

#[test]
fn sampled_wave32_catalog() {
    let mut narrow = CENTER;
    narrow[6] = 0xbe9f037e;
    narrow[7] = 0xbefe097e;
    narrow[15] = 0xbefe031f;
    let launch = |p: &[u32], control| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, control]);
    let mut modules = Vec::new();
    for (code, other, control, wave, save) in [
        (narrow, CENTER, 0x8001, 32, 0xbe983c6a),
        (CENTER, narrow, 1, 64, 0xbe98246a),
    ] {
        let catalog = launch(&code, control).expect("sampled wave launch");
        let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
        assert_eq!(key.wave, wave);
        assert_eq!(catalog.pixel_snapshots[key].samples, [[0, 8]]);
        modules.push(spv.clone());
        for site in [6, 7, 15] {
            let mut bad = code;
            bad[site] = other[site];
            assert!(launch(&bad, control).is_err());
        }
        assert!(launch(&code, control ^ 0x8000).is_err());
        assert!(launch(&code, control | 0x4000).is_err());
        let mut masked = code.to_vec();
        masked.splice(15..15, [0x7c020f04, save, 0x7e080307]);
        let catalog = launch(&masked, control).expect("sampled SAVEEXEC");
        let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
        assert_eq!(key.wave, wave);
        let mut text = String::new();
        catalog.emit(&mut text).unwrap();
        catalog.emit_indirect(&mut text).unwrap();
        capture(200 + wave, spv, &text);
    }
    assert_eq!(modules[0], modules[1]);
}
#[test]
fn sampled_discard_keeps_retired_coordinates() {
    for (control, save, whole, reduce, restore) in [
        (1, 0xbe9e047e, 0xbefe0a7e, 0x8a9e6a1e, 0xbefe041e),
        (0x8001, 0xbe9e037e, 0xbefe097e, 0x8a1e6a1e, 0xbefe031e),
    ] {
        let launch = |w: &[u32]| catalog_inputs(w, 4, [0x302, 0x302, 2, 0xc0000, 0, control]);
        let words = [
            &CENTER[..6],
            &[save, whole, 0x7c0804ff, 0x41700000, reduce],
            &CENTER[8..15],
            &[reduce, 0xbf840006, restore],
            &CENTER[16..],
            &[0xf8001890, 0, 0xbf810000],
        ]
        .concat();
        let c = launch(&words).expect("sampled discard after helper interpolation");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_ne!(key.requirements & 16384, 0);
        assert_ne!(key.requirements & (1 << 30), 0);
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        capture(600 + control, spv, &text);
        let mut delayed = words.clone();
        delayed.insert(17, 0xbf8cc07f);
        let waited = launch(&delayed).expect("delayed discard VM completion");
        let (other, (_, module)) = waited.entries.first_key_value().unwrap();
        assert_eq!(other.requirements, key.requirements);
        assert_eq!(waited.pixel_snapshots[other].samples, [[0, 8]]);
        assert_eq!(module, spv);
        for (site, value) in [(19, 0xbf850006), (19, 0xbf840005), (20, restore ^ 2)] {
            let mut bad = words.clone();
            bad[site] = value;
            assert!(launch(&bad).is_err(), "{control} {site} {value:x}");
        }
        let mut early = words.clone();
        early[19] = 0xbf800000;
        early.insert(11, 0xbf84000f);
        assert!(launch(&early).is_err());
    }
}

#[test]
fn sampled_mask_snapshot_uses_only_independent_versions() {
    use relift_gpu_amdgpu::{Decode, Isa};
    for (wide, save, whole, quad, reduce) in [
        (true, 0xbe9e047e, 0xbefe0a7e, 0xbe982d1e, 0x8a9e6a1e),
        (false, 0xbe9e037e, 0xbefe097e, 0xbe982c1e, 0x8a1e6a1e),
    ] {
        let trace = |w: &[u32]| {
            let p = Isa::Ps5.decode_all(w).unwrap();
            super::super::snapshot::prove_images(&p, 2, wide)
        };
        let words = [
            &CENTER[..2],
            &[save, whole, quad, 0x7c020702, reduce],
            &CENTER[2..5],
            &CENTER[12..15],
            &[0xbf810000],
        ]
        .concat();
        let plan = trace(&words).expect("mask-independent sample descriptors");
        assert_eq!(plan.samples, [[0, 8]]);
        assert_eq!(plan.loads[1].frozen.site, 6);
        let mut address = words.clone();
        address[4] = quad & !0x7f0000;
        assert!(
            trace(&address).is_err_and(|e| e.contains("packed quad mask") && e.contains("root"))
        );
        let mut sampler = words.clone();
        sampler.insert(10, (quad & !0x7f0000) | 16 << 16);
        assert!(
            trace(&sampler).is_err_and(|e| e.contains("packed quad mask") && e.contains("sampler"))
        );
        let mut pending = words.clone();
        pending[4] = (quad & !0x7f0000) | 8 << 16;
        assert!(trace(&pending).is_err_and(|e| e.contains("pending overwrite")));
        let mut branch = words.clone();
        branch.insert(7, 0xbf840002);
        assert!(trace(&branch).is_err());
    }
}

#[test]
fn sampled_terminal_kill_forms() {
    let launch = |suffix: &[u32]| {
        let code = [
            &CENTER[..15],
            suffix,
            &CENTER[16..],
            &[0xf8001890, 0, 0xbf810000],
        ]
        .concat();
        catalog_inputs(&code, 4, [2, 2, 2, 0xc0000, 0, 1])
    };
    for body in [
        &[0x7c020b04, 0x8a9e6a1e, 0xbefe041e, 0xbf880005][..],
        &[0x7c020b04, 0x8afe6a1e, 0xbf880005],
        &[0xbefe041e, 0x7c220b04, 0xbf880005],
    ] {
        let catalog = launch(body).expect("terminal exact kill");
        let (key, _) = catalog.entries.first_key_value().unwrap();
        assert_ne!(key.requirements & 16384, 0);
    }
    for bad in [
        &[0x7c020b04, 0x8afe6a7e, 0xbf880005][..],
        &[0x7c220b04, 0xbf880005],
        &[0xbefe041e, 0x7c220b04, 0xbf880005, 0x7e08026a],
    ] {
        assert!(launch(bad).is_err());
    }
}

#[test]
fn sampled_exact_gather_lz() {
    let launch = |p: &[u32], params| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, params]);
    for params in [0, 1] {
        let mut code = CENTER[..5].to_vec();
        if params == 0 {
            code.extend([0x7e04_02f0, 0x7e06_02f0]);
        } else {
            code.push(CENTER[5]);
            code.extend(&CENTER[8..12]);
        }
        let site = code.len();
        code.extend([0xf11c_0108, CENTER[13], CENTER[14]]);
        code.extend(&CENTER[16..]);
        let c = launch(&code, params).expect("exact GATHER4_LZ without helper coordinates");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        assert!(super::sampled_opcode(&c, 96));
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(".lod_clamp = true"));
        capture(71 + params, spv, &text);
        code[site] = 0xf100_0108;
        let Err(reason) = launch(&code, params) else {
            panic!("implicit gather without whole coordinates");
        };
        assert!(
            reason.contains("implicit derivatives with undefined helpers"),
            "{reason}"
        );
    }
}
