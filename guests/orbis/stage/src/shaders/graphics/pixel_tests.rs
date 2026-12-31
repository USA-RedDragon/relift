use super::Catalog;

mod arithmetic_tests;
mod array_fetch;
mod bit_reverse;
mod center_exports;
mod center_rg;
mod depth_overlap;
mod frozen;
mod image_forms;
mod image_regions;
mod images;
mod lanes;
mod last_center;
mod level_zero;
mod mask_data;
mod material_fetch;
mod multiplier_tests;
mod ordinary_mixed;
mod packed_files;
mod packed_z;
mod parameters;
mod position_quad;
mod primitive_only;
mod sampled_inputs;
mod sampled_mutations;
pub(super) mod shifted;
mod slots;
mod smallforms;
mod snapshot_limits;
mod unlinked;

fn sampled_words(c: &Catalog) -> &[u32] {
    assert_eq!(c.entries.len(), 1);
    &c.entries.values().next().unwrap().1
}

fn sampled_opcode(c: &Catalog, op: u16) -> bool {
    let mut words = &sampled_words(c)[5..];
    while let Some(&header) = words.first() {
        if header as u16 == op {
            return true;
        }
        let n = (header >> 16) as usize;
        assert!(n > 0);
        words = &words[n..];
    }
    false
}

fn computed_words(c: &Catalog, ids: [u32; 4]) -> String {
    assert_eq!(c.pixel_snapshots.len(), 1);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    let [a, b, d, e] = ids;
    assert!(text.contains(".pixel_eval = pixel_eval"));
    assert!(text.contains(&format!(
        ".computed_sampler = true, .inline_sampler = {{ {a}u, {b}u, {d}u, {e}u }}"
    )));
    text
}

#[test]
fn independent_rg_pair() {
    let words = [0x7e0002ff, 0x38003c00, 0xf8001c03, 0, 0xbf810000];
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0, 0, 0, 0xc0000, 0, 0]);
    let c = launch(&words).expect("defined RG pair");
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 3u"));
    println!("RG_BEGIN\n{text}\nRG_END");
    for (index, value) in [
        (0, 0x7e0202ff),
        (2, 0xf8001c01),
        (2, 0xf8001c0c),
        (2, 0xf8001803),
        (2, 0xf8001403),
        (2, 0xf8000c03),
        (3, 1),
    ] {
        let mut bad = words;
        bad[index] = value;
        assert!(launch(&bad).is_err(), "{index}: {value:x}");
    }
    let mut full = words;
    full[2] = 0xf8001c0f;
    text.clear();
    launch(&full).unwrap().emit(&mut text).unwrap();
    assert!(!text.contains(".shader_mask ="));
}

#[test]
fn pixstore_partition_exec() {
    let mut words = vec![
        0xf8001890, 0, 0xf40c0400, 0xfa000000, 0xbf8cc07f, 0xbeea047e, 0xbefe0a7e, 0x7e080f02,
        0x7e0a0f03, 0x7e1002f2, 0x7e120280, 0x7e1402f2, 0x7e160280, 0x7e1802f2, 0xbefe046a,
    ];
    for x in [3, 1, 2] {
        words.extend([
            0x7d840880 + x,
            0xbe98246a,
            0xbf880002,
            0xf0200f08,
            if x == 2 { 0x00040804 } else { 0x00040904 },
            0xbefe0418,
        ]);
    }
    words.extend([
        0x7d860884, 0xbe98246a, 0xbf880002, 0xf0200f08, 0x00040804, 0xbf810000,
    ]);
    let launch = |p: &[u32]| catalog_inputs(p, 0, [0x302, 0x302, 4, 0xc0000, 0, 0]);
    let c = launch(&words).expect("partitioned EXEC stores");
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    println!("PIXSTORE_PARTITION\nPIXSTORE_BEGIN\n{text}\nPIXSTORE_END");
    for (index, replacement, why) in [
        (14, 0xbf800000, "exact EXEC restore"),
        (15, 0x7d840884, "overlapping"),
        (15, 0x7d840881, "overlapping"),
        (15, 0x7d840a83, "coordinate"),
        (16, 0xbe90246a, "mask destination"),
        (17, 0xbf880003, "order"),
        (18, 0xf0200708, "full 2D"),
        (19, 0x00080904, "alias"),
        (19, 0x00040905, "pixel XY"),
        (19, 0x00040a04, "non-endpoint"),
        (20, 0xbefe041a, "restore"),
    ] {
        let mut bad = words.clone();
        bad[index] = replacement;
        assert!(
            launch(&bad).is_err_and(|e| e.contains(why)),
            "word {index}: expected {why}"
        );
    }
    for at in [15, 21, 33] {
        let mut bad = words.clone();
        bad.splice(at..at, [0xf0940709, 0x00400805]);
        assert!(launch(&bad).is_err_and(|e| e.contains("read/write alias")));
    }
}

#[test]
fn pixstore_terminal_exec() {
    let words = [
        0xf8001890, 0, 0xf40c0400, 0xfa000000, 0xbf8cc07f, 0xbeea047e, 0xbefe0a7e, 0x7e080f02,
        0x7e0a0f03, 0x7e1002f2, 0x7e120280, 0x7e1402f2, 0x7e160280, 0xbefe046a, 0x7d860881,
        0xbe98246a, 0xbf880002, 0xf0200f08, 0x00040804, 0xbf810000,
    ];
    let launch = |p: &[u32]| catalog_inputs(p, 0, [0x302, 0x302, 4, 0xc0000, 0, 0]);
    let c = launch(&words).expect("terminal EXEC store");
    let mut equivalent = words.to_vec();
    equivalent.splice(14..17, [0x7da60881]);
    let reference = launch(&equivalent).unwrap();
    assert_eq!(
        c.entries.values().next().unwrap().1,
        reference.entries.values().next().unwrap().1
    );
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    println!("PIXSTORE_BEGIN\n{text}\nPIXSTORE_END");
    for (index, replacement) in [
        (13, 0xbf800000),
        (14, 0x7d861081),
        (14, 0x7d860800),
        (15, 0xbe98247e),
        (15, 0xbe90246a),
        (15, 0xbe97246a),
        (16, 0xbf880000),
        (16, 0xbf890002),
    ] {
        let mut bad = words;
        bad[index] = replacement;
        assert!(launch(&bad).is_err(), "changed word {index}");
    }
    let mut sampled = words.to_vec();
    sampled.splice(14..14, [0xf0940709, 0x00400805]);
    assert!(launch(&sampled).is_err());
}

#[test]
fn pixstore_coverage() {
    let words = [
        0xf8001890, 0, 0xf40c0400, 0xfa000000, 0xbf8cc07f, 0x7e080f02, 0x7e0a0f03, 0x7e1002f2,
        0x7e120280, 0x7e1402f2, 0x7e160280, 0x7da60881, 0xf0200f08, 0x00040804, 0xbf810000,
    ];
    let launch = |p: &[u32]| catalog_inputs(p, 0, [0x302, 0x302, 4, 0xc0000, 0, 0]);
    let mut wqm = words.to_vec();
    wqm.insert(11, 0xbefe046a);
    wqm.splice(5..5, [0xbeea047e, 0xbefe0a7e]);
    let c = launch(&wqm).expect("pixel store coverage");
    assert!(launch(&words).is_ok());
    wqm[13] = 0xbefe0468;
    assert!(launch(&wqm).is_err());
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".pixel_store"));
    println!("PIXSTORE_BEGIN\n{text}\nPIXSTORE_END");
    for (index, replacement) in [
        (4, 0xbf800000),
        (5, 0x7e080f00),
        (11, 0xbefe0a7e),
        (12, 0xf0200708),
        (13, 0x00040805),
        (13, 0x00080804),
    ] {
        let mut bad = words;
        bad[index] = replacement;
        assert!(launch(&bad).is_err(), "changed word {index}");
    }
    let mut divergent = words;
    divergent[11] = 0xbeea247e;
    assert!(launch(&divergent).is_err_and(|reason| reason.contains("divergent EXEC")));
    let mut unmasked = words.to_vec();
    unmasked.remove(11);
    assert!(launch(&unmasked).is_ok());
}

#[test]
fn biased_position_sample_uses_the_combined_2d_view() {
    let words = [
        0xbe90_047e,
        0xbefe_0a7e,
        0x7e0a_020e,
        0x100c_040c,
        0x100e_060d,
        0x1016_040e,
        0xf094_0709,
        0x0040_0805,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    for mask in [3, 7] {
        let mut words = words;
        words[6] = 0xf094_0009 | mask << 8;
        if mask == 3 {
            words[11] = 0x5e02_170b;
        }
        let c = catalog(&words, 4, 0x302, 0x302, 15).unwrap();
        assert_eq!(c.entries.first_key_value().unwrap().0.requirements, 19);
        assert!(catalog(&words, 4, 0x302, 0x302, 14).is_err());
    }
}

#[test]
fn a16_array_rg_proves_the_selected_layer_register() {
    for (sample, pack) in [(0xf080_032b, 0x5e08_0f05), (0xf080_0329, 0x5e0e_0f05)] {
        let mut words = vec![
            0xbe90_047e,
            0xbefe_0a7e,
            0x100c_040c,
            0x100e_060d,
            0x5e0c_0f06,
            0x7e0a_020e,
            0x7e0e_020c,
            pack,
            sample,
            0x4040_0806,
        ];
        if sample & 2 != 0 {
            words.push(4);
        }
        words.extend([
            0xbf8c_3f70,
            0xbefe_0410,
            0x5e00_1308,
            0xf800_1c0f,
            0xffff_0000,
            0xbf81_0000,
        ]);
        let c = catalog(&words, 4, 0x302, 0x302, 15).unwrap();
        assert_eq!(
            c.entries.first_key_value().unwrap().0.requirements,
            19 | (1 << 29)
        );
        words[7] ^= 0x0006_0000;
        assert!(catalog(&words, 4, 0x302, 0x302, 15).is_err());
    }
}

#[test]
fn a16_nsa_array_uses_a_layered_view_and_requires_a_packed_layer() {
    let mut words = [
        0xbe90_047e,
        0xbefe_0a7e,
        0x100c_040c,
        0x100e_060d,
        0x5e0c_0f06,
        0x7e0a_020e,
        0x7e0e_020c,
        0x5e08_0f05,
        0x1016_040e,
        0xf080_072b,
        0x4040_0806,
        4,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    let c = catalog(&words, 4, 0x302, 0x302, 15).unwrap();
    assert_eq!(
        c.entries.first_key_value().unwrap().0.requirements,
        19 | (1 << 29)
    );
    words[11] = 7;
    assert!(catalog(&words, 4, 0x302, 0x302, 15).is_err());
}

#[test]
fn a16_point_uses_a_2d_view_and_requires_the_packed_coordinate() {
    let mut words = [
        0xbe90_047e,
        0xbefe_0a7e,
        0x100c_040c,
        0x100e_060d,
        0x5e0c_0f06,
        0x1016_040e,
        0xf080_0b09,
        0x4040_0806,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    let c = catalog(&words, 4, 0x302, 0x302, 15).unwrap();
    assert_eq!(c.entries.first_key_value().unwrap().0.requirements, 19);
    words[4] = 0x100c_040c;
    assert!(catalog(&words, 4, 0x302, 0x302, 15).is_err());
}

#[test]
fn contiguous_array_uses_a_layered_view_for_partial_masks() {
    let words = [
        0xbe90_047e,
        0xbefe_0a7e,
        0x100c_040c,
        0x100e_060d,
        0x7e10_020e,
        0x1016_040e,
        0xf080_0729,
        0x0040_0806,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    let c = catalog(&words, 4, 0x302, 0x302, 15).unwrap();
    assert_eq!(
        c.entries.first_key_value().unwrap().0.requirements,
        19 | (1 << 29)
    );
    assert!(catalog(&words, 4, 0x302, 0x302, 14).is_err());
}

#[test]
fn graphics_cfg_decodes_back_edges_and_preserves_holes() {
    let scan = |words: &[u32]| {
        let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        super::graphics_reachable(&data)
    };
    let shader = [
        0xbf82_0002,
        0xffffffff,
        0xffff_ffff,
        0xbf07_8000,
        0xbf85_fffe,
        0xbf81_0000,
        0,
    ];
    let (code, program) = scan(&shader).unwrap();
    assert_eq!(code, shader[..6]);
    assert_eq!(program[1].name(), "S_ENDPGM");
    assert_eq!(program[2].name(), "S_ENDPGM");
    assert_eq!(program[4].name(), "S_CBRANCH_SCC1");
    assert!(scan(&[0xbf82_ffff]).is_err());
    assert!(scan(&[0xf800_180f, 0xbf81_0000, 0xbf85_fffe, 0xbf81_0000]).is_err());
    assert!(scan(&[0xbf85_fffe, 0xbf81_0000]).is_err());
}

#[test]
fn nsa_array_requires_a_distinct_layered_binding() {
    let mut words = [
        0xbe90_047e,
        0xbefe_0a7e,
        0x100c_040c,
        0x100a_060d,
        0x7e08_020e,
        0x1012_040e,
        0x1014_060e,
        0x1016_040e,
        0xf080_0a2b,
        0x0040_0806,
        0x405,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    for mask in [1, 2, 3, 4, 6, 7, 8, 10] {
        words[8] = 0xf080_002b | (mask << 8);
        let c = catalog(&words, 4, 0x302, 0x302, 15).unwrap();
        assert_eq!(
            c.entries.first_key_value().unwrap().0.requirements,
            19 | (1 << 29)
        );
    }
    assert!(catalog(&words, 4, 0x302, 0x302, 14).is_err());
}

fn compile(words: &[u32]) -> Result<usize, String> {
    launch(words, 9, 2, 2)
}

fn launch(words: &[u32], colour: u32, ena: u32, addr: u32) -> Result<usize, String> {
    catalog(words, colour, ena, addr, 4).map(|c| c.entries.len())
}

fn catalog(words: &[u32], colour: u32, ena: u32, addr: u32, users: u32) -> Result<Catalog, String> {
    catalog_mode(words, colour, ena, addr, users, 0xc0000)
}

fn catalog_mode(
    words: &[u32],
    colour: u32,
    ena: u32,
    addr: u32,
    users: u32,
    mode: u32,
) -> Result<Catalog, String> {
    catalog_bary(words, colour, ena, addr, users, mode, 0)
}

fn catalog_bary(
    words: &[u32],
    colour: u32,
    ena: u32,
    addr: u32,
    users: u32,
    mode: u32,
    bary: u32,
) -> Result<Catalog, String> {
    catalog_inputs(words, colour, [ena, addr, users, mode, bary, 1])
}

fn catalog_inputs(words: &[u32], colour: u32, fields: [u32; 6]) -> Result<Catalog, String> {
    catalog_inputs_with_bary(words, colour, fields, 0x1b8)
}

fn catalog_inputs_with_bary(
    words: &[u32],
    colour: u32,
    fields: [u32; 6],
    bary_register: u32,
) -> Result<Catalog, String> {
    catalog_inputs_full(words, colour, fields, bary_register, 0).map_err(legacy_reason)
}

fn legacy_reason(mut reason: String) -> String {
    if let Some(at) = reason.find("; image: ") {
        reason.truncate(at);
    }
    reason
}

fn sampled_catalog(words: &[u32], colour: u32, fields: [u32; 6]) -> Result<Catalog, String> {
    catalog_inputs_full(words, colour, fields, 0x1b8, 0)
}

fn catalog_z(words: &[u32], colour: u32, fields: [u32; 6], z: u32) -> Result<Catalog, String> {
    catalog_inputs_full(words, colour, fields, 0x1b8, z).map_err(legacy_reason)
}

fn catalog_inputs_full(
    words: &[u32],
    colour: u32,
    fields: [u32; 6],
    bary_register: u32,
    z: u32,
) -> Result<Catalog, String> {
    let (blob, data) = pixel_fixture(words, colour, fields, bary_register, z);
    let mut catalog = Catalog::default();
    catalog.lower_with_options(&[(0, &blob)], 0, 256, &blob[..96], &data, false)?;
    Ok(catalog)
}

fn pixel_fixture(
    words: &[u32],
    colour: u32,
    fields: [u32; 6],
    bary_register: u32,
    z: u32,
) -> ([u8; 192], Vec<u8>) {
    let [ena, addr, users, mode, bary, control] = fields;
    let mut blob = [0u8; 192];
    blob[24..32].copy_from_slice(&72i64.to_le_bytes());
    blob[32..40].copy_from_slice(&112i64.to_le_bytes());
    blob[90] = 1;
    blob[92] = 4;
    for (bytes, value) in blob[96..].as_chunks_mut::<4>().0.iter_mut().zip([
        0x1c4u32,
        z,
        0x1c5,
        colour,
        0x1b3,
        ena,
        0x1b4,
        addr,
        0x1b6,
        control,
        bary_register,
        bary,
        8,
        0,
        9,
        0,
        10,
        mode,
        11,
        ((users & 31) << 1) | ((users & 32) << 22),
    ]) {
        *bytes = value.to_le_bytes();
    }
    let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    (blob, data)
}

#[test]
fn checked_row_build_option() {
    let words = [
        0xbe86_0385,
        0xf400_0100,
        0xfa00_3ffc,
        0xbf8c_c07f,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffa,
        0x7e08_0204,
        0xf800_180f,
        0x0404_0404,
        0xbf81_0000,
    ];
    let (blob, data) = pixel_fixture(&words, 9, [0x302, 0x302, 2, 0xc0000, 0, 1], 0x1b8, 0);
    let mut catalog = Catalog::default();
    let result = catalog.lower(&[(0, &blob)], 0, 256, &blob[..96], &data);
    if !cfg!(feature = "checked-pixel-rows") {
        assert!(result.is_err());
        return;
    }
    result.unwrap();
    let mut source = String::new();
    assert_eq!(catalog.emit(&mut source).unwrap(), ("graphics", 1));
    assert!(source.contains(".checked = &ps_sites0"));
    assert!(source.contains(".profile = 1, .color_mask = 15, .binding = "));
    if let Some(path) = std::env::var_os("RELIFT_CHECKED_ROW_FIXTURE") {
        let limit = relift_gpu_amdgpu::lower::CheckedSite::LIMIT;
        let fixture = format!("{source}enum {{ checked_compiler_limit = {limit} }};\n");
        relift_cache::write_if_changed(std::path::Path::new(&path), fixture.as_bytes()).unwrap();
    }
    let table = source
        .split_once("ps_checked0[] = {")
        .unwrap()
        .1
        .split_once('}')
        .unwrap()
        .0
        .trim()
        .split_terminator(',')
        .map(|word| word.trim().trim_end_matches('u').parse::<u32>().unwrap())
        .collect::<Vec<_>>();
    let (_, module) = catalog.entries.values().next().unwrap();
    assert_eq!(&table[4..7], &[0, 0x3ffc, 1]);
    assert_eq!(table.len(), 9);
    assert_eq!(table[3] as usize, module.len());
}

#[test]
fn mrtz_32_r_is_frag_depth_without_a_colour_output() {
    let code = [0x7e0002ff, 0x3e800000, 0xf8001881, 0, 0xbf810000];
    let fields = [0x302, 0x302, 0, 0xc0000, 0, 0];
    let compiled = catalog_z(&code, 0, fields, 1).unwrap();
    let (key, (_, module)) = compiled.entries.first_key_value().unwrap();
    assert_eq!(key.colour, 0);
    assert!(
        module
            .windows(4)
            .any(|w| w[0] == 0x40047 && w[2..] == [11, 22])
    );
    assert!(module.windows(3).any(|w| w[0] == 0x30010 && w[2] == 12));
    let mut text = String::new();
    compiled.emit(&mut text).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_ONLY_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    } else {
        assert_eq!(
            text,
            include_str!("../../../../../../runtime/guests/orbis/tests/depth_only.inc")
        );
    }
}

#[test]
fn mrtz_32_r_refuses_unproven_depth_only_forms() {
    let code = [0x7e0002ff, 0x3e800000, 0xf8001881, 0, 0xbf810000];
    let fields = [0x302, 0x302, 0, 0xc0000, 0, 0];
    let reject = |words: &[u32], color, launch, z, name| {
        assert!(
            catalog_z(words, color, launch, z)
                .err()
                .unwrap()
                .contains(name)
        );
    };
    reject(&code, 0, fields, 2, "SPI_SHADER_Z_FORMAT");
    reject(&code, 9, fields, 1, "mixed MRTZ and color exports");
    for (ena, addr) in [(0x2302, 0x2302), (0x302, 0x702), (0xb02, 0xb02)] {
        reject(
            &code,
            0,
            [ena, addr, 0, 0xc0000, 0, 0],
            1,
            "depth-only launch",
        );
    }
    for flip in [2, 1 << 8, 1 << 10, 1 << 11, 1 << 12] {
        let mut bad = code;
        bad[2] ^= flip;
        reject(&bad, 0, fields, 1, "final MRTZ R export");
    }
    for bits in [1, 0x3f800001, 0x7fc00000, 0xbf000000] {
        let mut bad = code;
        bad[1] = bits;
        reject(&bad, 0, fields, 1, "MRTZ R source");
    }
    let mut bad = code;
    bad[3] = 1;
    reject(&bad, 0, fields, 1, "MRTZ R source");
}

#[test]
fn mrtz_discard_skips_the_depth_store_on_retired_lanes() {
    let code = [
        0x7e0802f2, 0x7c220800, 0xbf880005, 0x7e0802ff, 0x3e800000, 0xf8001881, 4, 0xbf810000,
        0xf8001890, 0, 0xbf810000,
    ];
    let fields = [0x302, 0x302, 1, 0xc0000, 0, 0];
    let compiled = catalog_z(&code, 0, fields, 1).unwrap();
    let (key, (_, module)) = compiled.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384);
    assert!(
        module
            .windows(4)
            .any(|w| w[0] == 0x40047 && w[2..] == [11, 22])
    );
    assert!(module.contains(&0x0001_00fc));
    let mut bad = code;
    bad[4] = 0x7fc00000;
    assert!(
        catalog_z(&bad, 0, fields, 1)
            .err()
            .unwrap()
            .contains("MRTZ R source")
    );
    let mut text = String::new();
    compiled.emit(&mut text).unwrap();
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_DISCARD_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    } else {
        assert_eq!(
            text,
            include_str!("../../../../../../runtime/guests/orbis/tests/depth_discard.inc")
        );
    }
}

#[test]
fn mrtz_empty_exit_retires_only_the_rejected_positions() {
    let code = [
        0xf4080300, 0xfa000000, 0xbf8cc07f, 0x7c02040c, 0x8aea6a7e, 0xbf840004, 0xbefe046a,
        0xf8001881, 4, 0xbf810000, 0xbefe0480, 0xf8001880, 0, 0xbf810000,
    ];
    let fields = [0x702, 0x702, 2, 0x2c0000, 0, 0];
    let rows = catalog_z(&code, 0, fields, 1).expect("MRTZ waited threshold and empty exit");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 8192 | 16384);
    assert_eq!(rows.pixel_snapshots[key].word_count(), 4);
    assert!(spv.contains(&0x100fc));
    assert!(spv.windows(3).any(|w| w[0] == 0x30010 && w[2] == 12));
    assert!(!spv.windows(3).any(|w| w[0] == 0x30010 && w[2] == 9));
    for (at, replacement) in [
        (2, 0xbf800000),
        (3, 0x7c020410),
        (4, 0x8aea7e6a),
        (5, 0xbf840005),
        (5, 0xbf850004),
        (6, 0xbefe040c),
        (7, 0xf8001081),
        (7, 0xf8000881),
        (8, 2),
        (10, 0xbefe0481),
        (11, 0xf8001881),
        (11, 0xf8001080),
        (11, 0xf8000880),
        (11, 0xf8001890),
        (11, 0xf8001c80),
    ] {
        let mut bad = code;
        bad[at] = replacement;
        assert!(catalog_z(&bad, 0, fields, 1).is_err(), "word {at}");
    }
    for (at, replacement) in [(3, 0xc0000), (5, 0x8000), (5, 1)] {
        let mut bad = fields;
        bad[at] = replacement;
        assert!(catalog_z(&code, 0, bad, 1).is_err());
    }
    for (at, extra) in [
        (3, &[0xbefe0480][..]),
        (3, &[0xbf840001][..]),
        (6, &[0xf4080300, 0xfa000000][..]),
        (11, &[0xbf800000][..]),
    ] {
        let mut bad = code.to_vec();
        if at == 6 {
            bad[5] += extra.len() as u32;
        }
        bad.splice(at..at, extra.iter().copied());
        assert!(catalog_z(&bad, 0, fields, 1).is_err());
    }
    for half in [106, 107] {
        let mut data = code.to_vec();
        data[3] = 0x7c020400 | half;
        data.splice(
            3..3,
            [
                0xf4200006 | half << 6,
                0xfa000000,
                0xbf8cc07f,
                0x81008100 | half << 16 | half,
                0x87008f00 | half << 16 | half,
            ],
        );
        catalog_z(&data, 0, fields, 1).expect("waited VCC data before LT_F32 retirement");
        for (at, replacement) in [
            (5, 0xbf800000),
            (8, 0x7c080400 | half),
            (8, 0x7c020400 | (half ^ 1)),
            (9, 0x8aea6a6a),
        ] {
            let mut bad = data.clone();
            bad[at] = replacement;
            assert!(catalog_z(&bad, 0, fields, 1).is_err());
        }
        data.insert(9, 0x87108100 | half);
        assert!(catalog_z(&data, 0, fields, 1).is_err());
    }
    let mut partial = code.to_vec();
    partial[3] = 0x7c02046a;
    partial.splice(3..3, [0xf4201a86, 0xfa000000, 0xbf8cc07f]);
    partial.insert(7, 0x876b810c);
    assert!(catalog_z(&partial, 0, fields, 1).is_err());
    let mut indexed = code.to_vec();
    indexed.splice(3..3, [0x8710810c, 0xf4200506, 0x20000000, 0xbf8cc07f]);
    assert!(
        catalog_z(&indexed, 0, fields, 1)
            .err()
            .unwrap()
            .contains("unavailable scalar S_BUFFER_LOAD_DWORD index")
    );
    let mut literal = code.to_vec();
    literal.splice(3..3, [0x8110ff0c, 0x1234, 0x8710ff10, 0xffff]);
    catalog_z(&literal, 0, fields, 1).expect("SOP2 literal add and mask");
    let mut back = code;
    back[5] = 0xbf84fffa;
    assert!(catalog_z(&back, 0, fields, 1).is_err());
    let mut fixture = code.to_vec();
    fixture[3] = 0x7c02046a;
    fixture.splice(
        3..3,
        [
            0xf4201a86, 0xfa000000, 0xbf8cc07f, 0x816a806a, 0x876aff6a, 0x7fffffff,
        ],
    );
    let rows = catalog_z(&fixture, 0, fields, 1).expect("VCC buffer threshold for window Z");
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    let text = text
        .replace(", false },", ", false, 0, 0, 0 },")
        .replace(", true },", ", true, 0, 0, 0 },");
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_RETIRE_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    } else {
        assert_eq!(
            text,
            include_str!("../../../../../../runtime/guests/orbis/tests/depth_retire.inc")
        );
    }
}

#[test]
fn mrtz_waited_threshold_is_snapshotted_before_depth_test() {
    let mut code = [
        0xf4080100, 0xfa000000, 0xbf8cc07f, 0x7e0202ff, 0x3e800000, 0x7e0402ff, 0x3ec00000,
        0x7e060204, 0x7e084104, 0x7c0c0704, 0x020a0501, 0xf8001881, 5, 0xbf810000,
    ];
    let fields = [0x702, 0x702, 2, 0xc0000, 0, 0];
    let compiled = catalog_z(&code, 0, fields, 1).unwrap();
    assert_eq!(compiled.pixel_snapshots.len(), 1);
    let snapshot = compiled.pixel_snapshots.values().next().unwrap();
    assert_eq!(snapshot.word_count(), 4);
    code.swap(2, 7);
    assert!(catalog_z(&code, 0, fields, 1).is_err());
    code.swap(2, 7);
    code[0] = 0xf4041a80;
    for source in [106, 107] {
        code[7] = 0x7e060200 | source;
        catalog_z(&code, 0, fields, 1).expect("waited VCC word as uniform threshold");
    }
    let mut stale = code.to_vec();
    stale.remove(9);
    assert!(
        catalog_z(&stale, 0, fields, 1)
            .err()
            .unwrap()
            .contains("condition mask")
    );
    code[0] |= 1;
    assert!(catalog_z(&code, 0, fields, 1).is_err());
}

#[test]
fn mrtz_absolute_mac_clamps_snapshot_endpoints() {
    let code = [
        0xf4040100, 0xfa000000, 0xbf8cc07f, 0x7e0c02ff, 0xbf800000, 0x7e0a0280, 0xd51f8105,
        0x00000906, 0xf8001881, 5, 0xbf810000,
    ];
    let fields = [0x702, 0x702, 2, 0x2c0000, 0, 0];
    let compiled = catalog_z(&code, 0, fields, 1).unwrap();
    let mut text = String::new();
    compiled.emit(&mut text).unwrap();
    let text = text.replace(", false },", ", false, 0, 0, 0 },");
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_MAC_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    } else {
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../runtime/guests/orbis/tests/depth_mac.inc");
        assert_eq!(text, std::fs::read_to_string(path).unwrap());
    }
}

#[test]
fn mrtz_pos_z_reads_v4_and_exports_only_depth() {
    let code = [
        0xf4041a80, 0xfa000000, 0xbf8cc07f, 0x7e0c02ff, 0x3d800000, 0x100e04f9, 0x06062606,
        0x7e0202ff, 0x3e800000, 0x7e0402ff, 0x3ec00000, 0x7e06406a, 0x06080f04, 0x7c0c0704,
        0x020a0501, 0x7e1002ff, 0xffc00000, 0x7e1202ff, 1, 0x7e1402ff, 0x7f7fffff, 0x7e1602ff,
        0xbf800000, 0x7e180280, 0xd51f810c, 0x00021108, 0xd51f810c, 0x00021509, 0xd51f810c,
        0x00020b0b, 0xf8001881, 12, 0xbf810000,
    ];
    let fields = [0x702, 0x702, 2, 0x2c0000, 0, 0];
    for (at, bit) in [(24, 9), (25, 29), (25, 27), (28, 15)] {
        let mut bad = code;
        bad[at] ^= 1 << bit;
        assert!(catalog_z(&bad, 0, fields, 1).is_err());
    }
    for mode in [0xc0000, 0xac0000, 0x2f0000, 0x2c1000] {
        let mut bad = fields;
        bad[3] = mode;
        assert!(catalog_z(&code, 0, bad, 1).is_err());
    }
    let compiled = catalog_z(&code, 0, fields, 1).unwrap();
    let (key, (_, module)) = compiled.entries.first_key_value().unwrap();
    assert_eq!(key.inputs, 0x702);
    for builtin in [15, 22] {
        assert!(
            module
                .windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [11, builtin])
        );
    }
    assert!(!module.windows(4).any(|w| w[0] == 0x40047 && w[2] == 30));
    for source in [0, 13] {
        let mut wrong = code;
        wrong[12] = wrong[12] & !255 | source;
        assert!(
            catalog_z(&wrong, 0, fields, 1)
                .err()
                .unwrap()
                .contains("undefined VGPR")
        );
    }
    let mut text = String::new();
    compiled.emit(&mut text).unwrap();
    let text = text.replace(", false },", ", false, 0, 0, 0 },");
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_POS_Z_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    } else {
        assert_eq!(
            text,
            include_str!("../../../../../../runtime/guests/orbis/tests/depth_pos_z.inc")
        );
    }
}

#[test]
fn mrtz_lane_zero_broadcast_needs_whole_quad_producers() {
    let code = [
        0xbefc0302, 0xbe82047e, 0xbefe0a7e, 0xc8100000, 0xc8110001, 0x7e0c02fa, 0xff080004,
        0x7c0c0d02, 0x7e0802ff, 0x3ec00000, 0x7e0402ff, 0x3e800000, 0x020a0504, 0xbefe0402,
        0xf8001881, 5, 0xbf810000,
    ];
    let fields = [0x302, 0x302, 2, 0x2c0000, 1 << 24, 1];
    let rows = catalog_z(&code, 0, fields, 1).unwrap();
    let (key, (_, module)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 256 | 2048);
    for mode in [5088, 5089, 6023] {
        assert!(module.windows(3).any(|w| w[0] == 0x30010 && w[2] == mode));
    }
    for bit in [8, 18, 19, 20, 24, 28] {
        let mut bad = code;
        bad[6] ^= 1 << bit;
        assert!(catalog_z(&bad, 0, fields, 1).is_err());
    }
    let mut bad = code;
    bad[6] = 0xff080007;
    assert!(catalog_z(&bad, 0, fields, 1).is_err());
    bad = code;
    bad[2..5].rotate_left(1);
    assert!(catalog_z(&bad, 0, fields, 1).is_err());
    let mut sub = code.to_vec();
    sub.splice(7..7, [0x080e0cfa, 0xff085504, 0x7c080ef9, 0x06068806]);
    catalog_z(&sub, 0, fields, 1).expect("quad lane one minus lane zero and explicit mask");
    for (at, flip) in [(7, 1 << 13), (8, 1 << 18), (8, 1 << 19), (10, 1 << 8)] {
        let mut bad = sub.clone();
        bad[at] ^= flip;
        assert!(catalog_z(&bad, 0, fields, 1).is_err());
    }
}

#[test]
fn mrtz_dword_compare_and_select_require_a_live_mask_and_bounded_arms() {
    let mut code = [
        0x7e0a02ff, 0x3e800000, 0x7e0c02ff, 0x3ec00000, 0x7c0206f9, 0x06060002, 0x020e0cf9,
        0x06060605, 0xf8001881, 7, 0xbf810000,
    ];
    let fields = [0x702, 0x702, 0, 0xc0000, 0, 0];
    catalog_z(&code, 0, fields, 1).unwrap();
    for bad in [0x06160605, 0x06060505, 0x06060609, 0x0686066a] {
        code[7] = bad;
        assert!(catalog_z(&code, 0, fields, 1).is_err());
    }
    code[7] = 0x06060605;
    code[5] = 0x06050002;
    assert!(catalog_z(&code, 0, fields, 1).is_err());
}

#[test]
fn mrtz_window_x_dword_multiply_needs_a_proven_unit_clamp() {
    let mut code = [
        0xf4041a80, 0xfa000000, 0xbf8cc07f, 0x100a04f9, 0x0686266a, 0xf8001881, 5, 0xbf810000,
    ];
    let fields = [0x302, 0x302, 2, 0x2c0000, 0, 0];
    let rows = catalog_z(&code, 0, fields, 1).unwrap();
    let (key, (_, module)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 8192);
    assert!(!module.windows(2).any(|w| w == [0x20011, 5284]));
    for bad in [0x0686066a, 0x0686256a, 0x06862668, 0x068626ff] {
        code[4] = bad;
        assert!(catalog_z(&code, 0, fields, 1).is_err());
    }
}

#[test]
fn mrtz_center_preserves_live_window_coordinates_until_overwrite() {
    for source in [2, 3] {
        let mut code = [
            0xbefc0302,
            0xbe82047e,
            0xbefe0a7e,
            0xc8100000,
            0xc8110001,
            0x7c0c0900 | source,
            0x7e0802ff,
            0x3ec00000,
            0x7e0402ff,
            0x3e800000,
            0x020a0504,
            0xbefe0402,
            0xf8001881,
            5,
            0xbf810000,
        ];
        let fields = [0x302, 0x302, 2, 0x2c0000, 1 << 24, 1];
        let rows = catalog_z(&code, 0, fields, 1).unwrap();
        let (_, (_, module)) = rows.entries.first_key_value().unwrap();
        assert!(
            module
                .windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [11, 15])
        );
        code.swap(0, 1);
        assert!(catalog_z(&code, 0, fields, 1).is_err());
        code.swap(0, 1);
        code[5] = 0x7c0c0906;
        assert!(catalog_z(&code, 0, fields, 1).is_err());
    }
}

#[test]
fn mrtz_center_only_projects_restored_wqm() {
    let code = [
        0xbefc0302, 0xbe82047e, 0xbefe0a7e, 0x7e0c02fa, 0xff080002, 0x080e04fa, 0xff085502,
        0x7c020e80, 0xc8080000, 0xc8090001, 0xf4040100, 0xfa000000, 0xbf8cc07f, 0x7e064004,
        0x7e0802ff, 0x3ec00000, 0x7e0402ff, 0x3e800000, 0x020a0504, 0xbefe0402, 0xf8001881, 5,
        0xbf810000,
    ];
    let fields = [0x302, 0x302, 2, 0x2c0000, 1 << 24, 1];
    let compiled = catalog_z(&code, 0, fields, 1).unwrap();
    let (key, _) = compiled.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 256 | 2048);
    let mut text = String::new();
    compiled.emit(&mut text).unwrap();
    let text = text.replace(", false },", ", false, 0, 0, 0 },");
    if let Some(path) = std::env::var_os("RELIFT_DEPTH_CENTER_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    } else {
        assert_eq!(
            text,
            include_str!("../../../../../../runtime/guests/orbis/tests/depth_center.inc")
        );
    }
    for (at, invalid, reason) in [
        (9, 0xc8090101, "P2 attribute mismatch"),
        (14, 0x7e084102, "MRTZ R source"),
        (18, 0x020a1104, "undefined VGPR"),
        (19, 0xbefe0404, "EXEC restore"),
    ] {
        let mut bad = code.to_vec();
        bad[at] = invalid;
        if at == 14 {
            bad.remove(15);
        }
        assert!(
            catalog_z(&bad, 0, fields, 1)
                .err()
                .unwrap()
                .contains(reason)
        );
    }
}

#[test]
fn mixed_mrt_pixels() {
    let code = [
        0x7e0002ff, 0x38003c00, 0x7e0202ff, 0x3c003400, 0x7e0402ff, 0x3e800000, 0xf800140f, 0x0100,
        0xf8000413, 1, 0xf8000821, 2, 0xbf810000,
    ];
    let rows = catalog_inputs(&code, 0x144, [2, 2, 10, 0x2c0000, 1 << 24, 0]).unwrap();
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    assert_eq!(
        data,
        include_str!("../../../../../../runtime/guests/orbis/tests/mixed_mrt.inc")
    );
}

#[test]
fn prefetch_between_independent_moves_keeps_register_proof() {
    let mut words = [
        0x7e0002ff, 0x38003c00, 0xbfa00001, 0x7e0202ff, 0x3c003400, 0x7e0402ff, 0x3e800000,
        0xf800140f, 0x0100, 0xf8000413, 1, 0xf8000821, 2, 0xbf810000,
    ];
    let fields = [2, 2, 10, 0x2c0000, 1 << 24, 0];
    let plain: Vec<_> = words[..2].iter().chain(&words[3..]).copied().collect();
    let plain = catalog_inputs(&plain, 0x144, fields).expect("baseline independent moves");
    let hinted = catalog_inputs(&words, 0x144, fields)
        .expect("instruction prefetch preserves independent moves");
    let (_, (_, plain_spv)) = plain.entries.first_key_value().unwrap();
    let (_, (_, hinted_spv)) = hinted.entries.first_key_value().unwrap();
    assert_eq!(plain_spv, hinted_spv);
    words[5] = 0x7e040305;
    words[6] = 0xbf800000;
    assert!(catalog_inputs(&words, 0x144, fields).is_err());
}

#[test]
fn launch_partial_and_mixed_mrt_masks() {
    for (fmt, exp, mask) in [(0x14, 0xf8000811, 0x1f), (0x44, 0xf8000c13, 0x3f)] {
        let mut words = [0x7e000280, 0xf800140f, 0, exp, 0, 0xbf810000];
        let rows = catalog(&words, fmt, 2, 2, 4).unwrap();
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        assert!(text.contains(&format!(".shader_mask = {mask}u")));
        for flip in [1, 16, 1024, 2048, 4096] {
            words[3] = exp ^ flip;
            assert!(catalog(&words, fmt, 2, 2, 4).is_err());
        }
    }
}

#[test]
fn cdbgsys_pixel_preserves_interpolation() {
    let mut p = [
        0xbf970008, 0xbefc0304, 0xc8080000, 0xc8090001, 0xc80c0300, 0xc80d0301, 0xf8001803, 0x0302,
        0xbf810000, 0xbe8e210e, 0xbf82fff6,
    ];
    let debug = catalog(&p, 2, 2, 2, 4).unwrap();
    p[0] = 0xbf800000;
    let plain = catalog(&p[..9], 2, 2, 2, 4).unwrap();
    assert!(!debug.entries.is_empty());
    assert!(debug.entries.values().eq(plain.entries.values()));
}

fn discard_loop_words() -> Vec<u32> {
    vec![
        0x7e08_02f2,
        0x7e0a_0280,
        0x7e0e_0280,
        0xbe86_03c1,
        0xbe88_03c4,
        0xbe8a_037e,
        0x7da2_0cf9,
        0x8686_0008,
        0x7c22_08f0,
        0xbf88_0005,
        0x060a_0af0,
        0x7c02_0af0,
        0x8a0a_6a0a,
        0x8108_8108,
        0xbf82_fff7,
        0xbefe_030a,
        0xbf88_0003,
        0xf800_180f,
        0x0407_0704,
        0xbf81_0000,
        0xf800_1890,
        0,
        0xbf81_0000,
    ]
}

fn guarded_loop_words() -> Vec<u32> {
    let mut words = discard_loop_words();
    words[4] = 0xbe88_03c2;
    words[18] = 0x0404_0404;
    words.insert(5, words[8]);
    words.splice(0..1, DISCARD_GUARDED_LOADS[..10].iter().copied());
    words
}

#[test]
fn pixel_discard_loop_snapshot() {
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 3, 0xc0000, 0, 0x8000]);
    let mut words = guarded_loop_words();
    let rows = build(&words).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384 | 8192);
    assert!(spv.contains(&0x0004_00f6));
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 2);
    let mut c = String::new();
    plan.emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 3, 1, 1, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 3, 1, 1, false }"));
    for (at, bad) in [(1, 0xbf060202), (2, 0xbf880007), (7, 0xbf8cc17f)] {
        let old = std::mem::replace(&mut words[at], bad);
        assert!(build(&words).is_err());
        words[at] = old;
    }
}

fn invariant_loop_words() -> Vec<u32> {
    let mut words = discard_loop_words();
    words[14] = 0xbf82_fff4;
    words.splice(6..6, [0xf400_0300, 0xfa00_0000, 0xbf8c_c07f]);
    words[13] = 0x060a_0a0c;
    words[21] = 0x0404_0404;
    words
}

#[test]
fn pixel_discard_loop_invariant_address() {
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 3, 0xc0000, 0, 0x8000]);
    let mut words = invariant_loop_words();
    let rows = build(&words).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].word_count(), 1);
    assert!(spv.contains(&0x0004_00f6));
    for (at, bad) in [
        (6, 0xf400_0000),
        (6, 0xf400_0280),
        (7, 0x1000_0000),
        (8, 0xbf8c_c17f),
    ] {
        let old = std::mem::replace(&mut words[at], bad);
        assert!(build(&words).is_err());
        words[at] = old;
    }
    let mut skipped = discard_loop_words();
    skipped[9] = 0xbf88_0008;
    skipped[14] = 0xbf82_fff4;
    skipped.splice(10..10, [0xf400_0300, 0xfa00_0000, 0xbf8c_c07f]);
    assert!(
        build(&skipped)
            .err()
            .unwrap()
            .contains("conditional scalar read")
    );
    words[7] = 0x1000_0000;
    assert!(
        build(&words)
            .err()
            .unwrap()
            .contains("scalar index not invariant")
    );
}

fn scalar_gate_words() -> Vec<u32> {
    let mut words = discard_loop_words();
    words[6..9].copy_from_slice(&[0xbf0a_0608, 0x3606_0cfd, 0x7daa_0680]);
    words.splice(5..5, [0x7e0c_0281, 0x7e06_0280]);
    words
}

fn loop_array_words() -> Vec<u32> {
    let mut words = scalar_gate_words();
    words[3] = 0xbe86_0388;
    words[4..7].rotate_left(1);
    words[6] = 0xbe88_0380;
    words[12] = 0x060a_0a0c;
    words[15] = 0x8108_8408;
    words[16] = 0xbf82_fff4;
    words[20] = 0x0404_0404;
    words.splice(8..8, [0xf420_0300, 0x1000_0000, 0xbf8c_c07f]);
    words
}

#[test]
fn pixel_discard_loop_array() {
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut words = loop_array_words();
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let plan = super::snapshot::prove_discard(&program, 4, false).unwrap();
    assert_eq!(plan.word_count(), 3);
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 4, 0xc0000, 0, 0x8000]);
    let rows = build(&words).unwrap();
    let mut c = String::new();
    rows.emit(&mut c).unwrap();
    for offset in [0, 4, 8] {
        assert!(c.contains(&format!("{{ 1, 1, {offset}, 0, 0, 0, 0, 0, true }}")));
    }
    for (at, bad) in [
        (3, 0xbe86_0302),
        (6, 0xbe88_0384),
        (8, 0xf400_0300),
        (8, 0xf420_0200),
        (8, 0xf424_0300),
        (9, 0x100f_fffc),
        (10, 0xbf8c_c17f),
        (18, 0x8108_8208),
    ] {
        let old = std::mem::replace(&mut words[at], bad);
        assert!(build(&words).is_err(), "word {at}");
        words[at] = old;
    }
}

#[test]
fn pixel_discard_scalar_gate() {
    let mut words = scalar_gate_words();
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 0, 0xc0000, 0, 0x8000]);
    let rows = build(&words).unwrap();
    let (_, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert!(spv.contains(&0x0004_00f6));
    words[9] = 0x3806_0cfd;
    assert_eq!(
        build(&words).err().as_deref(),
        Some("pixel discard loop progress unproved")
    );
}

fn scalar_exit_words() -> Vec<u32> {
    let mut words = discard_loop_words();
    words[6..10].copy_from_slice(&[0x7c22_08f0, 0x7e0e_0280, 0xbf0a_0908, 0xbf84_0005]);
    words.insert(5, 0xbe89_0306);
    words
}

#[test]
fn pixel_discard_scalar_exit() {
    let mut words = scalar_exit_words();
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 0, 0xc0000, 0, 0x8000]);
    let rows = build(&words).unwrap();
    let (_, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert!(spv.contains(&0x0004_00f6));
    words[9] = 0xbf0b_0908;
    assert_eq!(
        build(&words).err().as_deref(),
        Some("pixel discard loop progress unproved")
    );
}

fn addk_limit_words(delta: u16) -> Vec<u32> {
    let mut words = scalar_exit_words();
    words[10] = 0xbf84_0006;
    words.insert(14, 0xb789_0000 | u32::from(delta));
    words[16] = 0xbf82_fff6;
    words
}

#[test]
fn pixel_discard_addk_limit() {
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 0, 0xc0000, 0, 0x8000]);
    for delta in [0xfffd, 0] {
        let mut words = addk_limit_words(delta);
        let rows = build(&words).unwrap();
        let (_, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert!(spv.contains(&0x0004_00f6));
        words[14] = 0xb788_ffff;
        assert_eq!(
            build(&words).err().as_deref(),
            Some("pixel discard loop progress unproved")
        );
        words[14] = 0xb78a_0001;
        assert!(build(&words).is_err());
    }
}

#[test]
fn pixel_discard_mulk_limit() {
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 0, 0xc0000, 0, 0x8000]);
    for factor in [0, 1] {
        let mut words = addk_limit_words(0);
        words[14] = 0xb809_0000 | factor;
        let rows = build(&words).unwrap();
        let (_, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert!(spv.contains(&0x0004_00f6));
        words[14] = 0xb808_0000;
        assert_eq!(
            build(&words).err().as_deref(),
            Some("pixel discard loop progress unproved")
        );
        for bad in [0xb80a_0000, 0xb810_0000] {
            words[14] = bad;
            assert!(build(&words).is_err());
        }
    }
}

#[test]
fn pixel_discard_addk_snapshot() {
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 3, 0xc0000, 0, 0x8000]);
    let mut words = invariant_loop_words();
    words[12] = 0xbf88_0006;
    words[17] = 0xbf82_fff3;
    words.insert(13, 0xb78c_fffd);
    let rows = build(&words).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].word_count(), 1);
    assert!(spv.contains(&0x0004_00f6));
    for (at, bad) in [(8, 0xbf8c_c17f), (13, 0xb780_0001), (13, 0xb78a_0001)] {
        let old = std::mem::replace(&mut words[at], bad);
        assert!(build(&words).is_err(), "word {at}");
        words[at] = old;
    }
}

#[test]
fn pixel_discard_loop_end() {
    let words = discard_loop_words();
    let build = |words: &[u32]| catalog_inputs(words, 9, [0, 0, 0, 0xc0000, 0, 0x8000]);
    let rows = build(&words).unwrap();
    for reset in [0xc1, 0xc2] {
        let mut short = words.clone();
        short[4] = 0xbe88_0300 | reset;
        build(&short).unwrap();
    }
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.code, words);
    assert_eq!(key.requirements, 4 | 16384);
    let merge = spv.iter().position(|&w| w == 0x0004_00f6).unwrap();
    let kill = spv.iter().position(|&w| w == 0x0001_00fc).unwrap();
    assert!(merge < kill);
    for (index, bad) in [
        (4, 0xbe88_0380),
        (7, 0x8606_0008),
        (9, 0xbf89_0005),
        (12, 0x8a0a_6a7e),
        (13, 0x8108_8208),
        (15, 0xbefe_030b),
    ] {
        let mut changed = words.clone();
        changed[index] = bad;
        assert!(build(&changed).is_err());
    }
}

#[test]
fn discard_requires_all_single_target_channels() {
    let mut words = [
        0x7e0802f2, 0x7c2208f0, 0xbf880003, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0,
        0xbf810000,
    ];
    let launch = |p: &[u32]| catalog_inputs(p, 9, [0, 0, 0, 0xc0000, 0, 0]);
    launch(&words).expect("full discard color");
    for mask in 1..15 {
        words[3] = 0xf8001800 | mask;
        let Err(reason) = launch(&words) else {
            panic!("accepted partial discard mask {mask}");
        };
        assert!(reason.contains("partial single-target discard export"));
    }
}

#[test]
fn exact_alpha_test_is_cataloged_as_discard() {
    let words = [
        0x7e0802f2, 0x7c2208f0, 0xbf880003, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0,
        0xbf810000,
    ];
    let rows = catalog_inputs(&words, 9, [0, 0, 0, 0xc0000, 0, 0]).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384);
    assert!(spv[5..].contains(&0x0001_00fc));
}

const EXACT_DISCARD_MRT: [u32; 15] = [
    0x7e080200, 0x7e0002ff, 0x38003c00, 0x7e0202ff, 0x3c003400, 0x7e0402ff, 0x3e800000, 0x7c2208f0,
    0xbf880005, 0xf800140f, 0x0100, 0xf8000811, 2, 0xbf810000, 0xf8001890,
];

fn exact_discard_mrt_words() -> Vec<u32> {
    let mut words = EXACT_DISCARD_MRT.to_vec();
    words.extend([0, 0xbf810000]);
    words
}

#[test]
fn exact_discard_links_mixed_mrt_exports() {
    let words = exact_discard_mrt_words();
    let rows = catalog_inputs(&words, 0x14, [0, 0, 1, 0xc0000, 0, 0]).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 512 | 16384);
    assert!(spv[5..].contains(&0x0001_00fc));
    for location in 0..2 {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [30, location])
        );
    }
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 31u"));
}

pub(super) const ZERO_QUAD: [u32; 34] = [
    0xbefc0302, 0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e,
    0xc8200000, 0xc8210001, 0xd5480006, 0x02051105, 0x7d840cf9, 0x06868e81, 0x7e0c02f2, 0xbeea2d0e,
    0x8f6a8c6a, 0x881b6a1b, 0x100804ff, 0x3e000000, 0x7e0a02f0, 0xbefe040c, 0x7c2204ff, 0x41880000,
    0xbf880006, 0xf0800f09, 0x00c40804, 0xbf8c3f70, 0xf800180f, 0x0b0a0908, 0xbf810000, 0xf8001890,
    0, 0xbf810000,
];

#[test]
fn discard_half_after_kill() {
    let mut words = ZERO_QUAD.to_vec();
    words[0] = 0xbefc0308;
    words[6] = 0xbe86047e;
    words.splice(8..8, [0xc81c0400, 0xc81d0401]);
    words.splice(
        23..27,
        [0x7c0804ff, 0x41880000, 0x8a866a06, 0xbf840010, 0xbefe0a06],
    );
    words.splice(
        31..31,
        [
            0xd742000d, 0x00020002, 0xd75a400c, 0x04360202, 0xd742000d, 0x00020102, 0xd75a000c,
            0x04360302, 0xbefe0406,
        ],
    );
    words[41] = 0x0b0a090c;
    let build = |w: &[u32], mode| catalog_inputs(w, 9, [0x2b02, 0x2b02, 8, mode, 0, 3]);
    let rows = build(&words, 0x2c0000).expect("post-kill packed center");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [0x111, 0, 0, 0]);
    assert_eq!(rows.packed_inputs[&key.code], 0x30);
    assert_ne!(key.mode & (1 << 21), 0);
    assert_eq!(key.requirements >> 24 & 31, 2);
    assert!(spv.contains(&0x100fc));
    assert!(spv.windows(2).any(|w| w == [0x20011, 5284]));
    let mut clamped = words.clone();
    clamped[26] += 5;
    clamped.splice(
        31..31,
        [0xf4201a80, 0xfa000000, 0xbf8cc07f, 0x081c08f9, 0x0686266a],
    );
    let buffered = |w: &[u32]| build(w, 0x2c0000);
    let refuses = |w: &[u32], reason: &str| {
        let why = buffered(w).err().expect("invalid discard buffer use");
        assert!(why.contains(reason), "expected {reason}: {why}");
    };
    let projection = "conditional scalar or coverage dependencies";
    buffered(&clamped).expect("waited VCC_LO as clamped subtraction data");
    let mut scheduled = clamped.clone();
    scheduled[33..40].rotate_right(4);
    buffered(&scheduled).expect("packed interpolation while unrelated buffer word is pending");
    scheduled[37..40].rotate_left(1);
    refuses(&scheduled, "snapshot scalar wait");
    let mut early = clamped.clone();
    early[28..33].rotate_right(2);
    buffered(&early).expect("sample while unrelated buffer word is pending");
    let mut late = early.clone();
    late[33..36].rotate_left(1);
    refuses(&late, "snapshot scalar wait");
    for dst in [16, 23, 24, 27] {
        let mut bad = early.clone();
        bad[28] = 0xf4200000 | dst << 6;
        refuses(&bad, "unavailable scalar");
    }
    let mut wide = early.clone();
    wide[28] = 0xf4240400;
    refuses(&wide, "unavailable scalar image");
    let mut conflict = clamped.clone();
    conflict[31] = 0xf4201a82;
    refuses(&conflict, "unavailable scalar S_BUFFER_LOAD_DWORD root");
    let mut pack = clamped.clone();
    pack[26] += 2;
    pack.insert(34, 0x996a6a6b);
    pack.insert(31, 0x816b8100);
    buffered(&pack).expect("low load preserves ready high data");
    for (at, value, reason) in [
        (31, 0xbf800000, projection),
        (31, 0x7c040902, projection),
        (34, 0xbf8cc17f, "pixel snapshot pending overwrite"),
    ] {
        let mut bad = pack.clone();
        bad[at] = value;
        refuses(&bad, reason);
    }
    let mut high_load = pack.clone();
    high_load[32] = 0xf4201ac0;
    refuses(&high_load, "snapshot scalar destination");
    high_load[34] = 0xbf8cc17f;
    refuses(&high_load, "pixel snapshot incomplete");
    let mut overwritten = pack.clone();
    overwritten[26] += 1;
    overwritten.insert(32, 0x7c040902);
    refuses(&overwritten, projection);
    let mut add = clamped.clone();
    add[34] = 0x061c08f9;
    buffered(&add).expect("waited VCC_LO as clamped addition data");
    for input in [&add, &clamped] {
        let mut late = input.clone();
        late[33..36].rotate_left(1);
        refuses(&late, "snapshot scalar wait");
        for operand in [0x0686266b, 0x0685266a] {
            let mut bad = input.clone();
            bad[35] = operand;
            refuses(&bad, projection);
        }
    }
    for modifier in [0, 2, 3, 4, 5, 6, 7] {
        let mut bad = clamped.clone();
        bad[35] = 0x0686066a | modifier << 13;
        refuses(&bad, projection);
    }
    let mut pending = words.clone();
    pending[26] += 1;
    pending.insert(28, 0xbf8cc07f);
    pending.splice(25..25, [0xf4080800, 0xfa000040]);
    build(&pending, 0x2c0000).expect("pending scalar across terminal SCC0");
    pending[27] = 0x8a862006;
    let why = build(&pending, 0x2c0000).err().unwrap();
    assert!(
        why.contains("S_ANDN2_B64 (pixel discard snapshot scalar wait)"),
        "{why}"
    );
    let mut mixed = words.clone();
    mixed.insert(8, 0xc83a0c02);
    let mixed_rows = catalog_inputs(&mixed, 9, [0x2b02, 0x2b02, 8, 0x2c0000, 0, 4]).unwrap();
    let (mixed_key, _) = mixed_rows.entries.first_key_value().unwrap();
    assert_eq!(mixed_rows.pixel_snapshots[mixed_key].flat_params, 8);
    assert_eq!(mixed_rows.packed_inputs[&mixed_key.code], 0x30);
    let mut post = words.clone();
    post[26] += 1;
    post.insert(31, 0xc83a0c02);
    post[42] = 0x0e0a090c;
    let link = |w: &[u32]| catalog_inputs(w, 9, [0x2b02, 0x2b02, 8, 0x2c0000, 0, 4]);
    link(&post).expect("post-kill whole-quad flat P0");
    let mut reuse = post.clone();
    reuse[31..38].rotate_left(1);
    reuse[37] = 0xc8020c02;
    reuse[42] = 0x000a090c;
    link(&reuse).expect("P0 replaces I before P2 consumes J");
    reuse[37] = 0xc8060c02;
    let why = link(&reuse).err().unwrap();
    assert!(why.contains("overwritten J"), "{why}");
    reuse[37] = 0xc8020c02;
    reuse[31..38].rotate_right(1);
    let why = link(&reuse).err().unwrap();
    assert!(why.contains("overwritten I"), "{why}");
    reuse[27] = 0xbefe0406;
    expect_discard_stop(link(&reuse), "snapshot flat P0");
    for (at, op, reason) in [
        (0, 0xbefc0307, "snapshot primitive mask"),
        (26, 0xbf84000e, "discard launch"),
        (27, 0xbf800000, "snapshot flat P0"),
        (27, 0xbefe0a04, "S_WQM_B64 (pixel discard body)"),
        (31, 0xc83a0c01, "snapshot flat P0"),
        (31, 0xc83a0802, "mixed FP16/FP32 parameter linkage"),
        (31, 0xc83a0402, "mixed interpolation on one attribute"),
    ] {
        let mut bad = post.clone();
        bad[at] = op;
        expect_discard_stop(link(&bad), reason);
    }
    for (at, op, reason) in [
        (31, 0xbefc0308, "primitive mask"),
        (31, 0xc8380000, "flat P0"),
        (27, 0xbf800000, "flat P0"),
    ] {
        let mut bad = post.clone();
        bad[26] += 1;
        bad.insert(at, op);
        let why = link(&bad).err().unwrap();
        assert!(why.contains(reason), "{at}: {why}");
    }
    mixed[8] = 0xc83a0802;
    expect_discard_stop(link(&mixed), "mixed FP16/FP32 parameter linkage");
    let mut late = words.clone();
    late[26] += 2;
    late.splice(35..35, [0xc81c0400, 0xc81d0401]);
    build(&late, 0x2c0000).expect("post-kill perspective pair");
    let mut alias = words.clone();
    alias[35] = 0xd7420000;
    alias[38] = 0x04020302;
    build(&alias, 0x2c0000).expect("last I consumed before overwrite");
    alias[35] = 0xd7420001;
    alias[38] = 0x04060302;
    let why = build(&alias, 0x2c0000).err().unwrap();
    assert!(why.contains("overwritten J"), "{why}");
    let mut stale = words.clone();
    stale[26] += 1;
    stale.insert(33, 0x7e1a0280);
    let why = build(&stale, 0x2c0000).err().unwrap();
    assert!(why.contains("matching P1LL"), "{why}");
    for (at, value, reason) in [
        (27, 0xbf800000, "whole-quad"),
        (34, 0x04360302, "matching P1LL"),
        (38, 0x04360303, "interpolation count"),
        (37, 0xd75a400c, "uninitialized VGPR export"),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        let why = build(&bad, 0x2c0000).err().unwrap();
        assert!(why.contains(reason), "{at}: {why}");
    }
    let why = build(&words, 0xc0000).err().unwrap();
    assert!(why.contains("DX10_CLAMP"), "{why}");
}

const DISCARD_PROJECTION: &str = "observable wave mask or nonuniform branch";

fn expect_discard_stop(result: Result<Catalog, String>, reason: &str) {
    let why = result.err().expect("unexpected discard translation");
    assert!(why.contains(reason), "expected {reason}: {why}");
}

#[test]
fn discard_snapshot_dead_center_pixels() {
    use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_discard_snapshot};
    use relift_gpu_amdgpu::{Decode, Isa};
    use std::fmt::Write;
    let mut words = vec![
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e, 0xc8200100,
        0x7e100280, 0x7e0c0308, 0xc8200000, 0xc8210001, 0xbefe040c, 0x7e0e0204, 0x7c2204ff,
        0x41880000, 0xbf880003, 0xf800180f, 0x07060708, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let mut options = Options::graphics(Stage::Pixel, 2, 0x2b02);
    options.wave64 = true;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.color_format = 9;
    options.dx10_clamp = Some(false);
    let lower = |code: &[u32]| {
        let p = Isa::Ps5.decode_all(code).unwrap();
        lower_pixel_discard_snapshot(&p, &options).unwrap()
    };
    let mut text = String::new();
    let mut emit = |name: &str, data: &[u32]| {
        writeln!(text, "static const uint32_t {name}[] = {{").unwrap();
        for word in data {
            write!(text, "0x{word:08x},").unwrap();
        }
        text.push_str("};\n");
    };
    emit("DiscardCenterCode", &words);
    let live = lower(&words);
    emit("DiscardCenter", &live);
    let mut reference = words.clone();
    reference.remove(6);
    assert_eq!(live, lower(&reference));
    words.splice(9..11, [0x7e1002f2]);
    let dead = lower(&words);
    emit("DiscardCenterDeadIJ", &dead);
    words.remove(6);
    assert_eq!(dead, lower(&words));
    if let Some(path) = std::env::var_os("RELIFT_DEAD_CENTER_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
}

#[test]
fn discard_snapshot_dead_center_declaration() {
    let mut words = ZERO_QUAD.to_vec();
    words.splice(10..10, [0xc8240400, 0x7e120280]);
    let lower = |w: &[u32], n| catalog_inputs(w, 9, [0x2b02, 0x2b02, 2, 0xc0000, 0, n]);
    let why = lower(&words, 1).err().expect("undeclared dead P1");
    assert!(why.contains("snapshot interpolation count"), "{why}");
    let rows = lower(&words, 2).expect("declared dead P1");
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements >> 19 & 31, 2);
    assert_eq!(key.requirements & (1 << 17), 0);
    assert_eq!(rows.arithmetic_channels[&key.code], [1, 0, 0, 0]);
    words.insert(12, 0xc81a0402);
    let why = lower(&words, 2).err().unwrap();
    assert!(why.contains("mixed interpolation"), "{why}");
}

#[test]
fn discard_snapshot_dead_center_partial() {
    let mut words = ZERO_QUAD.to_vec();
    words.splice(10..10, [0xc8240100, 0x7e120280]);
    let lower = |w: &[u32]| catalog_inputs(w, 9, [0x2b02, 0x2b02, 2, 0xc0000, 0, 1]);
    let rows = lower(&words).expect("dead P1 killed by an ordinary move");
    let mut reference = ZERO_QUAD.to_vec();
    reference.insert(10, 0x7e120280);
    let baseline = lower(&reference).unwrap();
    assert_eq!(
        rows.entries.values().next().unwrap().1,
        baseline.entries.values().next().unwrap().1
    );
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [1, 0, 0, 0]);
    for bad in [0x7e120309, 0x7e140309, 0xbf800000] {
        let mut invalid = words.clone();
        invalid[11] = bad;
        assert!(lower(&invalid).is_err(), "{bad:x}");
    }
    for p2 in [0xc8250101, 0xc8250001, 0xc8250501] {
        let mut invalid = words.clone();
        invalid.insert(12, p2);
        assert!(lower(&invalid).is_err(), "{p2:x}");
    }
    for replacement in [[0x7e1202fa, 0xff080004], [0x7e1202f9, 0x00041501]] {
        let mut invalid = words.clone();
        invalid.splice(11..12, replacement);
        assert!(lower(&invalid).is_err());
    }
    for (at, op) in [(0, 0xbefc0303), (10, 0xc8240101), (11, 0x7e120308)] {
        let mut invalid = words.clone();
        invalid[at] = op;
        assert!(lower(&invalid).is_err(), "{at}");
    }
    let mut alias = words.clone();
    alias[10..12].copy_from_slice(&[0xc8140100, 0x7e0a0280]);
    assert!(lower(&alias).is_err());
    let mut changed = words.clone();
    changed.splice(11..11, [0xbefe040c, 0xbefe0a7e]);
    assert!(lower(&changed).is_err());
    let mut narrowed = ZERO_QUAD.to_vec();
    narrowed.splice(24..24, [0xc8240100, 0x7e120280]);
    assert!(lower(&narrowed).is_err());
    let mut later = words.clone();
    later.splice(10..10, [0xbf068000, 0xbf840001, 0xbf800000]);
    assert!(lower(&later).is_err());
    let mut fresh = words.clone();
    fresh.splice(12..12, [0x7e140309, 0xc8240000, 0xc8250001]);
    lower(&fresh).expect("P2 uses the new P1");
    let mut stale_i = words.clone();
    stale_i.insert(10, 0x7e000280);
    assert!(lower(&stale_i).is_err());
    let mut partial = ZERO_QUAD.to_vec();
    partial.splice(7..7, [0xc8240100, 0x7e120280]);
    let why = lower(&partial).err().unwrap();
    assert!(why.contains("snapshot overwritten P1"), "{why}");
    let mut skipped = words.clone();
    skipped.splice(11..11, [0xbf068000, 0xbf840001]);
    assert!(lower(&skipped).is_err());
    words.insert(11, 0x7e140309);
    assert!(lower(&words).is_err());
}

#[test]
fn discard_zero_quad_sampler() {
    let mut words = ZERO_QUAD;
    let fields = [0x2b02, 0x2b02, 2, 0xc0000, 0, 1];
    let rows = catalog_inputs(&words, 9, fields).expect("single-sample quad OR");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
    let mut kills = 0;
    let mut merges = Vec::new();
    let mut samples = 0;
    let mut k = 5;
    while k < spv.len() {
        match spv[k] as u16 {
            247 => merges.push(spv[k + 1]),
            248 if merges.last() == Some(&spv[k + 1]) => {
                merges.pop();
            }
            87 => {
                assert!(merges.is_empty());
                samples += 1;
            }
            252 => {
                assert_eq!(samples, 1);
                kills += 1;
            }
            _ => {}
        }
        k += (spv[k] >> 16) as usize;
    }
    assert_eq!((samples, kills), (1, 1));
    for (word, value) in [
        (11, 0x02051104),
        (14, 0xbe8e0380),
        (13, 0x06868e80),
        (15, 0xbeea2d0c),
        (16, 0x8f6a8b6a),
        (17, 0x881a6a1a),
    ] {
        let old = words[word];
        words[word] = value;
        let reason = catalog_inputs(&words, 9, fields).err().unwrap();
        assert!(reason.contains("quad sampler"), "{word}: {reason}");
        words[word] = old;
    }
    let mut reused = words.to_vec();
    reused.insert(12, 0x7e0c0281);
    assert!(
        catalog_inputs(&reused, 9, fields)
            .err()
            .unwrap()
            .contains("quad sampler")
    );
    words[12] = 0x7d840c81;
    words[13] = 0xbf800000;
    words[15] = 0xbeea2d6a;
    catalog_inputs(&words, 9, fields).expect("plain VCC quad mask");
}

#[test]
fn discard_snapshot_links_flat_p0_beside_perspective() {
    let mut words = [
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0xc81a0402,
        0x7e0e0204, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf800180f, 0x07060708, 0xbf810000,
        0xf8001890, 0, 0xbf810000,
    ];
    let fields = [0x2b02, 0x2b02, 2, 0xc0000, 0, 2];
    let rows = catalog_inputs(&words, 9, fields).expect("discard mixed P0 catalog");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [0x11, 0, 0, 0]);
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains(".flat_params = 2u"));
    assert!(spv.windows(3).any(|w| w[0] == 0x30047 && w[2] == 14));
    for (bad, reason) in [
        (0xc81a0002, "mixed interpolation"),
        (0xc81a0401, "flat P0"),
        (0xc81a0802, "interpolation count"),
    ] {
        words[6] = bad;
        let error = catalog_inputs(&words, 9, fields).err().unwrap();
        assert!(error.contains(reason), "{error}");
    }
}

#[test]
fn discard_snapshot_mask_entry() {
    let words = [
        0xf4000100, 0xfa000000, 0x81008000, 0xbefc0302, 0xbf8cc07f, 0xc8200000, 0xc8210001,
        0xd5480006, 0x02051105, 0x7e0e0204, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf800180f,
        0x07060708, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let run = |w: &[u32]| catalog_inputs(w, 9, [0x2b02, 0x2b02, 2, 0xc0000, 0, 1]);
    run(&words).expect("snapshot entry scalar prefix");
    let mut shift = words;
    shift[2] = 0x8f008100;
    run(&shift).unwrap();
    for (at, op) in [
        (2, 0x81028000),
        (2, 0xbe820400),
        (0, 0xf4000080),
        (3, 0xbefc0301),
        (3, 0xbf800000),
    ] {
        let mut bad = words;
        bad[at] = op;
        assert!(run(&bad).is_err(), "{at} {op:x}");
    }
    let mut late = words;
    late.swap(3, 5);
    assert!(run(&late).is_err());
    let mut duplicate = words.to_vec();
    duplicate.insert(4, words[3]);
    assert!(run(&duplicate).is_err());
}

#[test]
fn exact_discard_snapshot_center_inputs() {
    let mut words = [
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0xd5480006,
        0x02051105, 0x7e0e0204, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf800180f, 0x07060708,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let fields = [0x2b02, 0x2b02, 2, 0xc0000, 0, 1];
    let rows = catalog_inputs(&words, 9, fields).expect("snapshot perspective catalog");
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 256 | 8192 | 16384 | (1 << 19));
    assert_eq!(rows.arithmetic_channels[&key.code], [1, 0, 0, 0]);
    assert_eq!(rows.pixel_snapshots[key].word_count(), 1);
    words[7] ^= 1 << 9;
    assert!(
        catalog_inputs(&words, 9, fields)
            .err()
            .unwrap()
            .contains("ANCILLARY")
    );
}

#[test]
fn discard_snapshot_single_color_catalog() {
    let mut words = [
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0x7e0e0204,
        0x7e1202ff, 0x38003400, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf8001c0f, 0xffff0907,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let fields = [0x2b02, 0x2b02, 2, 0xc0000, 0, 1];
    let rows = catalog_inputs(&words, 4, fields).expect("packed discard catalog");
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.colour, 4);
    assert_eq!(key.requirements, 256 | 8192 | 16384 | (1 << 19));
    assert_eq!(rows.pixel_snapshots[key].word_count(), 1);
    assert!(catalog_inputs(&words, 1, fields).is_err());
    words[12] = 0xf8001c03;
    let pair = catalog_inputs(&words, 4, fields).expect("one packed pair");
    let mut data = String::new();
    pair.emit(&mut data).unwrap();
    assert!(data.contains(".shader_mask = 3u"));
    words[12] = 0xf8001c01;
    assert!(catalog_inputs(&words, 4, fields).is_err());
    words[12] = 0xf8001801;
    catalog_inputs(&words, 1, fields).expect("red discard catalog");
    assert!(catalog_inputs(&words, 4, fields).is_err());
}

#[test]
fn exact_discard_combines_mrt_with_scalar_snapshot() {
    let words = [
        0xf4000100, 0xfa000000, 0xbf8cc07f, 0x7e080204, 0x7e0002ff, 0x38003c00, 0x7e0202ff,
        0x3c003400, 0x7e0402ff, 0x3e800000, 0x7c2208f0, 0xbf880005, 0xf800140f, 0x0100, 0xf8000811,
        2, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = catalog_inputs(&words, 0x14, [0, 0, 2, 0xc0000, 0, 0]).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 512 | 8192 | 16384);
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 1);
    assert!(plan.samples.is_empty());
    for location in 0..2 {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [30, location])
        );
    }
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 31u"));
    assert!(text.contains(".pixel_load_count = 1"));
}

#[test]
fn exact_discard_refuses_unproved_mrt_exports() {
    let launch = [0, 0, 1, 0xc0000, 0, 0];
    let words = exact_discard_mrt_words();
    assert_eq!(
        catalog_inputs(&words, 0x54, launch).err().as_deref(),
        Some("pixel discard MRT: SPI_SHADER_COL_FORMAT")
    );
    for (index, flip, reason) in [
        (9, 1 << 11, "consecutive MRT exports"),
        (9, 1 << 12, "consecutive MRT exports"),
        (11, 1 << 4, "consecutive MRT exports"),
        (11, 1 << 10, "COMPR"),
        (12, 32, "uninitialized VGPR export"),
    ] {
        let mut bad = words.clone();
        bad[index] ^= flip;
        let error = catalog_inputs(&bad, 0x14, launch).err().unwrap();
        assert!(error.contains(reason), "{error}");
    }
    let mut packed = words;
    packed[11] = 0xf8000c13;
    let rows = catalog_inputs(&packed, 0x44, launch).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 63u"));
}

#[test]
fn exact_alpha_test_refuses_missing_barycentric_register() {
    let words = [
        0x7e0802f2, 0x7c2208f0, 0xbf880003, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0,
        0xbf810000,
    ];
    assert_eq!(
        catalog_inputs_with_bary(&words, 9, [0, 0, 0, 0xc0000, 0, 0], 0x1b7).err(),
        Some("PS input enable or depth export".into())
    );
}

#[test]
fn compact_level_zero_array_keeps_unproved_discard_linkage_stopped() {
    use relift_gpu_amdgpu::Decode;
    for mask in [1, 7, 15] {
        let program = relift_gpu_amdgpu::Isa::Ps5
            .decode_all(&[0xf4100200, 0xfa000018, 0xf09c0028 | mask << 8, 0x00400800])
            .unwrap();
        assert_eq!(
            super::discard_stop(&program, 0, 9, "SPI_PS_INPUT_ADDR"),
            "pixel discard snapshot: SPI_PS_INPUT_ADDR"
        );
    }
}

#[test]
fn nonconsecutive_level_zero_array_keeps_unproved_discard_linkage_stopped() {
    use relift_gpu_amdgpu::Decode;
    let program = relift_gpu_amdgpu::Isa::Ps5
        .decode_all(&[0xf4100200, 0xfa000018, 0xf09c072a, 0x00400800, 0x0703])
        .unwrap();
    assert_eq!(
        super::discard_stop(&program, 0, 9, "SPI_PS_INPUT_ADDR"),
        "pixel discard snapshot: SPI_PS_INPUT_ADDR"
    );
    let unsupported = relift_gpu_amdgpu::Isa::Ps5
        .decode_all(&[0xf09c012a, 0x40400800, 0x07060504])
        .unwrap();
    assert_eq!(
        super::discard_stop(&unsupported, 0, 9, "SPI_PS_INPUT_ADDR"),
        "pixel discard needs IMAGE_SAMPLE_LZ operand support"
    );
}

#[test]
fn compact_level_zero_volume_keeps_unproved_discard_linkage_stopped() {
    use relift_gpu_amdgpu::Decode;
    let program = relift_gpu_amdgpu::Isa::Ps5
        .decode_all(&[0xf4100200, 0xfa000018, 0xf09c0710, 0x00400800])
        .unwrap();
    assert_eq!(
        super::discard_stop(&program, 0, 9, "SPI_PS_INPUT_ADDR"),
        "pixel discard snapshot: SPI_PS_INPUT_ADDR"
    );
}

#[test]
fn nonconsecutive_level_zero_2d_keeps_unproved_discard_linkage_stopped() {
    use relift_gpu_amdgpu::Decode;

    for mask in [1, 7] {
        let program = relift_gpu_amdgpu::Isa::Ps5
            .decode_all(&[
                0xf4100200,
                0xfa000018,
                0xf09c000a | mask << 8,
                0x00400800,
                7,
            ])
            .unwrap();
        assert_eq!(
            super::discard_stop(&program, 0, 9, "SPI_PS_INPUT_ADDR"),
            "pixel discard snapshot: SPI_PS_INPUT_ADDR"
        );
    }
}

#[test]
fn exact_discard_bias_uses_the_combined_sampler() {
    let mut words = [
        0xbe8c047e, 0xbefe0a7e, 0x7e0402f3, 0x100600ff, 0x3f000000, 0x7e0802f0, 0xf0940f0a,
        0x00400802, 0x0403, 0xbf8c3f70, 0xbefe040c, 0x7c2200ff, 0x40e00000, 0xbf880003, 0xf800180f,
        0x0b0a0908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let launch = [0x100, 0x100, 12, 0xc0000, 0, 0];
    let rows = catalog_inputs(&words, 9, launch).expect("direct IMAGE_SAMPLE_B");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384 | 8192 | 2 | 16);
    assert!(spv[5..].contains(&0x0007_0057));
    words[7] ^= 1 << 21;
    assert!(catalog_inputs(&words, 9, launch).is_err());
}

#[test]
fn exact_discard_explicit_level_uses_sampler_and_snapshot() {
    let words = [
        0x7e040280, 0x7e0602f0, 0x7e0802f2, 0xf0900f0a, 0x00400802, 0x0403, 0xbf8c3f70, 0x7c2200ff,
        0x41880000, 0xbf880003, 0xf800180f, 0x0b0a0908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = catalog_inputs(&words, 9, [0x100, 0x100, 12, 0xc0000, 0, 0])
        .expect("direct IMAGE_SAMPLE_L");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384 | 8192 | 2 | 16);
    assert!(spv[5..].contains(&0x0007_0058));
    let mut snap = vec![0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f];
    snap.extend(words);
    snap[9] = 0x00c40802;
    snap[12] = 0x7c2204ff;
    let rows = discard_snapshot_catalog(&snap).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
    snap[9] ^= 1 << 21;
    assert!(discard_snapshot_catalog(&snap).is_err());
}

#[test]
fn exact_discard_sample_d_binds_image_and_sampler() {
    for (op, array) in [(0xf0880f08, 0), (0xf0880f28, 1 << 29)] {
        let words = [
            0x7e040280, 0x7e0602f0, 0x7e0802f2, 0x7e0a0280, 0x7e0c02f0, 0x7e0e02f0, 0x7e1002f2,
            0x7c2200ff, 0x41880000, 0xbf880006, op, 0x00400802, 0xbf8c3f70, 0xf800180f, 0x0b0a0908,
            0xbf810000, 0xf8001890, 0, 0xbf810000,
        ];
        let rows = catalog_inputs(&words, 9, [0x100, 0x100, 12, 0xc0000, 0, 0]).unwrap();
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(key.requirements, array | 4 | 16384 | 8192 | 2 | 16);
        assert!(spv[5..].contains(&0x0008_0058));
        assert!(catalog_inputs(&words, 9, [0x100, 0x100, 11, 0xc0000, 0, 0]).is_err());
    }
}

#[test]
fn exact_discard_with_inline_image_is_cataloged_as_fetch() {
    let words = [
        0x7e000280, 0x7e020281, 0xf0000908, 0x800, 0xbf8c3f70, 0x7c2212f0, 0xbf880003, 0xf800180f,
        0x09080908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = catalog_inputs(&words, 9, [0, 0, 8, 0xc0000, 0, 0]).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384 | 2 | 16);
    assert!(spv[5..].contains(&0x0007_005f));
    assert!(spv[5..].contains(&0x0001_00fc));
}

const DISCARD_SNAPSHOT: [u32; 16] = [
    0xf40c0400, 0xfa000020, 0xbf8cc07f, 0x7e000280, 0x7e020281, 0xf0000908, 0x00040800, 0xbf8c3f70,
    0x7c2212f0, 0xbf880003, 0xf800180f, 0x09080908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

fn discard_snapshot_catalog(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 9, [0, 0, 2, 0xc0000, 0, 0])
}

#[test]
fn discard_conditional_image_uses_matching_load_guard() {
    let mut words = [
        0x7e100280, 0x7e1202f2, 0x7e0c02f2, 0xbf078000, 0xbf840015, 0xf40c0200, 0xfa000000,
        0xf40c0400, 0xfa000020, 0xf4080600, 0xfa000040, 0xbf8cc07f, 0x7e000280, 0x7e020281,
        0xf0000908, 0x00020800, 0xbf8c3f70, 0x7e0602ff, 0x3f000000, 0x7e0802ff, 0x3e800000,
        0x7e0a02ff, 0x3e800000, 0xf0bc0108, 0x00c40603, 0xbf8c3f70, 0x7c2212f0, 0xbf880003,
        0xf800180f, 0x09060608, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = discard_snapshot_catalog(&words).expect("uniform sample bypass");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 16]]);
    let mut metadata = String::new();
    rows.pixel_snapshots[key].emit(&mut metadata, 0).unwrap();
    assert_eq!(metadata.matches(", 1, 0, 0, false }").count(), 3);
    rows.emit_indirect(&mut metadata).unwrap();
    assert_eq!(metadata.matches(".allow_skipped = 1").count(), 2);
    let mut outside = words.to_vec();
    outside.splice(26..26, words[23..26].iter().copied());
    let err = discard_snapshot_catalog(&outside).err().unwrap();
    assert!(err.contains("unavailable scalar image"), "{err}");
    let mut earlier = words.to_vec();
    earlier[3..11].rotate_right(2);
    earlier[6] = 0xbf840013;
    let err = discard_snapshot_catalog(&earlier).err().unwrap();
    assert!(err.contains("sampler needs a matching load guard"), "{err}");
    let mut joins = Vec::new();
    let mut k = 5;
    let mut samples = 0;
    while k < spv.len() {
        match spv[k] as u16 {
            247 => joins.push(spv[k + 1]),
            248 if joins.last() == Some(&spv[k + 1]) => {
                joins.pop();
            }
            90 => {
                assert!(!joins.is_empty());
                samples += 1;
            }
            _ => (),
        }
        k += (spv[k] >> 16) as usize;
    }
    assert_eq!(samples, 1);
    if let Some(path) = std::env::var_os("RELIFT_CONDSLOT_FIXTURE") {
        use std::fmt::Write;
        let mut text = String::new();
        for (suffix, data) in [("Code", words.as_slice()), ("", spv.as_slice())] {
            write!(
                text,
                "static const uint32_t DiscardSnapshotCompare{suffix}[] = {{"
            )
            .unwrap();
            for value in data {
                write!(text, "0x{value:08x},").unwrap();
            }
            text.push_str("};\n");
        }
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    let mut preloaded = words.to_vec();
    preloaded[3..7].rotate_left(2);
    preloaded[6] = 0xbf840013;
    let err = discard_snapshot_catalog(&preloaded).err().unwrap();
    assert!(err.contains("matching load guard"), "{err}");
    for (index, bad, reason) in [
        (0, 0x7e140280, "uninitialized VGPR export"),
        (25, 0xbf8c3f71, "wait"),
        (24, 0x00e40603, "sampler"),
        (24, 0x00c50603, "image"),
    ] {
        let old = words[index];
        words[index] = bad;
        let err = discard_snapshot_catalog(&words).err().unwrap();
        assert!(err.contains(reason), "{err}");
        words[index] = old;
    }
}

fn discard_compare_words() -> [u32; 29] {
    [
        0xf40c0200, 0xfa000000, 0xf40c0400, 0xfa000020, 0xf4080600, 0xfa000040, 0xbf8cc07f,
        0x7e000280, 0x7e020281, 0xf0000908, 0x00020800, 0xbf8c3f70, 0x7e0602ff, 0x3f000000,
        0x7e0802ff, 0x3e800000, 0x7e0a02ff, 0x3e800000, 0xf0bc0108, 0x00c40603, 0xbf8c3f70,
        0x7c2212f0, 0xbf880003, 0xf800180f, 0x09060608, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ]
}

#[test]
fn discard_snapshot_compare_after_color_load() {
    let mut words = discard_compare_words();
    let rows = discard_snapshot_catalog(&words).expect("snapshot depth compare after color");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 16]]);
    let mut emitted = String::new();
    rows.emit_indirect(&mut emitted).unwrap();
    assert!(emitted.contains(".inline_sampler = { 16u }, .depth_compare = true"));
    assert_eq!(emitted.matches(".depth_compare").count(), 1);
    assert!(spv[5..].contains(&0x0008_005a));
    for (index, bit, reason) in [
        (18, 7, "IMAGE_SAMPLE_C_LZ operand support"),
        (19, 21, "unavailable scalar sampler"),
        (19, 26, "IMAGE_SAMPLE_C_LZ descriptor linkage"),
        (20, 0, "IMAGE_SAMPLE_C_LZ wait"),
    ] {
        words[index] ^= 1 << bit;
        let error = discard_snapshot_catalog(&words).err().unwrap();
        assert!(error.contains(reason), "{error}");
        words[index] ^= 1 << bit;
    }
}

#[test]
fn discard_snapshot_pending_pairs() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(
        3..3,
        [
            0xbf068010, 0xf4080600, 0xfa000040, 0x858c0010, 0x85ea807e, 0xbf8cc07f,
        ],
    );
    words.insert(11, 0x02000300);
    discard_snapshot_catalog(&words).expect("select independent of outstanding load");
    for (inst, reason) in [
        (0x858c0018, "pixel snapshot unavailable scalar"),
        (0x858c1810, "pixel snapshot unavailable scalar"),
        (0x85980010, "pixel snapshot pending overwrite"),
    ] {
        let mut bad = words.clone();
        bad[6] = inst;
        expect_discard_stop(discard_snapshot_catalog(&bad), reason);
    }
    words[3] = 0xbf800000;
    expect_discard_stop(discard_snapshot_catalog(&words), DISCARD_PROJECTION);
}

#[test]
fn discard_snapshot_vcc_integer_chain() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(
        5..5,
        [
            0xf4201a88, 0xfa000000, 0xbf8cc07f, 0x816a816a, 0x876b816a, 0xf4201a88, 0xfa000004,
            0xbf8cc07f, 0x8f6a816a, 0x7e040c6b,
        ],
    );
    let run = discard_snapshot_catalog;
    run(&words).expect("independent low shift and high conversion");
    for (at, offset) in [(9, 0xd4000000), (14, 0xd6000000)] {
        let mut indexed = words.clone();
        indexed.splice(at..at, [0xf4000180, offset, 0xbf8cc07f]);
        let err = run(&indexed).err().unwrap();
        assert!(
            err.contains("unavailable scalar S_LOAD_DWORD index"),
            "{err}"
        );
    }
    let mut twice = words.clone();
    twice.insert(14, 0x8f6a816a);
    let err = run(&twice).err().unwrap();
    assert!(err.contains("pixel snapshot composed shift"), "{err}");
    let mut low = words.clone();
    low[9] = 0x876a816a;
    low[14] = 0x7e040c6a;
    low[5..14].rotate_right(4);
    run(&low).expect("shift before in-place low add and mask");
    for (at, op) in [
        (7, 0xbf8cc17f),
        (8, 0x816a816b),
        (8, 0x816a6b6a),
        (9, 0x876b816b),
        (12, 0xbf8cc17f),
        (13, 0x8f6a816b),
        (14, 0x02040200),
    ] {
        let mut bad = words.clone();
        bad[at] = op;
        assert!(run(&bad).is_err(), "{at} {op:x}");
    }
    for z in [0xd4000000, 0xd6000000] {
        let mut bad = words.clone();
        bad.splice(10..10, [0xf4000180, z, 0xbf8cc07f]);
        assert!(run(&bad).is_err());
    }
}

const VCC_INDEX: &[u32] = &[
    0xf4201a80, 0xfa000000, 0xbf8cc07f, 0x816a816a, 0x876b816a, 0xf4201a80, 0xfa000004, 0xbf8cc07f,
    0x8f6a816a, 0xf42c0600, 0xd4000020, 0xbf8cc07f,
];

#[test]
fn discard_snapshot_integer_rejects_arithmetic_descriptors() {
    use relift_gpu_amdgpu::{Decode, Isa};

    for masked in [false, true] {
        for (read, role) in [
            ([0xf4000180 | 53, 0xfa000000], "S_LOAD_DWORD root"),
            ([0xf0000908, 0x00190800], "image"),
            ([0xf0800f08, 0x03440800], "sampler"),
        ] {
            let mut words = DISCARD_SNAPSHOT[..5].to_vec();
            words.extend([0xf40c1900, 0xfa000040, 0xbf8cc07f]);
            words.extend_from_slice(&VCC_INDEX[..4]);
            if masked {
                words.push(0x876a816a);
            }
            words.extend(read);
            words.extend_from_slice(&DISCARD_SNAPSHOT[7..]);
            let program = Isa::Ps5.decode_all(&words).unwrap();
            let err = super::snapshot::prove_discard(&program, 4, true)
                .err()
                .unwrap();
            assert_eq!(err, format!("pixel snapshot unavailable scalar {role}"));
        }
    }
}

#[test]
fn discard_snapshot_integer_shifted_index() {
    let mut words = VCC_INDEX.to_vec();
    words.extend_from_slice(&DISCARD_SNAPSHOT[3..]);
    words[VCC_INDEX.len() + 3] = 0x00060800;
    let rows = catalog_inputs(&words, 9, [0, 0, 4, 0xc0000, 0, 0])
        .expect("shifted VCC buffer index before exit");
    let (key, _) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 8, 32, 34, 1, 0, 0, 0, true }"), "{c}");
}

fn integer_after_exit(prefix: &[u32], body: &[u32]) -> String {
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut words = DISCARD_SAVED_ARM.to_vec();
    words.splice(9..16, body.iter().copied());
    words[7] = 0xbf840004 + body.len() as u32;
    words.splice(0..0, prefix.iter().copied());
    let program = Isa::Ps5.decode_all(&words).unwrap();
    super::snapshot::prove_discard(&program, 4, true)
        .err()
        .unwrap()
}

#[test]
fn discard_snapshot_integer_rejects_post_exit_offset() {
    let err = integer_after_exit(&[], VCC_INDEX);
    assert!(err.contains("integer chain post-exit offset"), "{err}");
}

#[test]
fn discard_snapshot_integer_rejects_post_exit_image() {
    let mut body = VCC_INDEX[..5].to_vec();
    body.extend([0xf40c0600, 0xfa000020, 0xbf8cc07f]);
    body.extend([0x7e000280, 0x7e020281, 0xf0000908, 0x00060800, 0xbf8c3f70]);
    let err = integer_after_exit(&[], &body);
    assert!(err.contains("integer chain post-exit image"), "{err}");
}

#[test]
fn discard_snapshot_integer_rejects_post_exit_sampler() {
    let mut body = VCC_INDEX[..5].to_vec();
    body.extend([0xf4080300, 0xfa000040, 0xbf8cc07f]);
    body.extend([0x7e000280, 0x7e020281, 0xf0800f08, 0x00660800, 0xbf8c3f70]);
    let err = integer_after_exit(&[0xf40c0600, 0xfa000020, 0xbf8cc07f], &body);
    assert!(err.contains("integer chain post-exit sampler"), "{err}");
}

#[test]
fn discard_snapshot_integer_rejects_post_exit_pointer() {
    let mut words = DISCARD_SAVED_ARM.to_vec();
    words.splice(15..15, [0xf4201a80, 0xfa000000, 0xbf8cc07f, 0x816a816a]);
    words[7] = 0xbf84000f;
    let err = catalog_inputs(&words, 9, [0, 0, 4, 0xc0000, 0, 0])
        .err()
        .unwrap();
    assert!(err.contains("integer chain post-exit pointer"), "{err}");
}

#[test]
fn discard_snapshot_uniform_pack() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(
        5..5,
        [0x876a8110, 0x7e040c6a, 0x816b8211, 0x996a6a6b, 0x7e06026a],
    );
    discard_snapshot_catalog(&words).expect("uniform VCC data pack");
    for (at, value) in [
        (5, 0x876a811f),
        (7, 0x816b821f),
        (8, 0x996a1f6b),
        (8, 0x996a6a1f),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        expect_discard_stop(discard_snapshot_catalog(&bad), DISCARD_PROJECTION);
    }
    let mut low = words.clone();
    low[7] = 0x816a8211;
    low[8] = 0x996a106a;
    discard_snapshot_catalog(&low).expect("VCC low and ordinary scalar pack");
    for at in [5, 7, 8] {
        let mut stale = words.clone();
        stale.insert(at + 1, 0x26060600);
        stale.insert(at + 1, 0x020402f9);
        expect_discard_stop(discard_snapshot_catalog(&stale), DISCARD_PROJECTION);
    }
    words.insert(8, 0x7c040300);
    expect_discard_stop(discard_snapshot_catalog(&words), DISCARD_PROJECTION);
}

#[test]
fn discard_snapshot_rsq_table() {
    let build = |ops: &[u32], mode, control| {
        let mut words = DISCARD_SNAPSHOT.to_vec();
        words.splice(5..5, ops.iter().copied());
        catalog_inputs(&words, 9, [0, 0, 2, mode, 0, control])
    };
    for ops in [&[0x7e045d01][..], &[0x7e045d01, 0x7e045d02]] {
        let rows = build(ops, 0xc0000, 0).expect("discard snapshot RSQ");
        let mut data = String::new();
        rows.emit(&mut data).unwrap();
        assert_eq!(data.matches(".logexp_abi = 2").count(), 1);
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX]]);
        for slot in [2, 3, 7] {
            assert_eq!(
                spv.windows(4)
                    .filter(|w| w[0] == 0x40047 && w[2..] == [33, slot])
                    .count(),
                1
            );
        }
    }
    let mut data = String::new();
    build(&[], 0xc0000, 0).unwrap().emit(&mut data).unwrap();
    assert!(!data.contains(".logexp_abi"));
    let form = "NGG wave64 VOP1 VGPR, FLOAT_MODE 0xc0 and IEEE off";
    for (mode, control, reason) in [
        (0xc0000, 0x8000, form),
        (0x8c0000, 0, "inputs and mode c0"),
        (0xf0000, 0, "inputs and mode c0"),
    ] {
        expect_discard_stop(build(&[0x7e045d01], mode, control), reason);
    }
    for (ops, reason) in [
        (&[0x7e045d02][..], "uninitialized VGPR source"),
        (&[0x7e045c10], form),
        (&[0x7e045cff, 0], form),
        (&[0xd5ae0002, 0x00000101], form),
        (&[0x7e045cf9, 0x00060601], DISCARD_PROJECTION),
    ] {
        expect_discard_stop(build(ops, 0xc0000, 0), reason);
    }
}

#[test]
fn discard_snapshot_reciprocal() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.insert(5, 0x7e045501);
    discard_snapshot_catalog(&words).expect("discard snapshot reciprocal");
    for (pair, reason) in [
        ([0x7e0454ff, 0], "V_RCP_F32 (vector ALU)"),
        ([0xd5aa0002, 0x00000101], "V_RCP_F32 (vector ALU)"),
        ([0x7e0454f9, 0x00060601], DISCARD_PROJECTION),
    ] {
        let mut bad = words.clone();
        bad.splice(5..6, pair);
        expect_discard_stop(discard_snapshot_catalog(&bad), reason);
    }
    for (bad, reason) in [
        (0x7e045502, "uninitialized VGPR source"),
        (0x7e045410, "V_RCP_F32 (vector ALU)"),
        (0x7e045701, "V_RCP_IFLAG_F32 (vector ALU)"),
    ] {
        words[5] = bad;
        expect_discard_stop(discard_snapshot_catalog(&words), reason);
    }
}

#[test]
fn discard_snapshot_mix() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(5..5, [0xcc200002, 0x1c020300]);
    for (sel, half, abs, neg, c) in [
        (0, 3, 0, 4, 240),
        (3, 3, 0, 0, 256),
        (0, 3, 0, 0, 256),
        (0, 2, 0, 4, 240),
        (2, 2, 7, 0, 256),
        (2, 2, 0, 4, 240),
        (0, 2, 3, 0, 256),
    ] {
        let mut good = words.clone();
        good[5] |= sel << 11 | abs << 8;
        good[6] = 0x20300 | c << 18 | half << 27 | neg << 29;
        discard_snapshot_catalog(&good).expect("discard paired half mix");
    }
    for (at, bit) in [(5, 15), (5, 11), (5, 8), (6, 8), (6, 17), (6, 29)] {
        let mut bad = words.clone();
        bad[at] ^= 1 << bit;
        expect_discard_stop(discard_snapshot_catalog(&bad), DISCARD_PROJECTION);
    }
}

#[test]
fn discard_snapshot_sdwa_chain() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(
        5..5,
        [
            0x7c040300, 0x020402f9, 0x26060600, 0x020602f9, 0x06160602, 0x100806f9, 0x06062602,
            0x100a08f9, 0x16062603, 0x200c0af9, 0x068626f0,
        ],
    );
    discard_snapshot_catalog(&words).expect("discard SDWA chain");
    for (at, bit) in [(7, 31), (7, 20), (9, 13), (11, 21), (13, 29), (15, 28)] {
        let mut bad = words.clone();
        bad[at] ^= 1 << bit;
        expect_discard_stop(discard_snapshot_catalog(&bad), DISCARD_PROJECTION);
    }
    words.remove(5);
    expect_discard_stop(discard_snapshot_catalog(&words), DISCARD_PROJECTION);
}

#[test]
fn discard_snapshot_sdwa_add() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(5..5, [0x060402f9, 0x06062600]);
    for mode in [0xc0000, 0x2c0000] {
        let rows = catalog_inputs(&words, 9, [0, 0, 2, mode, 0, 0]).expect("keyed SDWA add");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_ne!(key.requirements & 8192, 0);
        assert_eq!(key.mode & (1 << 21), mode & (1 << 21));
        assert!(spv.contains(&0x0005_0081));
    }
    for (left, right) in [(0x060402f9, 0x06862610), (0x060420f9, 0x86062600)] {
        let mut scalar = words.clone();
        scalar[5] = left;
        scalar[6] = right;
        discard_snapshot_catalog(&scalar).expect("waited scalar add");
        scalar[2..7].rotate_left(1);
        expect_discard_stop(
            discard_snapshot_catalog(&scalar),
            "V_ADD_F32 (pixel discard snapshot scalar wait)",
        );
    }
    for bit in [8, 11, 13, 14, 15, 16, 19, 20, 21, 22, 24, 27, 28, 29, 30] {
        let mut bad = words.clone();
        bad[6] ^= 1 << bit;
        expect_discard_stop(discard_snapshot_catalog(&bad), DISCARD_PROJECTION);
    }
    for (at, value, reason) in [
        (5, 0x060404f9, "uninitialized VGPR source"),
        (6, 0x06062602, "uninitialized VGPR source"),
        (6, 0x06862624, DISCARD_PROJECTION),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        expect_discard_stop(discard_snapshot_catalog(&bad), reason);
    }
}

#[test]
fn discard_snapshot_sdwa_sub() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(5..5, [0x080400f9, 0x06860610]);
    discard_snapshot_catalog(&words).expect("ready scalar minus VGPR");
    for operand in [0x06850610, 0x06860624, 0x06860710] {
        let mut bad = words.clone();
        bad[6] = operand;
        expect_discard_stop(discard_snapshot_catalog(&bad), DISCARD_PROJECTION);
    }
    words[2..7].rotate_left(1);
    expect_discard_stop(
        discard_snapshot_catalog(&words),
        "V_SUB_F32 (pixel discard snapshot scalar wait)",
    );
}

#[test]
fn discard_snapshot_clamped_scalar_sub() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(5..5, [0x080400f9, 0x06862610]);
    for mode in [0xc0000, 0x2c0000] {
        let rows = catalog_inputs(&words, 9, [0, 0, 2, mode, 0, 0]).expect("clamped snapshot sub");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(key.mode & (1 << 21), mode & (1 << 21));
        assert_ne!(key.requirements & 8192, 0);
        assert!(spv[5..].contains(&0x0005_0083));
    }
    for operand in [0x06852610, 0x06862624, 0x06862710, 0x06866610, 0x06962610] {
        let mut bad = words.clone();
        bad[6] = operand;
        expect_discard_stop(discard_snapshot_catalog(&bad), DISCARD_PROJECTION);
    }
    words[2..7].rotate_left(1);
    expect_discard_stop(
        discard_snapshot_catalog(&words),
        "V_SUB_F32 (pixel discard snapshot scalar wait)",
    );
}

#[test]
fn discard_snapshot_scalar_sub_bits() {
    let mut words = discard_compare_words().to_vec();
    words.splice(
        21..21,
        [0x7e14021d, 0x081414f9, 0x0686261c, 0x7d84141e, 0x02101080],
    );
    words.splice(6..6, [0xf4080700, 0xfa000050]);
    for mode in [0xc0000, 0x2c0000] {
        let rows = catalog_inputs(&words, 9, [0, 0, 2, mode, 0, 0]).expect("compare sub bits");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 16]]);
        assert!(spv[5..].contains(&0x0005_0083));
    }
}

#[test]
fn discard_snapshot_mask_sampler_wait() {
    let mut words = discard_compare_words().to_vec();
    words.splice(7..7, [0xf4000700, 0xfa000000, 0x881b801b, 0xbf8cc07f]);
    let run = discard_snapshot_catalog;
    let rows = run(&words).expect("sampler OR disjoint from scalar load");
    let key = rows.entries.first_key_value().unwrap().0;
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 16]]);
    for (at, op) in [(7, 0xf40006c0), (9, 0x881b801c), (9, 0x881b811b)] {
        let mut bad = words.clone();
        bad[at] = op;
        assert!(run(&bad).is_err(), "{at} {op:x}");
    }
}

#[test]
fn discard_snapshot_mask_chain() {
    let mut chain = discard_compare_words().to_vec();
    chain.splice(21..21, [0x7c0206f0, 0x87ea6a02, 0x02101100]);
    chain.splice(
        6..6,
        [
            0x7c0700f9, 0x86868280, 0x7c0d00f9, 0x86860080, 0x87ea6a02, 0x8782026a,
        ],
    );
    let run = discard_snapshot_catalog;
    let rows = run(&chain).expect("snapshot comparison mask chain across unrelated loads");
    let key = rows.entries.first_key_value().unwrap().0;
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 16]]);
    for (at, inst) in [
        (10, 0x87ea6a00),
        (10, 0x87ea6a03),
        (10, 0x87ea6a10),
        (10, 0x87906a02),
        (11, 0x8782106a),
        (11, 0x87fe026a),
        (28, 0x87ea6a10),
        (29, 0x7e10026a),
    ] {
        let mut bad = chain.clone();
        bad[at] = inst;
        assert!(run(&bad).is_err(), "{at} {inst:x}");
    }
    for op in [0xbe820300, 0xbe830300] {
        let mut bad = chain.clone();
        bad.insert(28, op);
        let reason = run(&bad).err().unwrap();
        assert!(reason.contains("not a lane mask"), "{reason}");
    }
    for (tail, reason) in [
        (&[0xf4000701, 0xfa000000][..], "scalar S_LOAD_DWORD root"),
        (&[0xf4000700, 0x04000000], "scalar S_LOAD_DWORD index"),
        (&[0xbe840302], "unavailable scalar"),
    ] {
        let mut bad = chain.clone();
        bad.splice(13..13, tail.iter().copied());
        let error = run(&bad).err().unwrap();
        assert!(error.contains(reason), "{error}");
    }
    let mut descriptor = chain.clone();
    descriptor.insert(15, 0x87880202);
    let error = run(&descriptor).err().unwrap();
    assert!(error.contains("unavailable scalar image"), "{error}");
}

#[test]
fn discard_snapshot_mask_pixels() {
    let mut chain = discard_compare_words().to_vec();
    chain.splice(
        21..21,
        [
            0x7c0610f9, 0x06068204, 0x7c060708, 0x8782026a, 0x7c020cf0, 0x87ea6a02, 0x02101100,
        ],
    );
    let rows = discard_snapshot_catalog(&chain).expect("red interval and depth comparison");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 16]]);
    if let Some(path) = std::env::var_os("RELIFT_MASK_CHAIN_FIXTURE") {
        use std::fmt::Write;
        let mut text = String::new();
        for (suffix, data) in [("Code", chain.as_slice()), ("", spv.as_slice())] {
            write!(
                text,
                "static const uint32_t DiscardSnapshotCompare{suffix}[] = {{"
            )
            .unwrap();
            for value in data {
                write!(text, "0x{value:08x},").unwrap();
            }
            text.push_str("};\n");
        }
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
}

#[test]
fn discard_snapshot_mask_join() {
    for before in [&[][..], &[0xbe860400], &[0x7c0700f9, 0x86868680]] {
        let mut words = DISCARD_GUARDED_LOADS.to_vec();
        words[2] = 0xbf840009;
        words.splice(10..10, [0x7c0d00f9, 0x86868680, 0x87ea0606]);
        words.splice(1..1, before.iter().copied());
        let error = discard_guarded_catalog(&words).err().unwrap();
        assert!(error.contains("not a lane mask"), "{error}");
    }
}

#[test]
fn discard_snapshot_mask_existing_forms() {
    let rows = branch_catalog(&WAVE_BRANCH).unwrap();
    let key = rows.entries.first_key_value().unwrap().0;
    let fields = rows.pixel_snapshots[key]
        .emit(&mut String::new(), 0)
        .unwrap();
    assert!(fields.contains(".pixel_predicate_count = 2"));
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.insert(2, 0x878a8080);
    discard_snapshot_catalog(&words).unwrap();
    words[2] = 0x87908080;
    let error = discard_snapshot_catalog(&words).err().unwrap();
    assert!(error.contains("pending overwrite"), "{error}");
}

#[test]
fn snapscalar_select() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(3..3, [0xbf068010, 0x858c0010, 0x85ea807e]);
    let run = discard_snapshot_catalog;
    words.insert(8, 0x02000300);
    run(&words).unwrap();
    let mut same = words.clone();
    same[4] = 0x85901010;
    run(&same).unwrap();
    for (at, inst) in [
        (2, 0xbf8c017f),
        (3, 0xbf800000),
        (4, 0x858c0011),
        (4, 0x858c006a),
        (4, 0x85900010),
        (5, 0x85ea8010),
    ] {
        let mut bad = words.clone();
        bad[at] = inst;
        assert!(run(&bad).is_err(), "{at}");
    }
}

#[test]
fn exact_discard_snapshots_loaded_image() {
    let rows = discard_snapshot_catalog(&DISCARD_SNAPSHOT).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_ne!(key.requirements & 16384, 0);
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 8);
    assert_eq!(plan.samples, [[0, u32::MAX]]);
    assert!(spv[5..].contains(&0x0007_005f));
    assert!(spv[5..].contains(&0x0001_00fc));
}

const DISCARD_GUARDED_LOADS: [u32; 18] = [
    0x7e0802f2, 0xbf068102, 0xbf840007, 0xf4000100, 0xfa000000, 0xf4000140, 0xfa000004, 0xbf8cc07f,
    0x36080804, 0x36080805, 0x7c2208f0, 0xbf880003, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890,
    0, 0xbf810000,
];

fn discard_guarded_catalog(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 9, [0, 0, 3, 0xc0000, 0, 0])
}

#[test]
fn discard_execz_refuses_plain_load_after_null_exit() {
    let mut words = [
        0x7e0802f0, 0x7c2208f0, 0xbf880007, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0x36080804,
        0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let why = discard_guarded_catalog(&words)
        .err()
        .expect("accepted plain snapshot load after empty EXEC");
    assert!(why.contains("scalar load after EXECZ null exit"), "{why}");
    words[..6].rotate_right(3);
    words[5] = 0xbf880004;
    let rows = discard_guarded_catalog(&words).expect("load dominates the EXECZ exit");
    let (key, _) = rows.entries.first_key_value().unwrap();
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 1);
    let mut c = String::new();
    plan.emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 0, 0, 0, false }"));
}

#[test]
fn exact_discard_snapshots_guarded_scalar_loads() {
    let rows = discard_guarded_catalog(&DISCARD_GUARDED_LOADS).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 4 | 16384 | 8192);
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 2);
    assert!(plan.samples.is_empty());
    let mut c = String::new();
    plan.emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 3, 1, 1, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 3, 1, 1, false }"));
    assert!(spv[5..].contains(&0x0001_00fc));
}

#[test]
fn discard_uniform_guard_empty_region_needs_no_cpu_compare() {
    let mut words = DISCARD_GUARDED_LOADS.to_vec();
    words[1] = 0xbf060202;
    words[2] = 0xbf840001;
    words.insert(3, 0x7e100280);
    let rows = discard_guarded_catalog(&words).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 0, 0, 0, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 0, 0, 0, false }"));
}

#[test]
fn discard_uniform_guard_empty_region_preserves_snapshot_inputs() {
    let mut words = DISCARD_GUARDED_LOADS.to_vec();
    words[2] = 0xbf840001;
    words.insert(3, 0xbe800300);
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(err.contains("scalar S_LOAD_DWORD root"), "{err}");

    words[3] = 0xbe860306;
    words.splice(1..1, [0xf4000180, 0xfa000008, 0xbf8cc07f]);
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(err.contains("bypass overwrites a loaded scalar"), "{err}");
}

#[test]
fn discard_uniform_guard_uses_prior_snapshot_word_and_literal_inequality() {
    let mut words = DISCARD_GUARDED_LOADS.to_vec();
    words.splice(
        1..2,
        [0xf4000180, 0xfa000008, 0xbf8cc07f, 0xbf07ff06, 0x345],
    );
    let rows = discard_guarded_catalog(&words).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 3);
    let mut c = String::new();
    plan.emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 8, 0, 0, 0, 0, 0, false }"));
    assert!(c.contains("{ 1, 1, 0, 0, 0, 33, 837, 0, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 33, 837, 0, false }"));
}

const DISCARD_DIAMOND: &[u32] = &[
    0xbf068102, 0xbf840005, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0x7e080204, 0xbf820004, 0xf4000100,
    0xfa000004, 0xbf8cc07f, 0x7e080204, 0x7c2208f0, 0xbf880003, 0xf800180f, 0x04040404, 0xbf810000,
    0xf8001890, 0, 0xbf810000,
];

#[test]
fn discard_diamond_rejects_arm_local_scc_after_join() {
    let mut words = DISCARD_DIAMOND.to_vec();
    words[1] = 0xbf840006;
    words.insert(6, 0xbf068002);
    words.splice(12..12, [0xbf840001, 0x7e080280]);
    let err = discard_guarded_catalog(&words)
        .err()
        .expect("branch consumed arm-local SCC after load diamond");
    assert!(err.contains("conditional scalar or coverage"), "{err}");
    words.insert(12, 0xbf068102);
    discard_guarded_catalog(&words).expect("uniform compare after join");
}

#[test]
fn discard_diamond_requires_fresh_scc_for_select() {
    for writes in [false, true] {
        let mut words = DISCARD_DIAMOND.to_vec();
        words.insert(11, 0x85860000);
        if writes {
            words[1] = 0xbf840006;
            words.insert(6, 0xbf068002);
        }
        let err = discard_guarded_catalog(&words).err().unwrap();
        assert!(err.contains("conditional scalar or coverage"), "{err}");
        words.insert(11 + usize::from(writes), 0xbf068102);
        discard_guarded_catalog(&words).expect("fresh SCC for select");
    }
}

#[test]
fn discard_diamond_freezes_complementary_guards() {
    let rows = discard_guarded_catalog(DISCARD_DIAMOND).expect("two uniform snapshot arms");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 3, 1, 1, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 3, 1, 0, false }"));
    assert!(spv.contains(&0x0001_00fc));
    for (k, bad) in [
        (0, 0xbf068104),
        (1, 0xbf840004),
        (4, 0xbf8cc17f),
        (5, 0x7e0a0204),
        (6, 0xbf820005),
        (7, 0xf4000102),
        (9, 0xbf8cc17f),
        (10, 0x7e0a0204),
    ] {
        let mut words = DISCARD_DIAMOND.to_vec();
        words[k] = bad;
        assert!(discard_guarded_catalog(&words).is_err(), "word {k}");
    }
}

#[test]
fn discard_diamond_refuses_crossing_and_unfrozen_branches() {
    let mut words = DISCARD_DIAMOND.to_vec();
    words[6] = 0xbf850004;
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(err.contains("crossing or deep forward regions"), "{err}");
    words[6] = DISCARD_DIAMOND[6];
    words.insert(1, 0x87068002);
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(err.contains("snapshot SCC"), "{err}");
}

#[test]
fn discard_diamond_image_slots_use_each_arms_own_load() {
    let mut words = vec![0xf4000180, 0xfa000008, 0xbf8cc07f, 0xbf078006, 0xbf850009];
    words.extend_from_slice(&DISCARD_SNAPSHOT[..8]);
    words.push(0xbf820008);
    words.extend_from_slice(&DISCARD_SNAPSHOT);
    words[15] = 0xfa000040;
    let rows = discard_snapshot_catalog(&words).expect("waited scalar image selection");
    let (key, _) = rows.entries.first_key_value().unwrap();
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.samples, [[1, u32::MAX], [9, u32::MAX]]);
    let mut c = String::new();
    plan.emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 8, 32, 0, 0, 33, 0, 1, false }"));
    assert!(c.contains("{ 1, 8, 64, 0, 0, 33, 0, 0, false }"));
    rows.emit_indirect(&mut c).unwrap();
    assert_eq!(c.matches(".allow_skipped = 1").count(), 2);
    words[14] = 0xf40c0200;
    let err = discard_snapshot_catalog(&words).err().unwrap();
    assert!(err.contains("unavailable scalar image"), "{err}");
}

const DISCARD_SAVED_ARM: &[u32] = &[
    0xbe90047e, 0xbefe0a7e, 0x7e0802f2, 0xbf078103, 0xbf840003, 0x7c080802, 0x8a906a10, 0xbf84000b,
    0xbefe0410, 0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf4000182, 0xfa000000, 0xbf8cc07f, 0x7e080206,
    0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

#[test]
fn discard_snapshot_vcc_bits() {
    for (mode, tail, count) in [
        (
            0xc0000,
            &[0xf4001a80, 0xfa000068, 0xbf8cc07f, 0x7e14466a][..],
            26,
        ),
        (
            0x2c0000,
            &[
                0xf4241a8e, 0xfa000000, 0xbf8cc07f, 0x7e1402f2, 0x7e1602f2, 0xd541000a, 0x042a146b,
                0xd541000a, 0x042e146a,
            ][..],
            27,
        ),
    ] {
        let mut words = discard_compare_words().to_vec();
        words.splice(21..21, tail.iter().copied().chain([0x7d841420, 0x02101080]));
        words.splice(6..6, [0xf4080700, 0xfa000050, 0xf4000800, 0xfa000060]);
        let rows =
            catalog_inputs(&words, 9, [0, 0, 2, mode, 0, 0]).expect("compare loaded VCC bits");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        let plan = &rows.pixel_snapshots[key];
        assert_eq!(plan.word_count(), count);
        assert_eq!(plan.samples, [[0, u32::MAX], [8, 16]]);
        assert!(spv[5..].contains(&0x0001_00fc));
    }
}

#[test]
fn discard_snapshot_loaded_vcc_data() {
    let build = |load: u32, consume: &[u32]| {
        let mut w = DISCARD_SNAPSHOT.to_vec();
        let mut body = vec![load, 0xfa000000, 0xbf8cc07f];
        body.extend_from_slice(consume);
        body.push(0x7c081002);
        w.splice(8..8, body);
        w
    };
    let run = |w: &[u32]| catalog_inputs(w, 9, [0, 0, 8, 0x2c0000, 0, 0]);
    let low = build(0xf4001a80, &[0x7e10466a]);
    let pair = build(
        0xf4241a82,
        &[0xd5410008, 0x0422106b, 0xd5410008, 0x0422106a],
    );
    for (words, size) in [(&low, 9), (&pair, 10)] {
        let rows = run(words).expect("waited VCC data");
        let (key, _) = rows.entries.first_key_value().unwrap();
        assert_eq!(rows.pixel_snapshots[key].word_count(), size);
        let mut bad = words.clone();
        bad[10] = 0xbf8cc17f;
        assert!(run(&bad).is_err());
    }
    let mut repeated = pair.clone();
    repeated.splice(13..13, [0xd5410008, 0x0422106b]);
    assert!(run(&repeated).is_err());
    for insert in [0x7e10026a, 0x7e10026b, 0x02101080, 0xbeea0480] {
        let mut bad = pair.clone();
        bad.insert(13, insert);
        let why = run(&bad).err().expect("extra VCC reader or writer");
        assert!(why.contains("snapshot scalar destination"), "{why}");
    }
    let mut no_wait = pair.clone();
    no_wait.remove(10);
    assert!(run(&no_wait).is_err());
    let mut no_kill = pair.clone();
    no_kill.remove(15);
    let why = run(&no_kill).err().expect("no disjoint compare");
    assert!(why.contains("snapshot scalar destination"), "{why}");
    for bad in [
        build(0xf4001a80, &[0x7e10466b]),
        build(0xf4241a82, &[0x02101080]),
        build(0xf4241a82, &[0x7c0c106a]),
        build(
            0xf4241a82,
            &[0xd5410008, 0x0422106b, 0xf4000135, 0xfa000000, 0xbf8cc07f],
        ),
    ] {
        assert!(run(&bad).is_err());
    }
}

#[test]
fn discard_snapshot_ge_low_overlap() {
    let mut words = DISCARD_SAVED_ARM.to_vec();
    words[5] = 0x7c0c086a;
    words.splice(3..3, [0xf4201a80, 0xfa000000, 0xbf8cc07f]);
    let run = |w: &[u32], mode| catalog_inputs(w, 9, [0, 0, 4, mode, 0, 0]);
    let why = run(&words, 0x2c0000).err().unwrap();
    assert_eq!(why, "pixel snapshot bypass overwrites a loaded scalar");
    words.drain(6..8);
    let rows = run(&words, 0x2c0000).expect("compact low GE");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].word_count(), 4);
    assert_ne!(key.mode & (1 << 21), 0);
    assert!(spv.contains(&0x0001_00fc));
    use super::{Options, Stage};
    use relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot;
    use relift_gpu_amdgpu::{Decode, Isa};

    let lower = |w: &[u32], float_mode, ieee, clamp| {
        let mut options = Options::graphics(Stage::Pixel, 4, 0);
        options.wave64 = true;
        options.color_format = 9;
        options.float_mode = float_mode;
        options.ieee = ieee;
        options.dx10_clamp = clamp;
        lower_pixel_discard_snapshot(&Isa::Ps5.decode_all(w).unwrap(), &options)
    };
    lower(&words, 0xc0, false, Some(true)).unwrap();
    for (mode, ieee, clamp) in [
        (0xf0, false, Some(true)),
        (0xc0, true, Some(true)),
        (0xc0, false, Some(false)),
        (0xc0, false, None),
    ] {
        assert!(lower(&words, mode, ieee, clamp).is_err());
    }
    let mut wide = words.clone();
    wide.splice(6..7, [0xd406006a, 0x0002086a]);
    assert!(lower(&wide, 0xc0, false, Some(true)).is_err());
    let mut high = words.clone();
    high[6] = 0x7c0c086b;
    high.insert(6, 0x816b8100);
    assert!(lower(&high, 0xc0, false, Some(true)).is_err());
    assert!(run(&words, 0xc0000).is_err());
    for (at, value) in [
        (5, 0xbf8cc17f),
        (6, 0x7c0c086b),
        (6, 0x7c08086a),
        (6, 0x7c0c106a),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        assert!(run(&bad, 0x2c0000).is_err(), "{at}");
    }
}

#[test]
fn discard_snapshot_ge_pixels() {
    let mut words = discard_compare_words().to_vec();
    words.splice(
        21..21,
        [
            0xf4201a8e, 0xfa000000, 0xbf8cc07f, 0x7e140220, 0x7c0c146a, 0x02101080,
        ],
    );
    words.splice(6..6, [0xf4080700, 0xfa000050, 0xf4000800, 0xfa000060]);
    let mode = 0x2c0000;
    let rows = catalog_inputs(&words, 9, [0, 0, 2, mode, 0, 0]).expect("compact low GE pixels");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 26);
    assert_eq!(plan.samples, [[0, u32::MAX], [8, 16]]);
    assert!(spv[5..].contains(&0x0001_00fc));
}

#[test]
fn discard_coverage_arm_reads_checked_pointer_after_saved_exit() {
    let lower = |w: &[u32]| catalog_inputs(w, 9, [0, 0, 4, 0xc0000, 0, 0]);
    let rows = lower(DISCARD_SAVED_ARM).expect("conditional saved mask");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    let plan = &rows.pixel_snapshots[key];
    assert_eq!(plan.word_count(), 3);
    let mut c = String::new();
    plan.emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 2, 0, 0, 0, 0, 0, 0, false }"));
    assert!(c.contains("{ 33, 1, 0, 0, 0, 0, 0, 0, false }"));
    assert!(spv.contains(&0x0001_00fc));

    use super::{Options, Stage};
    use relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot;
    use relift_gpu_amdgpu::{Decode, Isa};
    let mut position = DISCARD_SAVED_ARM.to_vec();
    position[5] = 0x7c080402;
    position.insert(0, 0xbefc0304);
    let program = Isa::Ps5.decode_all(&position).unwrap();
    let mut options = Options::graphics(Stage::Pixel, 4, 0x100);
    options.wave64 = true;
    options.color_format = 9;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.dx10_clamp = Some(false);
    let err = lower_pixel_discard_snapshot(&program, &options).unwrap_err();
    assert!(err.to_string().contains("pixel discard snapshot launch"));
    options.ps_input_addr = 0x2302;
    let pos = lower_pixel_discard_snapshot(&program, &options).unwrap();
    assert!(pos.contains(&0x0001_00fc));
    for (at, bad) in [
        (4, 0xbf840002),
        (6, 0x8a926a10),
        (8, 0xbefe0412),
        (11, 0xbf8cc17f),
        (12, 0xf4000188),
        (13, 0xd4000000),
    ] {
        let mut words = DISCARD_SAVED_ARM.to_vec();
        words[at] = bad;
        assert!(lower(&words).is_err(), "word {at}");
    }
}

#[test]
fn discard_coverage_arm_preserves_scalar_guard_after_unconditional_exit() {
    let mut words = DISCARD_SAVED_ARM.to_vec();
    words.drain(3..5);
    words[5] = 0xbf84000d;
    words.splice(7..7, [0xbf068102, 0xbf840007]);
    let rows = discard_guarded_catalog(&words).expect("guard after saved mask exit");
    let (key, _) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 2, 0, 0, 0, 3, 1, 1, false }"));
    assert!(c.contains("{ 33, 1, 0, 0, 0, 3, 1, 1, false }"));
    words[7] = 0xbf060202;
    assert!(discard_guarded_catalog(&words).is_err());
}

const DISCARD_FORWARD: &[u32] = &[
    0x7e0802f2, 0xbf078102, 0xbe8203f2, 0xbf850009, 0xf4000080, 0xfa000000, 0xbf8cc07f, 0xbf070280,
    0xbf840004, 0xf4000140, 0xfa000004, 0xbf8cc07f, 0x36080805, 0x36080802, 0x7c2208f0, 0xbf880003,
    0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

#[test]
fn discard_forward_nested_preserves_the_scalar_on_the_bypass() {
    let rows = discard_guarded_catalog(DISCARD_FORWARD).expect("nested SCC1 snapshot fallback");
    let (key, _) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 3, 1, 1, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 3, 1, 1, false, 33, 0, 0 }"));
    let mut words = DISCARD_GUARDED_LOADS;
    words[2] = 0xbf850007;
    let rows = discard_guarded_catalog(&words).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    c.clear();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 3, 1, 0, false }"));
}

#[test]
fn discard_forward_refuses_a_third_load_guard() {
    let mut words = DISCARD_NESTED.to_vec();
    words[2] = 0xbf84000c;
    words[8] = 0xbf840006;
    words.splice(9..9, [0xbf068102, 0xbf850004]);
    let why = discard_guarded_catalog(&words).err().unwrap();
    assert!(why.contains("representable guards"), "{why}");
}

#[test]
fn discard_forward_interpolation_must_finish_before_the_join() {
    let mut words = [
        0xbefc0302, 0x7e1002f2, 0xbf068000, 0xbf850002, 0xc8200000, 0xc8210001, 0xf4000100,
        0xfa000000, 0xbf8cc07f, 0xd5480006, 0x02051105, 0x7e0e0204, 0x7c2204ff, 0x41880000,
        0xbf880003, 0xf800180f, 0x07060708, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let fields = [0x2b02, 0x2b02, 2, 0xc0000, 0, 1];
    catalog_inputs(&words, 9, fields).expect("complete guarded center pair");
    words[3] = 0xbf850001;
    let why = catalog_inputs(&words, 9, fields).err().unwrap();
    assert!(why.contains("join splits interpolation"), "{why}");
    words[3] = 0xbf850002;
    words[1] = 0x7e1202f2;
    let why = catalog_inputs(&words, 9, fields).err().unwrap();
    assert!(why.contains("uninitialized VGPR export"), "{why}");
}

#[test]
fn discard_forward_rejoins_sibling_and_nested_arithmetic() {
    let mut words = DISCARD_NESTED.to_vec();
    words[2] = 0xbf84000d;
    words.splice(13..13, [0xbf068102, 0xbf850001, 0x7e0802f2]);
    words.splice(16..16, [0xbf068102, 0xbf840001, 0x7e0802f2]);
    discard_guarded_catalog(&words).expect("sibling snapshot regions");
    words[0] = 0x7e0e02f2;
    let reason = discard_guarded_catalog(&words).err().unwrap();
    assert!(reason.contains("uninitialized VGPR"), "{reason}");
}

#[test]
fn discard_uniform_guard_rejects_clobbered_scc() {
    let mut words = DISCARD_GUARDED_LOADS.to_vec();
    words.insert(2, 0x87068002);
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(err.contains("snapshot SCC"), "{err}");
}

#[test]
fn discard_uniform_guard_rejects_use_of_skipped_scalar_at_join() {
    let mut words = DISCARD_GUARDED_LOADS;
    words[9] = 0x360808f2;
    words[2] = 0xbf840005;
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(err.contains("conditional scalar"), "{err}");
}

#[test]
fn discard_uniform_guard_requires_full_scalar_wait() {
    let mut words = DISCARD_GUARDED_LOADS;
    words[7] = 0xbf8cc17f;
    let err = discard_guarded_catalog(&words).err().unwrap();
    assert!(
        err.contains("scalar wait") || err.contains("pending join"),
        "{err}"
    );
}

const DISCARD_NESTED: &[u32] = &[
    0x7e0802f2, 0xbf068102, 0xbf84000a, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0x36080804, 0xbf070480,
    0xbf840004, 0xf4000140, 0xfa000004, 0xbf8cc07f, 0x36080805, 0x7c2208f0, 0xbf880003, 0xf800180f,
    0x04040404, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

const DISCARD_SURVIVORS: &[u32] = &[
    0xbe90047e, 0xbefe0a7e, 0x7e080202, 0x7c0808f0, 0x8a906a10, 0xbf840008, 0xbefe0410, 0xf4000100,
    0xfa000000, 0xbf8cc07f, 0x7e080204, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0,
    0xbf810000,
];

#[test]
fn discard_refuses_load_after_distinct_mask_exit() {
    let mut late = DISCARD_SURVIVORS.to_vec();
    late[4] = 0x8a926a10;
    late[6] = 0xbefe0412;
    let Some(err) = discard_guarded_catalog(&late).err() else {
        panic!("accepted scalar load after distinct mask exit");
    };
    assert!(
        err.contains("scalar load after distinct mask exit"),
        "{err}"
    );
}

#[test]
fn discard_accepts_image_after_distinct_mask_exit() {
    let words = [
        0xbe98047e, 0xbefe0a7e, 0xf40c0400, 0xfa000000, 0xf4040200, 0xfa000020, 0xbf8cc07f,
        0x7e040208, 0x7e0a0281, 0x7e000209, 0x7c0800f0, 0x8a9a6a18, 0xbf840008, 0xbefe041a,
        0xf0000d0a, 0x00040802, 5, 0xbf8c3f70, 0xf800180f, 0x0a090908, 0xbf810000, 0xf8001890, 0,
        0xbf810000,
    ];
    discard_snapshot_catalog(&words).expect("descriptor ready before distinct mask exit");
}

#[test]
fn discard_nested_tests_loaded_word_only_inside_outer_arm() {
    let rows = discard_guarded_catalog(DISCARD_NESTED).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 3, 1, 1, false }"));
    assert!(c.contains("{ 1, 1, 4, 0, 0, 3, 1, 1, false, 33, 0, 0 }"));
}

#[test]
fn discard_nested_survivors_use_checked_snapshot() {
    let rows = discard_guarded_catalog(DISCARD_SURVIVORS).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    let mut c = String::new();
    rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(c.contains("{ 1, 1, 0, 0, 0, 0, 0, 0, false }"));
    assert!(spv[5..].contains(&0x0001_00fc));
}

#[test]
fn discard_nested_rejects_unproved_control() {
    for (k, word) in [(8, 0xbf840005), (7, 0xbf070580), (5, 0xbf8cc17f)] {
        let mut words = DISCARD_NESTED.to_vec();
        words[k] = word;
        assert!(discard_guarded_catalog(&words).is_err(), "{k}");
    }
    for (k, word) in [(4, 0x8a906a08), (6, 0xbefe0412), (7, 0xf4000400)] {
        let mut words = DISCARD_SURVIVORS.to_vec();
        words[k] = word;
        assert!(discard_guarded_catalog(&words).is_err(), "{k}");
    }
}

#[test]
fn discard_execz_nested_samples_only_survivors() {
    let words = [
        0xf40c0400, 0xfa000000, 0xf4040200, 0xfa000020, 0xbf8cc07f, 0x7e040208, 0x7e0a0281,
        0x7e000209, 0x7e100280, 0x7e120280, 0x7e140280, 0xbeea047e, 0x7c2800ff, 0x40000000,
        0xbf880006, 0x7c2200f0, 0xbf880004, 0xf0000d0a, 0x00040802, 5, 0xbf8c3f70, 0xbefe046a,
        0xbf800000, 0x7c280080, 0xbf880001, 0x7e1002f2, 0xbefe046a, 0x7c2200f0, 0xbf880003,
        0xf800180f, 0x0a090908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = discard_snapshot_catalog(&words).expect("empty EXEC skips image");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX]]);
    assert!(spv.contains(&0x0007_005f));
    assert!(spv.contains(&0x0001_00fc));
    for (at, bad) in [
        (11, 0xbe8c0480),
        (15, 0x7c0200f0),
        (16, 0xbf880005),
        (20, 0xbf8c3f71),
        (21, 0xbefe040e),
        (22, 0x7c0200f0),
        (22, 0xbeeb0380),
        (25, 0x7c0200f0),
        (26, 0xbefe040c),
        (9, 0x7e100280),
    ] {
        let mut changed = words;
        changed[at] = bad;
        assert!(discard_snapshot_catalog(&changed).is_err(), "word {at}");
    }
}

#[test]
fn discard_execz_nested_gradients_restore_saved_coverage() {
    let mut words = [
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0x7e040280, 0x7e0602f0,
        0x7e0802f2, 0x7e0a0280, 0x7e0c02f0, 0x7e0e02f0, 0x7e1002f2, 0xbe8c047e, 0x7c2808ff,
        0x40000000, 0xbf880005, 0x7c2208f0, 0xbf880003, 0xf0880108, 0x00c40802, 0xbf8c3f70,
        0xbefe040c, 0x7c2210f0, 0xbf880003, 0xf800180f, 0x08080808, 0xbf810000, 0xf8001890, 0,
        0xbf810000,
    ];
    let rows = discard_snapshot_catalog(&words).expect("temporary gradient mask");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
    assert!(spv.contains(&0x0008_0058));
    for (at, bad) in [
        (16, 0xbe8c0480),
        (16, 0xbe8d0380),
        (18, 0xf0800108),
        (21, 0xbefe040e),
    ] {
        let old = words[at];
        words[at] = bad;
        assert!(discard_snapshot_catalog(&words).is_err(), "word {at}");
        words[at] = old;
    }
}

#[test]
fn discard_snapshot_binds_images_for_surviving_lanes() {
    let mut words = [
        0xf40c0400, 0xfa000000, 0xf4040200, 0xfa000020, 0xbf8cc07f, 0x7e040208, 0x7e0a0281,
        0x7e000209, 0x7c2200f0, 0xbf880007, 0xf0000d0a, 0x00040802, 5, 0xbf8c3f70, 0xf800180f,
        0x0a090908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = discard_snapshot_catalog(&words).expect("waited survivor image");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX]]);
    assert!(spv[5..].contains(&0x0007_005f));
    assert!(spv[5..].contains(&0x0001_00fc));
    for (k, bad) in [(9, 0xbf880004), (11, 0x00050802), (13, 0xbf8c3f71)] {
        let old = words[k];
        words[k] = bad;
        assert!(discard_snapshot_catalog(&words).is_err(), "word {k}");
        words[k] = old;
    }
}

#[test]
fn discard_snapshot_refuses_branch_dependent_read() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(0..0, [0xbf060080, 0xbf840003]);
    assert_eq!(
        discard_snapshot_catalog(&words).err().as_deref(),
        Some("pixel snapshot unavailable scalar image")
    );
}

#[test]
fn discard_snapshot_schedules_independent_vector_work_before_wait() {
    let mut words = DISCARD_SNAPSHOT;
    words[2..5].rotate_left(1);
    discard_snapshot_catalog(&words).expect("independent vector work while SGPRs are pending");
    for reg in [16, 19, 23] {
        words[2] = 0x7e000200 | reg;
        let error = discard_snapshot_catalog(&words).err().unwrap();
        assert!(error.contains("scalar wait"), "{error}");
    }
}

#[test]
fn discard_snapshot_distinguishes_partial_and_complete_scalar_waits() {
    let mut words = DISCARD_SNAPSHOT;
    words[2] = 0xbf8cc17f;
    assert!(
        discard_snapshot_catalog(&words)
            .err()
            .unwrap()
            .contains("unavailable scalar")
    );
}

#[test]
fn discard_snapshot_bounds_image_slots() {
    let mut words = DISCARD_SNAPSHOT.to_vec();
    words.splice(8..8, DISCARD_SNAPSHOT[5..8].repeat(3));
    let rows = discard_snapshot_catalog(&words).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX]; 4]);
    for binding in 3..=7 {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [33, binding])
        );
    }
    let mut text = String::new();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 7, .load_count = 4, .samples ="));
}

const WAVE_BRANCH: [u32; 37] = [
    0xbe8c047e, 0xbefe0a7e, 0x100400ff, 0x3e000000, 0x7e060280, 0x7e100280, 0x7e120280, 0x7c0700f9,
    0x86868a02, 0x7c0d00f9, 0x86860002, 0x87ea6a0a, 0xbf87000e, 0xf4000100, 0xfa000030, 0xbf8cc07f,
    0x7c1a08f9, 0x86860080, 0xbf860008, 0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f,
    0xf1800308, 0x00c40802, 0xbf8c3f70, 0xbefe040c, 0x7e0802f2, 0x7c220002, 0xbf880003, 0xf800180f,
    0x04030908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

fn branch_catalog(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 9, [0x100, 0x100, 3, 0xc0000, 0, 0])
}

#[test]
fn discard_wavebranch_copy() {
    let mut copied = WAVE_BRANCH.to_vec();
    copied.drain(7..9);
    copied.remove(9);
    copied[8] = 0x86868a02;
    copied.insert(9, 0xbeea040a);
    branch_catalog(&copied).expect("copied scalar ballot");
    let mut moved = copied.clone();
    moved[8] = 0x86868a6a;
    moved.insert(7, 0xbeea0302);
    branch_catalog(&moved).expect("frozen scalar moved through VCC_LO");
    moved[7] = 0xbeea0303;
    assert!(branch_catalog(&moved).is_err());
    copied.insert(9, 0xbe8b0380);
    assert!(branch_catalog(&copied).is_err());
}

fn loaded_ballot() -> Vec<u32> {
    let mut loaded = WAVE_BRANCH.to_vec();
    loaded[12] = 0xbf87000f;
    loaded[13] = 0xf4001a80;
    loaded[16] = 0x7c1b00f9;
    loaded[17] = 0x86868a6a;
    loaded.insert(18, 0xbeea040a);
    loaded
}

#[test]
fn discard_wavebranch_loaded_word() {
    let mut loaded = loaded_ballot();
    branch_catalog(&loaded).expect("waited VCC_LO ballot source, copied result");
    loaded[15] = 0xbf8cc17f;
    assert!(branch_catalog(&loaded).is_err());
    loaded[15] = 0xbf8cc07f;
    loaded[17] = 0x8686006a;
    assert!(branch_catalog(&loaded).is_err());
}

#[test]
fn discard_wavebranch_both_vcc_words() {
    let mut words = loaded_ballot();
    words[8] = 0x86868a6a;
    words.splice(7..7, [0xf4201a82, 0xfa000000, 0xbf8cc07f]);
    let build = |w: &[u32]| catalog_inputs(w, 9, [0x100, 0x100, 8, 0xc0000, 0, 0]);
    let rows = build(&words).expect("buffered and direct VCC_LO ballot sources");
    let mut c = String::new();
    rows.emit(&mut c).unwrap();
    assert!(c.contains("{ 5, 1, 0, 0, 0, 0, 0, 0, true }"));
    assert!(c.contains("{ 3, 33, 0, 0u, 0u }"));
    assert!(c.contains("{ 13, 34, 0, 0u, 0u }"));
    for at in [9, 18] {
        let mut near = words.clone();
        near[at] = 0xbf8cc17f;
        assert!(build(&near).is_err());
    }
}

#[test]
fn discard_wavebranch_eq_alias() {
    let mut eq = loaded_ballot();
    eq[7] = 0x7c0402f9;
    eq[8] = 0x86868a6a;
    eq[9] = 0x7c0402f9;
    eq[10] = 0x8686006a;
    eq.insert(7, 0xbeea0302);
    branch_catalog(&eq).expect("wave64 EQ reads VCC_LO before writing either mask half");
    assert!(catalog_inputs(&eq, 9, [0x100, 0x100, 3, 0xc0000, 0, 1 << 15]).is_err());
    for (k, bad) in [(11, 0x8696006a), (11, 0x8686006b), (7, 0xbeea0303)] {
        let mut near = eq.clone();
        near[k] = bad;
        assert!(branch_catalog(&near).is_err());
    }
    eq[10] = 0x7c04d4f9;
    eq[11] = 0x86860001;
    assert!(branch_catalog(&eq).is_err());
}

#[test]
fn discard_wavebranch_frozen_mask() {
    let words = WAVE_BRANCH;
    let rows = branch_catalog(&words).expect("frozen AND of two scalar ballots");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[1, 9]]);
    assert!(spv[5..].contains(&0x0005_0069));
    let mut c = String::new();
    let fields = rows.pixel_snapshots[key].emit(&mut c, 0).unwrap();
    assert!(fields.contains(".pixel_predicates = pixel_predicates0, .pixel_predicate_count = 2"));
    assert!(c.contains("{ 1, 1, 48, 0, 0, 4294967295, 0, 0, false }"));
    assert!(c.contains("{ 1, 8, 0, 0, 0, 4294967295, 0, 0, false, 4294967295, 1, 1 }"));
    assert!(c.contains("{ 13, 0, 33, 0u, 0u }"));
    let mut direct = words.to_vec();
    direct.drain(7..9);
    direct.remove(9);
    direct[9] = 0xbf86000e;
    branch_catalog(&direct).expect("opposite polarity direct scalar ballot");
    for (k, bad) in [
        (8, 0x86068a00),
        (8, 0x86968a02),
        (8, 0x86868a03),
        (10, 0x8686006a),
        (11, 0x87ea6a08),
        (12, 0xbf87000d),
        (15, 0xbf8cc17f),
        (17, 0x8686006a),
        (23, 0xbf8cc17f),
    ] {
        let mut near = words;
        near[k] = bad;
        assert!(branch_catalog(&near).is_err(), "word {k}");
    }
    let mut overwritten = words.to_vec();
    overwritten.insert(11, 0xbe820380);
    let versions = branch_catalog(&overwritten).expect("guard uses the value at the comparison");
    let mut emitted = String::new();
    versions
        .pixel_snapshots
        .values()
        .next()
        .unwrap()
        .emit(&mut emitted, 0)
        .unwrap();
    assert!(emitted.contains("{ 3, 3, 0, 0u, 0u }"));
    overwritten[11] = 0xbe8b0380;
    assert!(branch_catalog(&overwritten).is_err());
    let mut join = words.to_vec();
    join.splice(7..7, [0xbf068002, 0xbf840002]);
    assert!(branch_catalog(&join).is_err());
}

#[test]
fn discard_snapshot_vccz_uses_the_prior_value_when_lod_is_bypassed() {
    let words = [
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e,
        0x100400ff, 0x3e000000, 0x7e0602f0, 0x7e100280, 0x7e120280, 0x7e080202, 0x7c0808f0,
        0xbf860003, 0xf1800308, 0x00c40802, 0xbf8c3f70, 0xbefe040c, 0x7e0802f2, 0x7c2200ff,
        0x41840000, 0xbf880003, 0xf800180f, 0x04030908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let lower = |w: &[u32]| catalog_inputs(w, 9, [0x100, 0x100, 3, 0xc0000, 0, 0]);
    let rows = lower(&words).expect("uniform VCCZ LOD with a defined fallback");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
    assert!(spv[5..].contains(&0x0005_0069));
    let mut varying = words;
    varying[12] = 0x7e080300;
    varying[14] = 0xbf870003;
    let why = lower(&varying).err().unwrap();
    assert!(why.contains("unproved wave branch"), "{why}");
    for (k, bad, why) in [
        (10, 0x7e140280, "uninitialized VGPR export"),
        (12, 0x7e080300, "uniform VCC"),
        (14, 0xbf860002, "wait"),
    ] {
        let mut changed = words;
        changed[k] = bad;
        let error = lower(&changed).err().unwrap();
        assert!(error.contains(why), "{error}");
    }
}

#[test]
fn discard_snapshot_sdwa_lod_sub() {
    let words = [
        0xbe8c047e, 0xbefe0a7e, 0x100400ff, 0x3e000000, 0x7e060280, 0x7e1002f0, 0x7e1202f0,
        0x7c09e0f9, 0x86860002, 0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf860006,
        0xbf8cc07f, 0xf1800108, 0x00c40802, 0xbf8c3f70, 0x081010f9, 0x068626f0, 0xd5410008,
        0x03c1e508, 0xbf8cc07f, 0xbefe040c, 0x7e0802f2, 0x7c2200ff, 0x41840000, 0xbf880003,
        0xf800180f, 0x04030308, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let lower = |w: &[u32]| catalog_inputs(w, 9, [0x100, 0x100, 3, 0xc0000, 0, 0]);
    for separate in [false, true] {
        let mut w = words;
        if separate {
            w[18] = 0x081210f9;
            w[21] = 0x03c1e509;
        }
        let rows = lower(&w).expect("clamped SDWA LOD subtraction");
        if let Some(path) = std::env::var_os("RELIFT_LOD_SUB_DIR") {
            let mut source = String::new();
            rows.emit(&mut source).unwrap();
            rows.emit_indirect(&mut source).unwrap();
            let source = source.replace(", false },", ", false, 0, 0, 0 },");
            let file = if separate { "other.inc" } else { "same.inc" };
            relift_cache::write_if_changed(
                &std::path::Path::new(&path).join(file),
                source.as_bytes(),
            )
            .unwrap();
        }
        w[5 + usize::from(separate)] = 0xbf800000;
        let why = lower(&w).err().unwrap();
        assert!(why.contains("undefined LOD subtraction bypass"), "{why}");
    }
    for (index, bad) in [
        (15, 0xf1800208),
        (17, 0xbf800000),
        (18, 0x081012f9),
        (19, 0x068625f0),
        (19, 0x068526f0),
        (19, 0x048626f0),
        (19, 0x068606f0),
        (19, 0x068666f0),
        (19, 0x068e26f0),
        (19, 0x168626f0),
        (19, 0x06862602),
    ] {
        let mut w = words;
        w[index] = bad;
        let why = lower(&w).err().unwrap();
        assert!(why.contains("snapshot VCCZ bypass body"), "{why}");
    }
}

#[test]
fn discard_snapshot_scheduled_uniform_vcc() {
    let words = [
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e,
        0x100400ff, 0x3e000000, 0x7e060280, 0x7e080202, 0x7e100280, 0x7c0808f0, 0x7e120280,
        0xbf860003, 0xf1800308, 0x00c40802, 0xbf8c3f70, 0xbefe040c, 0x7e0802f2, 0x7c2200ff,
        0x41840000, 0xbf880003, 0xf800180f, 0x04030908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let lower = |w: &[u32]| catalog_inputs(w, 9, [0x100, 0x100, 3, 0xc0000, 0, 0]);
    let mut scheduled = words[5..14].to_vec();
    scheduled.extend_from_slice(&words[..4]);
    scheduled.extend([
        0xbf860005, 0xbf8cc07f, 0xf1800308, 0x00c40802, 0xbf8c3f70, 0x08100708, 0xbf8cc07f,
    ]);
    scheduled.extend_from_slice(&words[18..]);
    let rows = lower(&scheduled).expect("scheduled uniform VCCZ LOD");
    let mut stale = scheduled.clone();
    stale[19] = 0x7e080210;
    let why = lower(&stale).err().unwrap();
    assert!(
        why.contains("snapshot incomplete") || why.contains("scalar wait"),
        "{why}"
    );
    let mut buffer = scheduled.clone();
    buffer[9] = 0xf42c0400;
    buffer[11] = 0xf4280600;
    catalog_inputs(&buffer, 9, [0x100, 0x100, 4, 0xc0000, 0, 0])
        .expect("buffer descriptors scheduled across VCC");
    let guard = |words: &[u32]| {
        use relift_gpu_amdgpu::{Decode, Isa};
        let program = Isa::Ps5.decode_all(words).unwrap();
        relift_gpu_amdgpu::lower::pixel_discard_snapshot_guard(&program, true)
    };
    let mut interleaved = buffer.clone();
    interleaved.splice(8..8, [0xc8210001, 0xc8250101]);
    interleaved.insert(7, 0x8f038103);
    assert!(guard(&interleaved).unwrap().is_some());
    interleaved[7] = 0xc8110001;
    assert!(guard(&interleaved).is_err());
    let mut extended = scheduled.clone();
    extended.splice(7..8, [0xd404006a, 0x000004f0]);
    assert!(guard(&extended).unwrap().is_some());
    extended[7] = 0xd404000a;
    assert!(guard(&extended).is_err());
    for bad in [0xf42c1900, 0xf4281a00] {
        buffer[9] = bad;
        let why = lower(&buffer).err().unwrap();
        assert!(why.contains("uniform VCC"), "{why}");
    }
    let mut sdwa = scheduled.clone();
    sdwa.splice(7..8, [0x7c0804f9, 0x868600f0]);
    lower(&sdwa).expect("scheduled SDWA scalar VCCZ LOD");
    let mut scalar_first = sdwa.clone();
    scalar_first[7] = 0x7c09e0f9;
    scalar_first[8] = 0x86860002;
    let sdwa_rows = lower(&scalar_first).expect("SDWA SGPR greater than inline constant");
    let mut splat = sdwa.clone();
    splat[7] = 0x7c0808f9;
    splat[8] = 0x068600f0;
    lower(&splat).expect("SDWA splat VCCZ LOD");
    for bad in [
        0x068600f0,
        0x86060002,
        0x8686_8a02,
        0x8686006a,
        0x868500f0,
        0x848600f0,
        0x8e8600f0,
        0x868e00f0,
        0xa68600f0,
        0x869600f0,
    ] {
        let mut near = sdwa.clone();
        near[8] = bad;
        assert!(guard(&near).is_err(), "{bad:x}");
    }
    let mut generated = String::new();
    rows.emit(&mut generated).unwrap();
    rows.emit_indirect(&mut generated).unwrap();
    assert!(generated.contains(".inline_sampler = { 8u }, .query_lod = true"));
    if let Some(path) = std::env::var_os("RELIFT_UNIFORM_VCC_FIXTURE") {
        let generated = generated.replace(", false },", ", false, 0, 0, 0 },");
        let path = std::path::Path::new(&path);
        relift_cache::write_if_changed(path, generated.as_bytes()).unwrap();
        let mut sdwa_source = String::new();
        sdwa_rows.emit(&mut sdwa_source).unwrap();
        sdwa_rows.emit_indirect(&mut sdwa_source).unwrap();
        let source = sdwa_source.replace(", false },", ", false, 0, 0, 0 },");
        relift_cache::write_if_changed(&path.with_file_name("sdwa.inc"), source.as_bytes())
            .unwrap();
    }
    for (k, bad) in [
        (10, 0x7e080300),
        (11, 0x7e080300),
        (12, 0x7c080900),
        (13, 0x7c0800f0),
        (11, 0xbefe040c),
    ] {
        let mut changed = words;
        changed[k] = bad;
        let error = lower(&changed).err().unwrap();
        assert!(error.contains("uniform VCC"), "{error}");
    }
}

#[test]
fn discard_snapshot_waited_vcc_root() {
    let words = [
        0xf4041a80, 0xfa000030, 0xbf8cc07f, 0xf4000135, 0xfa000000, 0xf4080200, 0xfa000040,
        0xbf8cc07f, 0xf4201a84, 0x08000000, 0xbe86047e, 0xbefe0a7e, 0xbf8cc07f, 0x8f04806a,
        0x100400ff, 0x3e000000, 0x7e060280, 0x7e1002f0, 0x7e1202f0, 0x7c09e0f9, 0x86860004,
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf860006, 0xbf8cc07f, 0xf1800108,
        0x00c40802, 0xbf8c3f70, 0x081010f9, 0x068626f0, 0xd5410008, 0x03c1e508, 0xbf8cc07f,
        0xbefe0406, 0x7e0802f2, 0x7c2200ff, 0x41840000, 0xbf880003, 0xf800180f, 0x04030308,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let lower = |w: &[u32]| catalog_inputs(w, 9, [0x100, 0x100, 3, 0xc0000, 0, 0]);
    let rows = lower(&words).expect("waited VCC address pair");
    let reused = |w: &[u32]| catalog_inputs(w, 9, [0x100, 0x100, 8, 0xc0000, 0, 0]);
    reused(&words).expect("saved coverage replaces an entry pair");
    let mut bad_root = words;
    bad_root[21] = 0xf40c0403;
    let why = reused(&bad_root).err().unwrap();
    assert!(why.contains("unavailable scalar"), "{why}");
    let mut alias = words.to_vec();
    alias.splice(13..13, [0xf40001c0, 0xfa000000, 0xbf8cc07f]);
    let why = reused(&alias).err().unwrap();
    assert!(why.contains("snapshot scalar destination"), "{why}");
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[8, 16]]);
    let mut source = String::new();
    rows.emit(&mut source).unwrap();
    rows.emit_indirect(&mut source).unwrap();
    assert!(source.contains("{ 33, 1, 0, 0, 0, 0, 0, 0, false }"));
    assert!(source.contains("{ 36, 1, 0, 35, 0, 0, 0, 0, true }"));
    if let Some(path) = std::env::var_os("RELIFT_LOD_ROOT_DIR") {
        let source = source
            .replace(", false },", ", false, 0, 0, 0 },")
            .replace(", true },", ", true, 0, 0, 0 },");
        relift_cache::write_if_changed(
            &std::path::Path::new(&path).join("root.inc"),
            source.as_bytes(),
        )
        .unwrap();
    }
    for bad in [0xbf8cc17f, 0xbf800000] {
        let mut changed = words;
        changed[2] = bad;
        let why = lower(&changed).err().unwrap();
        assert!(why.contains("unavailable scalar"), "{why}");
    }
    for bad in [0x7e08026a, 0x7e08026b, 0xbf800000] {
        let mut changed = words.to_vec();
        changed.insert(2, bad);
        let why = lower(&changed).err().unwrap();
        assert!(why.contains("snapshot scalar destination"), "{why}");
    }
    for bad in [0x7e08026a, 0x7c0800f0, 0xbeea047e] {
        let mut changed = words.to_vec();
        changed.insert(12, bad);
        let why = lower(&changed).err().unwrap();
        assert!(
            why.contains("scalar wait") || why.contains("pending overwrite"),
            "{why}"
        );
    }
    let mut reload = words.to_vec();
    reload.splice(13..13, [words[8], words[9], words[12]]);
    lower(&reload).expect("waited VCC reload");
    reload[12] = 0xbf8cc17f;
    let why = lower(&reload).err().unwrap();
    assert!(why.contains("pending overwrite"), "{why}");
    let mut mask = words.to_vec();
    mask.insert(17, 0x02080702);
    mask.insert(8, 0x7c0800f0);
    let why = lower(&mask).err().unwrap();
    assert!(
        why.contains("conditional scalar or coverage dependencies"),
        "{why}"
    );
    let mut stale = words.to_vec();
    stale.insert(3, 0x7c0800f0);
    let why = lower(&stale).err().unwrap();
    assert!(why.contains("unavailable scalar"), "{why}");
}

#[test]
fn discard_lod_snapshot_uses_waited_image_and_sampler() {
    let mut words = [
        0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e,
        0x100400ff, 0x3e000000, 0x7e0602f0, 0xbefe040c, 0x7e0802f2, 0xf1800308, 0x00c40802,
        0xbf8c3f70, 0x7c2200ff, 0x41840000, 0xbf880003, 0xf800180f, 0x04030908, 0xbf810000,
        0xf8001890, 0, 0xbf810000,
    ];
    let launch = [0x100, 0x100, 2, 0xc0000, 0, 0];
    let rows = catalog_inputs(&words, 9, launch).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
    let mut emitted = String::new();
    rows.emit_indirect(&mut emitted).unwrap();
    assert!(emitted.contains(".inline_sampler = { 8u }, .query_lod = true"));
    assert!(spv[5..].contains(&0x0005_0069));
    assert!(spv[5..].contains(&0x0001_00fc));
    words[13] ^= 1 << 21;
    let error = catalog_inputs(&words, 9, launch).err().unwrap();
    assert!(error.contains("unavailable scalar sampler"), "{error}");
}

#[test]
fn exact_discard_catalogs_direct_lod_query_with_position() {
    let mut words = [
        0xbe8c047e, 0xbefe0a7e, 0x100400ff, 0x3e000000, 0x7e0602f0, 0xbefe040c, 0x7e0802f2,
        0x7c2200ff, 0x41840000, 0xbf880006, 0xf1800308, 0x00400802, 0xbf8c3f70, 0xf800180f,
        0x04030908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let launch = [0x100, 0x100, 12, 0xc0000, 0, 0];
    let rows = catalog_inputs(&words, 9, launch).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 16384 | 2 | 16);
    assert!(spv[5..].contains(&0x0005_0069));
    words[11] |= 1 << 21;
    let err = catalog_inputs(&words, 9, launch).err().unwrap();
    assert!(err.contains("IMAGE_GET_LOD direct descriptor"), "{err}");
}

#[test]
fn two_live_parameters_require_two_inputs() {
    let flat = [
        0xbefc0304, 0xc80a0002, 0xc80e0702, 0xf8001803, 0x0302, 0xbf810000,
    ];
    let center = [
        0xbefc0304, 0xc8080000, 0xc8090001, 0xc80c0700, 0xc80d0701, 0xf8001803, 0x0302, 0xbf810000,
    ];
    for (words, mode) in [(&flat[..], 64), (&center[..], 256)] {
        for wave in [0u32, 0x8000] {
            let build = |n: u32| catalog_inputs(words, 2, [2, 2, 4, 0xc0000, 0, wave | n]);
            let c = build(2).unwrap();
            let (key, (_, spv)) = c.entries.first_key_value().unwrap();
            assert_eq!(key.requirements, mode | 0x20000);
            for location in 0..=1 {
                assert!(
                    spv.windows(4)
                        .any(|w| w[0] == 0x40047 && w[2..] == [30, location])
                );
            }
            assert!(build(1).is_err());
            if mode == 64 {
                assert!(build(3).is_err());
            } else {
                let three = build(3).unwrap();
                let key = three.entries.first_key_value().unwrap().0;
                assert_eq!(key.requirements, mode | 0x20000 | (3 << 19));
            }
        }
    }
}

#[test]
fn center_preserves_declared_count_independently_of_live_attributes() {
    for wave in [0, 0x8000] {
        for attr in [0, 2, 3] {
            let words = [
                0xbefc0304,
                0xc8080000,
                0xc8090001,
                0xc80c0300 | (attr << 10),
                0xc80d0301 | (attr << 10),
                0xf8001803,
                0x0302,
                0xbf810000,
            ];
            let build = |n, addr| catalog_inputs(&words, 2, [addr, addr, 4, 0xc0000, 0, wave | n]);
            let catalog = build(4, 2).unwrap();
            let (key, (_, shader)) = catalog.entries.first_key_value().unwrap();
            assert_eq!((key.requirements >> 19) & 31, 4);
            for addr in [0x302, 0x1002, 0x8002] {
                let extra = build(4, addr).unwrap();
                let (extra_key, (_, extra_shader)) = extra.entries.first_key_value().unwrap();
                assert_eq!(extra_key.inputs, addr);
                assert_eq!(extra_shader, shader);
            }
            assert!(build(4, 0x10002).is_err());
            assert!(build(4, 3).is_err());
            assert!(
                shader
                    .windows(4)
                    .any(|i| i[0] == 0x40047 && i[2..] == [30, attr])
            );
            assert!(build(attr, 2).is_err());
            assert!(build(4 | 0x40, 2).is_err());
            for other in [1, 4, 16, 32, 64] {
                assert!(build(4, other).is_err());
            }
        }
    }
}

#[test]
fn scalar_false_ballots_reach_pixel_exports() {
    for op in [0u32, 0x80, 0xa0, 0xc0, 0xe0] {
        for (mut words, d) in [
            (vec![0x7c000f02 | op << 17], 106),
            (vec![0xd400000a | op << 16, 0x902], 10),
        ] {
            words.extend([
                0x7e080200 | d,
                0x7e0a0201 + d,
                0xf8001803,
                0x504,
                0xbf810000,
            ]);
            let c = catalog(&words, 2, 2, 2, 4).unwrap();
            assert_eq!(c.entries.first_key_value().unwrap().0.requirements, 4);
            words[0] |= if d == 106 { 1 << 17 } else { 1 << 16 };
            assert!(catalog(&words, 2, 2, 2, 4).is_err());
        }
    }
}

#[test]
fn scalar_false_cmpx_requires_restored_exec() {
    for op in [0x10u32, 0x90, 0xb0, 0xd0, 0xf0] {
        for cmp in [
            vec![0x7c000f02 | op << 17],
            vec![0xd400000a | op << 16, 0x902],
        ] {
            let mut words = vec![0xbe88047e];
            words.extend(cmp);
            let capture = words.len();
            words.extend([
                0xbe8a047e, 0xbefe0408, 0x7e08020a, 0x7e0a020b, 0xf8001803, 0x504, 0xbf810000,
            ]);
            let c = catalog(&words, 2, 2, 2, 4).unwrap();
            assert_eq!(c.entries.first_key_value().unwrap().0.requirements, 4);
            words[capture + 1] = 0xbefe040a;
            assert!(catalog(&words, 2, 2, 2, 4).is_err());
            words[capture + 1] = 0xbefe0408;
            words[capture] = 0xbe88047e;
            assert!(catalog(&words, 2, 2, 2, 4).is_err());
        }
    }
}

#[test]
fn projected_pixel_keeps_only_local_predicates() {
    let words = [
        0xbefc0304, 0xc8080000, 0xc8090001, 0x7e0602f2, 0x7d840480, 0x02080702, 0xf800180f,
        0x04040404, 0xbf810000,
    ];
    let c = catalog(&words, 9, 2, 2, 4).unwrap();
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 32768 | 256);
    assert_eq!(spv[0], 0x07230203);
    for (k, bad) in [
        (2, 0xc8090101),
        (4, 0x7d840a80),
        (4, 0x7da40480),
        (4, 0x7e08027e),
        (4, 0xbf800000),
        (5, 0x0208076a),
        (6, 0xf800080f),
        (7, 0x05050505),
    ] {
        let mut p = words;
        p[k] = bad;
        assert!(compile(&p).is_err(), "{bad:x}");
    }
}

#[test]
fn pixel_fallback_reports_unproven_branch_masks() {
    assert_eq!(
        compile(&[0xbf880001, 0x7e000201, 0xf800180f, 0, 0xbf810000]).unwrap_err(),
        "pixel branch observes EXEC or VCC"
    );
}
fn refusal(words: &[u32], users: u32) -> String {
    use relift_gpu_amdgpu::{Decode, Isa};
    let mut program = Vec::new();
    let mut rest = words;
    while !rest.is_empty() {
        let i = Isa::Ps5.decode(rest).unwrap();
        rest = &rest[i.words()..];
        program.push(i);
    }
    super::pixel::fallback(&program, users, 9, 2, 0xc0000, "unproven".into()).unwrap_err()
}

#[test]
fn pixel_fallback_checks_all_forward_edges_and_termination() {
    let mut program = [
        0xbf070080, 0xbf840000, 0x7e000201, 0xf800180f, 0, 0xbf810000,
    ];
    assert_eq!(
        refusal(&program, 33),
        "pixel branch requires at most 32 users, center or position inputs and mode c0"
    );
    assert_eq!(refusal(&program[..5], 4), "pixel fallthrough past end");
    for (index, word, reason) in [
        (1, 0xbf84ffff, "pixel backward branch"),
        (1, 0xbf840002, "pixel branch target"),
        (1, 0xbf840003, "pixel export missing on one path"),
        (5, 0xbf800000, "pixel instruction after DONE"),
        (3, 0xf800100f, "pixel requires MRT0 ABGR32 DONE VM"),
        (3, 0xf800080f, "pixel requires MRT0 ABGR32 DONE VM"),
        (3, 0xf800181f, "pixel requires MRT0 ABGR32 DONE VM"),
        (3, 0xf8001803, "pixel requires MRT0 ABGR32 DONE VM"),
        (3, 0xf8001c0f, "pixel requires MRT0 ABGR32 DONE VM"),
    ] {
        let old = std::mem::replace(&mut program[index], word);
        assert_eq!(refusal(&program, 4), reason);
        program[index] = old;
    }
}

#[test]
fn pixel_loop_partition_by_position() {
    let mut words = [
        0xbe8e047e, 0x7e140502, 0x7d84040a, 0xbe8c246a, 0x0608060a, 0x8afe7e0c, 0xbf89fffa,
        0xbefe040e, 0xf800180f, 0x04040404, 0xbf810000,
    ];
    let flags = |w: &[u32]| catalog(w, 9, 0x302, 0x302, 4).map(|c| c.entries.len());
    assert_eq!(flags(&words), Ok(1));
    let mut sampled = words.to_vec();
    sampled.splice(8..8, [0xf0800108, 0x00400402, 0xbf8c3f70]);
    assert_eq!(
        flags(&sampled).unwrap_err(),
        "pixel first lane loop derivative control unproved"
    );
    sampled[3] = 0xbe8c2408;
    assert_eq!(
        flags(&sampled).unwrap_err(),
        "pixel first lane loop progress unproved"
    );
    words[4] = 0x0604060a;
    assert!(flags(&words).unwrap_err().contains("first lane"));
}

#[test]
fn pixel_loop_structured_mrt_masks() {
    for (fmt, exp, reg, mask) in [(0x14, 0xf8000811, 2, 0x1f), (0x44, 0xf8000c13, 5, 0x3f)] {
        let mut words = [
            0xbe86_0385,
            0x0604_04f2,
            0x8086_8106,
            0xbf07_8206,
            0xbf85_fffc,
            0x5e08_0702,
            0x5e0a_0503,
            0xf800_140f,
            0xffff_0504,
            exp,
            reg,
            0xbf81_0000,
        ];
        let lower = |p: &[u32]| catalog(p, fmt, 0x302, 0x302, 4);
        let rows = lower(&words).expect("structured loop MRT pair");
        let (key, _) = rows.entries.first_key_value().unwrap();
        assert_eq!(key.requirements, 1 | 512);
        assert_eq!(rows.shader_masks.get(&key.code), Some(&mask));
        for flip in [1, 16, 1024, 2048, 4096] {
            words[9] = exp ^ flip;
            assert!(lower(&words).is_err());
        }
        words[9] = exp;
        words[10] = 12;
        assert!(lower(&words).is_err());
        words[10] = reg;
        let mut bypass = words.to_vec();
        bypass.insert(7, 0xbf85_0002);
        assert!(lower(&bypass).is_err());
    }
}

#[test]
fn pixel_loop_structured_packed_position() {
    let mut words = [
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0x5e08_0702,
        0x5e0a_0503,
        0xf800_1c0f,
        0xffff_0504,
        0xbf81_0000,
    ];
    let flags = |p: &[u32]| {
        catalog(p, 4, 0x302, 0x302, 4).map(|c| c.entries.first_key_value().unwrap().0.requirements)
    };
    assert_eq!(flags(&words), Ok(1));
    words[8] = 0xffff_0304;
    assert!(flags(&words).is_err());
}

#[test]
fn pixel_loop_structured_nonzero_limit() {
    let mut words = [
        0xbe86_0385,
        0x7e00_0206,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0xf800_180f,
        0,
        0xbf81_0000,
    ];
    assert_eq!(compile(&words), Ok(1));
    words[3] = 0xbf07_8606;
    assert!(compile(&words).is_err());
}

#[test]
fn pixel_loop_structured_center_and_position() {
    let mut words = [
        0xbefc_0304,
        0xc808_0200,
        0xc809_0201,
        0xbe86_0385,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffc,
        0xf800_180f,
        0x0202_0202,
        0xbf81_0000,
    ];
    let flags = |p: &[u32], addr| {
        catalog(p, 9, addr, addr, 4).map(|c| c.entries.first_key_value().unwrap().0.requirements)
    };
    assert_eq!(flags(&words, 2), Ok(256 | 128));
    assert_eq!(flags(&words[3..], 0x302), Ok(1));
    assert!(flags(&words[3..], 2).is_err());
    words[2] = 0xc809_0301;
    assert!(flags(&words, 2).is_err());
    words[2] = 0xc809_0201;
    words[0] = 0xbf80_0000;
    assert!(flags(&words, 2).is_err());
    let mut sampled = words.to_vec();
    sampled.splice(4..5, [0xf080_0108, 0x0040_0402]);
    sampled[8] = 0xbf85_fffb;
    assert!(flags(&sampled, 2).unwrap_err().contains("derivative"));
}

#[test]
fn pixel_loop_carries_a_uniform_counter() {
    let mut words = [
        0xbe86_0383,
        0x7e00_0206,
        0x8086_8106,
        0xbf07_8006,
        0xbf85_fffc,
        0xf800_180f,
        0,
        0xbf81_0000,
    ];
    assert_eq!(compile(&words), Ok(1));
    words[5] = 0xf800_1890;
    assert_eq!(compile(&words), Err("pixel loop with discard".into()));
}

#[test]
fn pixel_loop_breaks_to_the_export() {
    let words = [
        0xbe86_0383,
        0x7e00_0206,
        0xbf06_8106,
        0xbf85_0002,
        0x8086_8106,
        0xbf82_fffb,
        0xf800_180f,
        0,
        0xbf81_0000,
    ];
    assert_eq!(compile(&words), Ok(1));
}

#[test]
fn pixel_loop_reinitializes_the_inner_counter() {
    let words = [
        0xbe86_0382,
        0xbe87_0383,
        0x7e00_0207,
        0x8087_8107,
        0xbf07_8007,
        0xbf85_fffc,
        0x8086_8106,
        0xbf07_8006,
        0xbf85_fff8,
        0xf800_180f,
        0,
        0xbf81_0000,
    ];
    assert_eq!(compile(&words), Ok(1));
}

#[test]
fn pixel_loop_retires_lanes_before_restoring_exec() {
    let words = [
        0xbefc_0304,
        0xc808_0000,
        0xc809_0001,
        0x2004_0480,
        0xbe88_047e,
        0x0604_04f0,
        0x7c28_04f4,
        0xbf89_fffd,
        0xbefe_0408,
        0xf800_180f,
        0x0202_0202,
        0xbf81_0000,
    ];
    assert_eq!(compile(&words), Ok(1));
    let mut stuck = words;
    stuck[5] = 0x0604_0480;
    assert!(compile(&stuck).is_err());
    let mut unbounded = words;
    unbounded[3] = 0x0604_0480;
    assert!(compile(&unbounded).is_err());
}

#[test]
fn pixel_loop_uses_only_live_center_inputs() {
    let words = [
        0xbefc_0304,
        0xc808_0000,
        0xc809_0001,
        0xbe86_0383,
        0x8086_8106,
        0xbf07_8006,
        0xbf85_fffd,
        0xf800_180f,
        0x0202_0202,
        0xbf81_0000,
    ];
    let fields = [0x302, 0x302, 4, 0xc0000, 0, 3];
    assert_eq!(
        catalog_inputs(&words, 9, fields).map(|c| c.entries.len()),
        Ok(1)
    );
}

#[test]
fn pixel_loop_samples_in_uniform_control_flow() {
    let words = [
        0xbefc_030c,
        0xc808_0000,
        0xc80c_0100,
        0xc809_0001,
        0xc80d_0101,
        0xbe8e_0383,
        0xf080_0108,
        0x0040_0402,
        0xbf8c_3f70,
        0x808e_810e,
        0xbf07_800e,
        0xbf85_fffa,
        0x5e0a_0904,
        0xf800_1c0f,
        0x0000_0505,
        0xbf81_0000,
    ];
    assert_eq!(catalog(&words, 4, 2, 2, 12).map(|c| c.entries.len()), Ok(1));
}

const DIAMOND: [u32; 8] = [
    0xbf070080, 0xbf840002, 0x7e000201, 0xbf820001, 0x7e000202, 0xf800180f, 0, 0xbf810000,
];

#[test]
fn branch_exports_require_each_enabled_source_on_every_edge() {
    for (fmt, exp, extra) in [
        (1, 0xf8001801, 0),
        (2, 0xf8001803, 0),
        (3, 0xf8001809, 0),
        (3, 0xf8001803, 32),
        (5, 0xf8001c0f, 0),
        (7, 0xf8001c0f, 0),
        (8, 0xf8001c0f, 0),
    ] {
        let mut words = DIAMOND;
        words[5] = exp;
        let rows = catalog(&words, fmt, 2, 2, 4).unwrap();
        assert_eq!(
            rows.entries.first_key_value().unwrap().0.requirements,
            4 | extra
        );
        words[4] = 0x7e020202;
        assert_eq!(
            catalog(&words, fmt, 2, 2, 4).err().as_deref(),
            Some("EXP reads an undefined VGPR")
        );
        words[4] = DIAMOND[4];
        words[5] ^= 1024;
        assert!(catalog(&words, fmt, 2, 2, 4).is_err());
    }
}

#[test]
fn branch_exports_require_a_complete_mixed_tail() {
    let mut words = DIAMOND[..5].to_vec();
    words.extend([
        0x7e020203, 0xf800140f, 0x0101, 0xf8000413, 1, 0xf8000821, 0, 0xbf810000,
    ]);
    let rows = catalog(&words, 0x144, 2, 2, 4).unwrap();
    assert_eq!(
        rows.entries.first_key_value().unwrap().0.requirements,
        4 | 512
    );
    assert_eq!(rows.shader_masks.values().next(), Some(&0x13f));
    for (index, value, reason) in [
        (4, 0x7e020202, "EXP reads an undefined VGPR"),
        (3, 0xbf820004, "MRT export count"),
        (
            8,
            0xf8001413,
            "expected consecutive MRT exports with VM first and DONE last",
        ),
        (7, 0x0201, "EXP reads an undefined VGPR"),
        (10, 0xf8000823, "EXP channel mask"),
    ] {
        let old = std::mem::replace(&mut words[index], value);
        assert_eq!(
            catalog(&words, 0x144, 2, 2, 4).err().as_deref(),
            Some(reason)
        );
        words[index] = old;
    }
}

#[test]
fn branch_exports_ignore_only_dead_launch_inputs() {
    let mut words = DIAMOND[..5].to_vec();
    words.extend([0xf800140f, 0, 0xf8000c1f, 0, 0xbf810000]);
    for inputs in [0, 2, 0x302, 0x702, 0xf02] {
        let rows =
            catalog_inputs(&words, 0x44, [inputs, inputs, 10, 0x2c0000, 1 << 24, 0]).unwrap();
        let key = rows.entries.first_key_value().unwrap().0;
        assert_eq!((key.inputs, key.requirements), (inputs, 4 | 512));
    }
    for inputs in [1, 0x10002] {
        assert!(catalog(&words, 0x44, inputs, inputs, 4).is_err());
    }
    words[4] = 0x7e000306;
    assert_eq!(
        catalog(&words, 0x44, 0xf02, 0xf02, 4).err().as_deref(),
        Some("pixel undefined VGPR on incoming edge")
    );
}

#[test]
fn branch_exports_reject_interpolated_mrt_and_ar_remaps() {
    let mut words = vec![0xbefc0304, 0xc8080000, 0xc8090001, DIAMOND[0], 0xbf840000];
    for (fmt, tail) in [
        (
            0x44,
            &[0xf800140f, 0x0202, 0xf8000c1f, 0x0202, 0xbf810000][..],
        ),
        (3, &[0xf8001803, 0x0202, 0xbf810000]),
    ] {
        words.truncate(5);
        words.extend_from_slice(tail);
        assert_eq!(
            catalog(&words, fmt, 2, 2, 4).err().as_deref(),
            Some("pixel branch MRT or AR remap requires no live inputs")
        );
    }
}

const POSITION_KILL: &[u32] = &[
    0xf4080300, 0xfa000000, 0xbf8cc07f, 0x7e080f02, 0x3608080c, 0x7d840880, 0x8aea6a7e, 0xbf84000c,
    0xbefe046a, 0x7e0002ff, 0x38003c00, 0x7e0202ff, 0x3c003400, 0x7e0402ff, 0x3e800000, 0xf800140f,
    0x0100, 0xf8000811, 2, 0xbf810000, 0xbefe0480, 0xf8001800, 0, 0xbf810000,
];

#[test]
fn position_kill_projects_waited_mask_to_both_targets() {
    for inputs in [0x302, 0xf02] {
        let fields = [inputs, inputs, 2, 0x2c0000, 1 << 24, 0];
        let rows = catalog_inputs(POSITION_KILL, 0x14, fields).unwrap();
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(key.requirements, 1 | 512 | 8192 | 16384);
        assert_eq!(rows.pixel_snapshots[key].word_count(), 4);
        assert!(spv.contains(&0x100fc));
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        assert!(text.contains(".shader_mask = 31u"));
    }
}

#[test]
fn position_kill_keeps_vcc_data_out_of_the_mask_prefix() {
    let fields = [0x302, 0x302, 2, 0x2c0000, 1 << 24, 0];
    catalog_inputs(POSITION_KILL, 0x14, fields).unwrap();
    for prefix in [
        [0xf4041a80, 0xfa000030, 0xbf8cc07f],
        [0xf4201a86, 0x08000000, 0xbf8cc07f],
    ] {
        let mut words = POSITION_KILL.to_vec();
        words.splice(3..3, prefix);
        assert!(catalog_inputs(&words, 0x14, fields).is_err(), "{prefix:x?}");
    }
}

#[test]
fn position_kill_requires_exact_live_mask_and_null_exit() {
    for (at, word) in [
        (2, 0xbf8c017f),
        (3, 0x7e080f00),
        (4, 0x36080810),
        (6, 0x8aea7e6a),
        (7, 0xbf84000d),
        (8, 0xbefe0480),
        (20, 0xbefe0481),
        (21, 0xf8001801),
    ] {
        let mut words = POSITION_KILL.to_vec();
        words[at] = word;
        assert!(catalog(&words, 0x14, 0x302, 0x302, 2).is_err(), "{at}");
    }
    let mut unproved = POSITION_KILL.to_vec();
    unproved[5] = 0xbf800000;
    assert!(catalog(&unproved, 0x14, 0x302, 0x302, 2).is_err());
    let mut hidden = POSITION_KILL.to_vec();
    hidden[9] = 0x7c2208f0;
    assert!(catalog(&hidden, 0x14, 0x302, 0x302, 2).is_err());
    let mut nan = POSITION_KILL.to_vec();
    nan.splice(4..4, [0x7e0a02ff, 0x7fc00000, 0xd51f8005, 0x00020b05]);
    for mode in [0xc0000, 0x2c0000] {
        let fields = [0x302, 0x302, 2, mode, 0, 0];
        assert!(catalog_inputs(&nan, 0x14, fields).is_err());
        let rows = catalog_inputs(POSITION_KILL, 0x14, fields).unwrap();
        assert_eq!(rows.entries.first_key_value().unwrap().0.mode, mode);
    }
    let wave32 = [0x302, 0x302, 2, 0xc0000, 0, 0x8000];
    assert!(catalog_inputs(POSITION_KILL, 0x14, wave32).is_err());
}

fn branch_mask_guarded_buffer() -> Vec<u32> {
    let mut words = guarded_branch_load_words();
    words[2] = 0xbf840007;
    words.splice(6..7, [0xf4280406, 0xfa000000, 0xbf8cc07f, 0x7e080210]);
    words
}

#[test]
fn branch_mask_guards_descriptor_and_buffer_together() {
    let mut words = branch_mask_guarded_buffer();
    let rows = catalog(&words, 0x144, 0x302, 0x302, 10).unwrap();
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    assert!(data.contains("{ 1, 4, 0, 0, 0, 3, 0, 0, false }"));
    assert!(data.contains("{ 33, 4, 0, 0, 0, 3, 0, 0, true }"));
    words[2] = 0xbf840003;
    assert!(catalog(&words, 0x144, 0x302, 0x302, 10).is_err());
}

fn branch_mask_words(mask: u32) -> Vec<u32> {
    let mut words = vec![
        0xf4080300, 0xfa000000, 0xbf8cc07f, 0xf4280406, 0xfa000000, 0xbf8cc07f, mask,
    ];
    words.extend_from_slice(&branch_position_words(false)[1..]);
    words
}

#[test]
fn branch_mask_drives_position_selection() {
    let words = branch_mask_words(0x8a941210);
    let rows = catalog(&words, 0x144, 0x302, 0x302, 10).unwrap();
    let key = rows.entries.first_key_value().unwrap().0;
    assert_eq!(rows.pixel_snapshots[key].word_count(), 8);
}

#[test]
fn branch_mask_requires_waited_uniform_pairs() {
    let check = |words: &[u32]| catalog(words, 0x144, 0x302, 0x302, 10).err();
    for mask in [0x8afe1210, 0x8a94126a, 0x8a947e10, 0x8a941610, 0x8a941110] {
        assert!(check(&branch_mask_words(mask)).is_some());
    }
    let mut words = branch_mask_words(0x8a941210);
    words.swap(5, 6);
    assert!(check(&words).is_some());
}

fn branch_load_words(load: u32) -> Vec<u32> {
    let mut words = vec![load, 0xfa000000, 0xbf8cc07f];
    words.extend(branch_position_words(false));
    words[3] = 0xbf07800c;
    words
}

#[test]
fn branch_load_drives_position_selection() {
    for (load, count) in [(0xf4080300, 4), (0xf40c0300, 8)] {
        let words = branch_load_words(load);
        let rows = catalog(&words, 0x144, 0x302, 0x302, 10).unwrap();
        let (key, (_, shader)) = rows.entries.first_key_value().unwrap();
        assert_eq!(rows.pixel_snapshots[key].word_count(), count);
        assert!(
            shader
                .windows(4)
                .any(|i| i[0] == 0x40047 && i[2..] == [33, 7])
        );
    }
}

#[test]
fn branch_load_requires_waited_operands_and_a_known_pointer() {
    let check = |words: &[u32]| catalog(words, 0x144, 0x302, 0x302, 10).err();
    let mut words = branch_load_words(0xf4080300);
    words.swap(2, 3);
    assert_eq!(
        check(&words).as_deref(),
        Some("pixel varying SCC condition")
    );
    words.swap(2, 3);
    words[2] = 0xbf8c017f;
    assert_eq!(check(&words).as_deref(), Some("pixel snapshot incomplete"));
    words[2] = 0xbf8cc07f;
    words[0] |= 5;
    assert!(check(&words).unwrap().contains("S_LOAD_DWORDX4 root"));
    words[0] = 0xf4080340;
    assert_eq!(
        check(&words).as_deref(),
        Some("pixel snapshot load controls")
    );
    words[0] = 0xf4081a00;
    assert_eq!(
        check(&words).as_deref(),
        Some("pixel branch load destination")
    );
}

#[test]
fn branch_load_does_not_speculate_an_arm() {
    let mut words = branch_position_words(false).to_vec();
    words[1] = 0xbf840005;
    words.splice(2..2, [0xf4080300, 0xfa000000, 0xbf8cc07f]);
    assert_eq!(
        catalog(&words, 0x144, 0x302, 0x302, 10).err().as_deref(),
        Some("pixel branch-dependent scalar load")
    );
}

fn guarded_branch_load_words() -> Vec<u32> {
    let mut words = vec![
        0x7e080f02, 0xbf078002, 0xbf840004, 0xf4080300, 0xfa000000, 0xbf8cc07f, 0x7e08020c,
    ];
    words.extend_from_slice(&branch_position_words(false)[5..]);
    words
}

#[test]
fn branch_load_uses_the_original_user_guard() {
    let mut words = guarded_branch_load_words();
    let rows = catalog(&words, 0x144, 0x302, 0x302, 10).unwrap();
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    assert!(data.contains("{ 1, 4, 0, 0, 0, 3, 0, 0, false }"));
    words[7] = 0x7e080a0c;
    assert_eq!(
        catalog(&words, 0x144, 0x302, 0x302, 10).err().as_deref(),
        Some("pixel move reads unknown scalar")
    );
}

fn branch_position_words(taken: bool) -> [u32; 17] {
    let cmp = if taken { 0xbf078080 } else { 0xbf078180 };
    [
        cmp, 0xbf840002, 0x7e080f02, 0xbf820001, 0x7e081103, 0x7e080b04, 0x7e0002ff, 0x38003c00,
        0x7e0202ff, 0x3c003400, 0xf800140f, 0x0100, 0xf8000413, 1, 0xf8000821, 4, 0xbf810000,
    ]
}

#[test]
fn branch_position_reads_enabled_xy_on_both_edges() {
    for taken in [true, false] {
        let words = branch_position_words(taken);
        for mask in [0x302, 0x702, 0xb02, 0xf02] {
            let rows =
                catalog_inputs(&words, 0x144, [mask, mask, 10, 0x2c0000, 1 << 24, 0]).unwrap();
            let key = rows.entries.first_key_value().unwrap().0;
            assert_eq!((key.inputs, key.requirements), (mask, 513));
        }
    }
}

#[test]
fn branch_position_rejects_missing_or_unproven_sources() {
    let mut words = branch_position_words(false);
    for (ena, addr) in [(2, 2), (0x102, 0x102), (0x302, 0x702), (0x300, 0x300)] {
        assert!(catalog(&words, 0x144, ena, addr, 10).is_err());
    }
    assert!(catalog_bary(&words, 0x144, 0x302, 0x302, 10, 0xc0000, 1).is_err());
    for index in [2, 4] {
        let saved = std::mem::replace(&mut words[index], 0xbf800000);
        assert_eq!(
            catalog(&words, 0x144, 0xf02, 0xf02, 10).err().as_deref(),
            Some("pixel undefined VGPR on incoming edge")
        );
        words[index] = saved;
    }
}

#[test]
fn branch_position_joins_an_overwrite_with_the_launch_value() {
    let mut words = branch_position_words(false);
    words[2] = 0x7e040303;
    words[4] = 0xbf800000;
    words[5] = 0x7e080f02;
    let rows = catalog(&words, 0x144, 0x302, 0x302, 10).unwrap();
    assert_eq!(rows.entries.first_key_value().unwrap().0.requirements, 513);
    words[5] = 0x7e080f04;
    assert_eq!(
        catalog(&words, 0x144, 0xf02, 0xf02, 10).err().as_deref(),
        Some("pixel undefined VGPR on incoming edge")
    );
}

fn branch_conversion_words(taken: bool) -> [u32; 19] {
    let cmp = if taken { 0xbf078080 } else { 0xbf078180 };
    [
        cmp, 0xbf840003, 0x7e040eff, 0x7f800000, 0xbf820002, 0x7e0410ff, 0xc0700000, 0x7e040b02,
        0x7e0002ff, 0x38003c00, 0x7e0202ff, 0x3c003400, 0xf800140f, 0x0100, 0xf8000413, 1,
        0xf8000821, 2, 0xbf810000,
    ]
}

fn branch_conversion_catalog(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 0x144, [2, 2, 10, 0x2c0000, 1 << 24, 0])
}

#[test]
fn branch_conversions_join_signed_and_unsigned_paths() {
    for taken in [true, false] {
        let words = branch_conversion_words(taken);
        let rows = branch_conversion_catalog(&words).unwrap();
        assert_eq!(rows.entries.first_key_value().unwrap().0.requirements, 516);
    }
}

#[test]
fn branch_conversions_truncate_both_signs_of_subnormal_inputs() {
    for taken in [true, false] {
        for bits in [1, 0x007f_ffff, 0x8000_0001, 0x807f_ffff] {
            let mut words = branch_conversion_words(taken);
            words[3] = bits;
            words[6] = bits;
            let rows = branch_conversion_catalog(&words).unwrap();
            let (_, spv) = rows.entries.values().next().unwrap();
            assert!(spv.windows(2).any(|w| w == [4462, 32]));
            assert!(!spv.windows(2).any(|w| w == [4459, 32]));
        }
    }
}

#[test]
fn branch_conversions_keep_other_float_modes_and_opcodes_closed() {
    use super::{Isa, Lower, Options, Stage};
    use relift_gpu_amdgpu::Decode;
    for (mode, op) in [(0xc1, 0x7e040b02), (0xc0, 0x7e040d02), (0xc0, 0x10040502)] {
        let mut words = branch_conversion_words(false);
        words[7] = op;
        let mut program = Vec::new();
        let mut rest = &words[..];
        while !rest.is_empty() {
            let i = Isa::Ps5.decode(rest).unwrap();
            rest = &rest[i.words()..];
            program.push(i);
        }
        let mut options = Options::graphics(Stage::Pixel, 10, 0);
        options.ieee = false;
        options.float_mode = mode;
        options.color_format = 0x144;
        let reason = Isa::Ps5.lower(&program, &options).unwrap_err().to_string();
        assert!(
            reason.contains("single-precision denormals kept"),
            "{reason}"
        );
    }
}

#[test]
fn branch_conversions_require_defined_operands_on_every_edge() {
    for (index, word, reason) in [
        (2, 0x7e060eff, "pixel undefined VGPR on incoming edge"),
        (5, 0x7e0610ff, "pixel undefined VGPR on incoming edge"),
        (7, 0x7e040a7c, "pixel raw M0 read"),
        (7, 0x7e040a20, "pixel move reads unknown scalar"),
    ] {
        let mut words = branch_conversion_words(false);
        words[index] = word;
        assert_eq!(
            branch_conversion_catalog(&words).err().as_deref(),
            Some(reason)
        );
    }
}

fn branch_mixed_pixels(taken: bool) -> Catalog {
    let (cmp, left, right) = if taken {
        (0xbf078080, 0x3f000000, 0x3e800000)
    } else {
        (0xbf078180, 0x3e800000, 0x3f000000)
    };
    let words = [
        cmp, 0xbf840003, 0x7e0402ff, left, 0xbf820002, 0x7e0402ff, right, 0x7e0002ff, 0x38003c00,
        0x7e0202ff, 0x3c003400, 0xf800140f, 0x0100, 0xf8000413, 1, 0xf8000821, 2, 0xbf810000,
    ];
    catalog_inputs(&words, 0x144, [0xf02, 0xf02, 10, 0x2c0000, 1 << 24, 0]).unwrap()
}

#[test]
fn branch_exports_emit_mixed_targets_for_both_scc_paths() {
    for taken in [false, true] {
        let mut data = String::new();
        branch_mixed_pixels(taken).emit(&mut data).unwrap();
        assert!(data.contains(".ps_input_addr = 0xf02"));
        assert!(data.contains(".requirements = 516, .shader_mask = 319u"));
    }
}

#[test]
fn pixel_fallback_joins_both_uniform_paths() {
    assert_eq!(compile(&DIAMOND), Ok(1));
    let mut other = DIAMOND;
    other[1] = 0xbf850002;
    assert_eq!(compile(&other), Ok(1));
}

#[test]
fn pixel_fallback_requires_path_and_lane_proofs() {
    for (index, value, reason) in [
        (4, 0x7e020202, "pixel undefined VGPR on incoming edge"),
        (1, 0xbf840005, "pixel export missing on one path"),
        (0, 0xbf077e80, "pixel varying SCC condition"),
        (0, 0xbf800000, "pixel undefined SCC on incoming edge"),
        (5, 0xf800100f, "pixel requires MRT0 ABGR32 DONE VM"),
    ] {
        let mut bad = DIAMOND;
        bad[index] = value;
        assert_eq!(compile(&bad).unwrap_err(), reason);
    }
    for (prefix, reason) in [
        ([0xd7650000, 0x020100c1], "pixel observes lane numbering"),
        ([0x7d840080, 0xbf076a80], "pixel varying SCC condition"),
    ] {
        let mut bad = prefix.to_vec();
        bad.extend_from_slice(&DIAMOND[1..]);
        assert_eq!(compile(&bad).unwrap_err(), reason);
    }
}

#[test]
fn pixel_scalar_values_must_be_defined_on_each_edge() {
    let values = [
        0x9388ff00, 0x00080008, 0x90098808, 0x87098709, 0x8f098209, 0xbf0b8409, 0x858a80c1,
        0xbf840001, 0xbe8a0380, 0x7e04020a, 0xf800180f, 0x02020202, 0xbf810000,
    ];
    assert_eq!(compile(&values), Ok(1));
    for (index, word, why) in [
        (0, 0x9388ff04, "pixel undefined scalar source"),
        (2, 0x90018808, "pixel user SGPR overwritten"),
        (3, 0x87048709, "pixel primitive mask overwritten"),
        (5, 0xbf0b8407, "pixel varying SCC condition"),
        (6, 0xbf800000, "pixel move reads unknown scalar"),
        (6, 0x858b80c1, "pixel scalar pair destination"),
    ] {
        let mut bad = values;
        bad[index] = word;
        assert_eq!(refusal(&bad, 4), why);
    }
}

const QUAD: [u32; 15] = [
    0xbe88047e, 0xbefe0a7e, 0xbefc0304, 0xc8080000, 0xc8090001, 0x7e0802fa, 0xff080002, 0x080a08fa,
    0xff085502, 0x080c08fa, 0xff08aa02, 0xbefe0408, 0xf800180f, 0x02040605, 0xbf810000,
];

const PERMUTE: [u32; 15] = [
    0xbe88047e, 0xbefe0a7e, 0xbefc0304, 0xc8080000, 0xc8090001, 0x7e0802fa, 0xff08b102, 0x7e0a02fa,
    0xff084e02, 0x7e0c02fa, 0xff081b02, 0xbefe0408, 0xf800180f, 0x02060504, 0xbf810000,
];

#[test]
fn full_quad_permutation_requires_exact_restore_and_helpers() {
    let c = catalog(&PERMUTE, 9, 2, 2, 4).unwrap();
    let (key, (_, words)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 65536 | 256);
    assert_eq!(words.iter().filter(|&&w| w == (6 << 16 | 365)).count(), 20);
    for (index, value) in [
        (0, 0xbf800000),
        (1, 0xbf800000),
        (4, 0xbf800000),
        (6, 0xff08b103),
        (6, 0xff09b102),
        (6, 0xef08b102),
        (11, 0xbefe040a),
        (12, 0xf800080f),
    ] {
        let mut p = PERMUTE;
        p[index] = value;
        assert!(compile(&p).is_err(), "{index} {value:x}");
    }
    for (at, extra) in [
        (1, &[0xbefe0480][..]),
        (5, &[0xf8001890, 0]),
        (5, &[0xf800180f, 0x02020202]),
        (5, &[0xbf880001]),
        (11, &[0xbefe0480]),
        (12, &[0x7e0802fa, 0xff08b102]),
    ] {
        let mut p = PERMUTE.to_vec();
        p.splice(at..at, extra.iter().copied());
        assert!(compile(&p).is_err(), "{at} {extra:x?}");
    }
}

#[test]
fn pixel_quad_requires_all_sources_in_whole_quad_mode() {
    let catalog = catalog(&QUAD, 9, 2, 2, 4).unwrap();
    let (key, (_, words)) = catalog.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 2304);
    assert!(words.contains(&0x40000000));
    assert_eq!(words.iter().filter(|&&w| w == (6 << 16 | 365)).count(), 11);
    for (index, word, why) in [
        (1, 0xbf800000, "pixel inactive quad source"),
        (6, 0xff080003, "pixel undefined VGPR on incoming edge"),
        (8, 0xff085503, "pixel undefined VGPR on incoming edge"),
        (8, 0xef085502, "pixel quad DPP modifiers"),
        (8, 0xff005502, "pixel quad DPP modifiers"),
        (8, 0xff08ff02, "pixel quad DPP modifiers"),
        (11, 0xbf800000, "pixel quad export without EXEC restore"),
        (11, 0xbefe040a, "pixel quad EXEC restore"),
        (4, 0xbf800000, "pixel incomplete interpolation"),
    ] {
        let mut bad = QUAD;
        bad[index] = word;
        assert_eq!(refusal(&bad, 4), why);
    }
}

#[test]
fn pixel_clamp_key_is_only_required_for_sensitive_rows() {
    let mut rows = catalog(&QUAD, 9, 2, 2, 4).unwrap();
    let (mut key, payload) = rows.entries.pop_first().unwrap();
    for bit in [0, 1] {
        let raw = 0xc0000 | (bit << 21);
        assert_eq!(super::pixel_key(raw, key.requirements), (0xc0000, None));
        assert_eq!(
            super::pixel_key(raw, key.requirements | 8192),
            (raw, Some(bit != 0))
        );
        key.mode = raw;
        key.requirements |= 8192;
        rows.entries.insert(key, payload.clone());
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        assert!(text.contains(&format!(".dx10_clamp_key = {}", bit + 1)));
        key = rows.entries.pop_first().unwrap().0;
        key.requirements &= !8192;
    }
}

#[test]
fn guarded_quad_entry_constants() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = 0xbf06806a;
    words[12] = 0xbf850045;
    assert_eq!(&words[85..87], &[0xbe8003ff, 0x3b808081]);
    for at in [89, 91, 93] {
        words[at] |= 34;
    }
    words.drain(85..87);
    words.splice(
        2..2,
        [
            0xf4040a03, 0xfa000000, 0xbe8703c1, 0xbeeb03f2, 0xbea203ff, 0x3b808081, 0xbf8cc07f,
        ],
    );
    words.splice(11..11, [0xf4001a94, 0xfa000000, 0xbf8cc07f]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".guard = 35, .guard_value = 0, .snapshot_equal = true"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_ENTRY_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    for (at, value, reason) in [
        (1, 0xbe870380, "primitive mask"),
        (4, 0xbefc0380, "primitive mask"),
        (4, 0xbe8c0380, "primitive mask"),
        (4, 0xbe870300, "primitive mask"),
        (4, 0xbea90380, "constant overwrite"),
        (4, 0xbe800380, "table pointer"),
        (4, 0xbe850380, "descriptor offset source"),
        (4, 0xbe840380, "overwritten user"),
        (12, 0x0e000000, "unavailable scalar"),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        assert!(
            run(&bad).is_err_and(|e| e.contains(reason)),
            "{at} {value:#x}"
        );
    }
    for (at, value, reason) in [
        (9, 0xbea80380, "unavailable scalar"),
        (10, 0xbea10380, "constant overwrite"),
    ] {
        let mut bad = words.clone();
        bad.insert(at, value);
        assert!(
            run(&bad).is_err_and(|e| e.contains(reason)),
            "{at} {value:#x}"
        );
    }
    words.splice(4..4, [0xbf8c017f, 0xbea80380]);
    assert_eq!(
        run(&words).err().as_deref(),
        Some("guarded quad inactive helper")
    );
}

#[test]
fn pixel_reciprocal_requires_a_ready_whole_quad_source() {
    let mut words = QUAD.to_vec();
    words[13] = 0x07040605;
    words.insert(11, 0x7e0e5505);
    assert_eq!(compile(&words), Ok(1));
    for bad in [0x7e0e5507, 0x7e0e5400, 0x7e025505, 0x7e0e5705] {
        words[11] = bad;
        assert!(compile(&words).is_err());
    }
}

#[test]
fn pixel_exponents_and_logs_use_defined_quad_vectors() {
    for op in [0x7e0e4b05, 0x7e0e4f05] {
        let mut words = QUAD.to_vec();
        words[13] = 0x07040605;
        words.insert(11, op);
        assert_eq!(compile(&words), Ok(1));
        for bad in [op + 2, op - 0x105, op - 0xc0000] {
            words[11] = bad;
            assert!(compile(&words).is_err());
        }
    }
}

const WALK: &[u32] = &[
    0xbfa00001, 0xbefc0306, 0xbea0047e, 0xbefe0a7e, 0xbf070280, 0xc8080000, 0xc80c0100, 0x7e082804,
    0xc8090001, 0xc80d0101, 0x100808ff, 0x3b808081, 0xbf840045, 0x7e0a0280, 0x906a8402, 0xf40c0400,
    0xfa000020, 0x8f6a856a, 0x876bff02, 0x00000123, 0xbf8cc07f, 0xf42c0608, 0xd4000010, 0xbf8cc07f,
    0xf0380308, 0x00060505, 0x8f6b846b, 0xf428000a, 0xd6000010, 0xbf8cc07f, 0xf0800109, 0x00060702,
    0xbf8c3f71, 0x7e0a0b05, 0x7e0c0b06, 0xbf8c3f70, 0xd5410007, 0x03c60ef2, 0x10100b03, 0x10120d02,
    0x7e1402fa, 0xff080007, 0x7e1602fa, 0xff080008, 0x7e1802fa, 0xff080009, 0x081a16fa, 0xff085508,
    0x081c16fa, 0xff08aa08, 0x081e18fa, 0xff085509, 0x082018fa, 0xff08aa09, 0x061a1cf9, 0x2626060d,
    0x082214fa, 0xff085507, 0x061e20f9, 0x2626060f, 0x082414fa, 0xff08aa07, 0xd554000d, 0x04361ef0,
    0x062224f9, 0x26260611, 0x10221af9, 0x0606c611, 0xd5570011, 0x03fe22f0, 0x3f001234, 0x102422f4,
    0x06262307, 0x7e245512, 0x102626f9, 0x06062612, 0x102826f9, 0x06160613, 0x422a26f4, 0x3f011234,
    0x102c2904, 0x3e082d15, 0x7e0a2204, 0x7e0c2404, 0x7e0e2604, 0xbe8003ff, 0x3b808081, 0x876aff04,
    0x000001ff, 0x42100a00, 0x3d432345, 0x42120c00, 0x3d432345, 0x42140e00, 0x3d432345, 0x93ebff04,
    0x00080008, 0x9382ff04, 0x00080010, 0x7e104f08, 0x7e124f09, 0x7e144f0a, 0xbf0b8a6a, 0x100a0aff,
    0x39123456, 0x101010ff, 0x4019999a, 0x101212ff, 0x4019999a, 0x101414ff, 0x4019999a, 0x100c0cff,
    0x39123456, 0x100e0eff, 0x39123456, 0x7e104b08, 0x7e124b09, 0x7e144b0a, 0x8580807e, 0xbf0b8a6b,
    0xd5010005, 0x00020b08, 0x8580807e, 0xbf0b8a02, 0xd5010006, 0x00020d09, 0x85ea807e, 0x020e0f0a,
    0x5e0a0d05, 0x5e0e0907, 0xbefe0420, 0xf8001c0f, 0x00000705, 0xbf810000,
];

#[test]
fn guarded_quad_reconciles_both_edges_before_packing() {
    for mode in [0xc0000, 0x2c0000] {
        let rows = catalog_mode(WALK, 4, 2, 2, 6, mode).unwrap();
        let (key, _) = rows.entries.first_key_value().unwrap();
        assert_eq!(
            (key.requirements, key.mode),
            (256 | 2 | 16 | 1024 | 2048 | 4096 | 8192, mode)
        );
        assert!(key.indirect.is_some());
    }
    for (index, word) in [
        (3, 0xbf800000),
        (12, 0xbf840044),
        (20, 0xbf800000),
        (23, 0xbf800000),
        (29, 0xbf800000),
        (30, 0xf0800309),
        (32, 0xbf8c3f72),
        (35, 0xbf8c3f71),
        (41, 0xff0800ff),
        (10, 0x102e08ff),
        (82, 0x7e0a2200),
        (129, 0x5e0e1307),
        (130, 0xbefe0422),
        (132, 0x00000710),
    ] {
        let mut bad = WALK.to_vec();
        bad[index] = word;
        assert!(catalog(&bad, 4, 2, 2, 6).is_err(), "accepted {index}");
    }
}

#[test]
fn guarded_quad_parameter_channels() {
    let run = |p: &[u32], count| catalog_inputs(p, 4, [2, 2, 6, 0xc0000, 0, count]);
    let mut words = packed_indices();
    for k in [5, 6, 8, 9] {
        words[k] |= 2 << 8;
    }
    let rows = run(&words, 1).unwrap();
    let key = rows.entries.keys().next().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [12, 0, 0, 0]);
    assert_eq!(key.requirements, 15634 | 128);
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains(".param_channels = { 12u, 0u, 0u, 0u }"));
    words[8] ^= 1 << 8;
    assert_eq!(
        run(&words, 1).err().unwrap(),
        "guarded quad center provenance"
    );
    let mut words = packed_indices();
    words.splice(7..8, [0xc8100700, 0xc8110701]);
    let rows = run(&words, 2).unwrap();
    let key = rows.entries.keys().next().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [0x83, 0, 0, 0]);
    assert_eq!(key.requirements, 15634 | (2 << 19) | (1 << 17));
    assert_eq!(
        run(&words, 1).err().unwrap(),
        "guarded quad parameter count"
    );
    words[7] += 4 << 8;
    words[8] += 4 << 8;
    assert_eq!(
        run(&words, 3).err().unwrap(),
        "guarded quad sparse parameters"
    );
    words.splice(7..7, [0xc8140400, 0xc8150401]);
    let rows = run(&words, 4).unwrap();
    let key = rows.entries.keys().next().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [0x813, 0, 0, 0]);
    assert_eq!(key.requirements >> 24, 2);
}

#[test]
fn guarded_quad_word_guard() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = 0xbf06806a;
    words[12] = 0xbf850045;
    words.splice(1..1, [0xf4040a03, 0xfa000000, 0xbf8cc07f]);
    words.splice(7..7, [0xf4001a94, 0xfa000000, 0xbf8cc07f]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 10,"));
    assert!(text.contains(".guard = 35, .guard_value = 0, .snapshot_equal = true"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_GUARD_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    words[10] = 0xbf066a81;
    words[18] = 0xbf840045;
    let mut reverse = String::new();
    run(&words).unwrap().emit_indirect(&mut reverse).unwrap();
    assert!(reverse.contains(".guard = 35, .guard_value = 1, .snapshot_equal = false"));
    for (at, value) in [(9, 0xbf8c017f), (10, 0xbf068020), (10, 0xbf06807e)] {
        let mut bad = words.clone();
        bad[at] = value;
        assert!(run(&bad).is_err(), "accepted {at}");
    }
}

#[test]
fn guarded_quad_word_multiply() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = 0xbf070b80;
    words.insert(10, 0x10080826);
    words.splice(1..1, [0xf4080a03, 0xfa000000, 0xbf8cc07f]);
    words.splice(7..7, [0xf4280914, 0xfa000000, 0xbf8cc07f]);
    words.splice(10..10, [0xf4200b14, 0xfa000010, 0xbf8cc07f]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let key = rows.entries.keys().next().unwrap();
    assert_eq!(rows.pixel_snapshots[key].word_count(), 9);
    let mut combined = words.clone();
    combined[13] = 0xbf060b2c;
    combined[22] = 0xbf850045;
    let fixture = run(&combined).unwrap();
    let mut text = String::new();
    fixture.emit(&mut text).unwrap();
    fixture.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".guard = 41, .guard_value = 12, .snapshot_equal = true"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_MUL_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    for (at, value) in [(19, 0x10080827), (19, 0x10080824)] {
        let mut other = words.clone();
        other[at] = value;
        run(&other).unwrap();
    }
    for (at, value) in [(19, 0x10080823), (19, 0x10083e26), (19, 0x10080820)] {
        let mut bad = words.clone();
        bad[at] = value;
        assert!(run(&bad).is_err(), "accepted {value:#x}");
    }
    words.splice(19..19, [0xf4280914, 0xfa000000]);
    words.insert(22, 0xbf8cc07f);
    assert!(run(&words).is_err());
}

#[test]
fn guarded_quad_word_select() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = 0xbf066af2;
    words[12] = 0xbf850045;
    words.insert(10, 0x02080904);
    words.insert(5, 0x85ea807e);
    words.splice(1..1, [0xf4040a03, 0xfa000000, 0xbf8cc07f]);
    words.splice(7..7, [0xf4001a94, 0xfa000000, 0xbf8cc07f]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".guard = 35, .guard_value = 1065353216, .snapshot_equal = true"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_SELECT_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    for value in [0x85a0807e, 0x85ea807f, 0x85ea817e, 0x85eb807e, 0x85fe807e] {
        let mut bad = words.clone();
        bad[11] = value;
        assert!(run(&bad).is_err(), "accepted {value:#x}");
    }
    words.swap(10, 11);
    assert!(run(&words).is_err());
}

#[test]
fn snapscalar_quad() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = 0xbf0da06a;
    words[12] = 0xbf850045;
    words.splice(1..1, [0xf4040a03, 0xfa000000, 0xbf8cc07f]);
    words.splice(7..7, [0xf4001a94, 0xfa000000, 0xbf8cc07f]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".version = 11,"));
    assert!(
        text.contains(".guard = 35, .guard_value = 0, .snapshot_equal = false, .guard_mask = 1u")
    );
    if let Some(path) = std::env::var_os("RELIFT_SNAPSCALAR_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    let mut float_bit = words.clone();
    float_bit[10] = 0xbf0df26a;
    let mut raw = String::new();
    run(&float_bit).unwrap().emit_indirect(&mut raw).unwrap();
    assert!(raw.contains(".guard_mask = 1u"));
    for inst in [0xbf0da07e, 0xbf0d206a, 0xbf0da020] {
        let mut bad = words.clone();
        bad[10] = inst;
        assert!(run(&bad).is_err());
    }
    words[18] = 0xbf840045;
    words.splice(10..11, [0x8706856a, 0xbf078106]);
    let mut masked = String::new();
    run(&words).unwrap().emit_indirect(&mut masked).unwrap();
    assert!(
        masked.contains(".guard = 35, .guard_value = 1, .snapshot_equal = true, .guard_mask = 5u")
    );
    let mut floats = words.clone();
    floats[10] = 0x8706f26a;
    floats[11] = 0xbf07f206;
    let mut raw = String::new();
    run(&floats).unwrap().emit_indirect(&mut raw).unwrap();
    let one = 1.0f32.to_bits();
    assert!(raw.contains(&format!(
        ".guard_value = {one}, .snapshot_equal = true, .guard_mask = {one}u"
    )));
    for (at, value) in [
        (9, 0xbf8c017f),
        (10, 0x8720856a),
        (10, 0x8706857e),
        (11, 0xbf078120),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        assert!(run(&bad).is_err());
    }
}

#[test]
fn guarded_quad_live_snapshot() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = (words[4] & !0xff00) | (11 << 8);
    words.splice(1..1, [0xf4080a03, 0xfa000000, 0xbf8cc07f]);
    words.splice(7..7, [0xf4200114, 0xfa000000, 0xbf8cc07f]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".pixel_load_count = 2"));
    assert!(text.contains("{ 33, 1, 0, 0, 0, 0, 0, 0, true }"));
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.pixel_snapshots[key].word_count(), 5);
    assert!(spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [33, 7]));
    let mut guarded = words.clone();
    guarded[1] = 0xf4040a03;
    guarded[7] = 0xf4001a94;
    guarded[10] = 0xbf060b6a;
    guarded[18] = 0xbf850045;
    let mut guard_text = String::new();
    let guarded_rows = run(&guarded).unwrap();
    guarded_rows.emit(&mut guard_text).unwrap();
    guarded_rows.emit_indirect(&mut guard_text).unwrap();
    assert!(guard_text.contains(".guard = 35, .guard_value = 12, .snapshot_equal = true"));
    let mut stale = guarded.clone();
    stale[88] = 0x7e0a226a;
    assert!(run(&stale).is_err());
    let mut pending = guarded.clone();
    pending.splice(9..9, [0xf4001a94, 0xfa000004]);
    assert!(run(&pending).is_err());
    pending.insert(9, 0xbf8cc07f);
    let mut fresh = String::new();
    run(&pending).unwrap().emit_indirect(&mut fresh).unwrap();
    assert!(fresh.contains(".guard = 36, .guard_value = 12, .snapshot_equal = true"));
    guarded[10] = 0xbf06206a;
    assert!(run(&guarded).is_err());
    guarded[10] = 0xbf060b6a;
    guarded[9] = 0xbf8c017f;
    assert!(run(&guarded).is_err());
    let mut direct = words.clone();
    direct[7] = 0xf4000114;
    run(&direct).unwrap();
    assert!(text.contains(".guard = 12,"));
    for k in [11, 12, 14, 15] {
        guarded[k] |= 2 << 8;
    }
    guarded[9] = 0xbf8cc07f;
    let wide = run(&guarded).unwrap();
    let mut wide_text = String::new();
    wide.emit(&mut wide_text).unwrap();
    wide.emit_indirect(&mut wide_text).unwrap();
    assert!(wide_text.contains(".param_channels = { 12u, 0u, 0u, 0u }"));
    assert!(wide_text.contains(".version = 9,"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_PARAM_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), wide_text.as_bytes()).unwrap();
    }
    if let Some(path) = std::env::var_os("RELIFT_QUAD_LIVE_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), guard_text.as_bytes()).unwrap();
    }
    for (at, raw) in [
        (3, 0xbf8c017f),
        (7, 0xf4200116),
        (7, 0xf4200814),
        (7, 0xf42002d4),
        (8, 0xfa000002),
        (9, 0xbf8c017f),
    ] {
        let mut bad = words.clone();
        bad[at] = raw;
        assert!(run(&bad).is_err(), "accepted {at}");
    }
}

#[test]
fn guarded_quad_entry_scalar_alu() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = (words[4] & !0xff00) | (11 << 8);
    words.splice(1..1, [0xf4040a03, 0xfa000000, 0xbf8cc07f]);
    words.splice(7..7, [0xf4001a94, 0xfa000000, 0xbf8cc07f]);
    words[10] = 0xbf060b6a;
    words[18] = 0xbf850045;
    words.splice(5..5, [0x8704ff04, 0xff000000]);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let rows = run(&words).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".guard = 35, .guard_value = 12, .snapshot_equal = true"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_ENTRY_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    let mut uniform = words.clone();
    uniform[12] = 0xbf070b80;
    uniform[20] = 0xbf840045;
    let mut direct = String::new();
    run(&uniform).unwrap().emit_indirect(&mut direct).unwrap();
    assert!(direct.contains(".guard = 12,"));
    assert!(!direct.contains(".guard_mask"));
    let mut masked = uniform.clone();
    masked.splice(12..13, [0x8706856a, 0xbf078106]);
    let mut indirect = String::new();
    run(&masked).unwrap().emit_indirect(&mut indirect).unwrap();
    assert!(indirect.contains(".guard_mask = 5u"));
    let mut loaded = words.clone();
    loaded[5] = 0x8704ff28;
    run(&loaded).unwrap();
    for op in [0x8704ff7e, 0x877eff04, 0x8704ff36, 0x870bff04, 0x8728ff04] {
        let mut bad = words.clone();
        bad[5] = op;
        assert!(run(&bad).is_err(), "accepted {op:x}");
    }
    for op in [0x8710ff28, 0x8728ff04] {
        let mut pending = words.clone();
        pending.splice(3..3, [op, 255]);
        assert!(run(&pending).is_err());
    }
    let mut clobber = words.clone();
    clobber.insert(8, 0x87208104);
    assert!(run(&clobber).is_err());
}

#[test]
fn guarded_quad_helper_uniform_entry_loads() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = (words[4] & !0xff00) | (11 << 8);
    let run = |p: &[u32]| catalog(p, 4, 2, 2, 12);
    let reference = run(&words).unwrap();
    words.splice(1..1, [0xf4080a03, 0xfa000000, 0xf4040b03, 0xfa000008]);
    words.insert(7, 0xbf8cc07f);
    let rows = run(&words).unwrap();
    assert_eq!(
        rows.entries.values().next().unwrap().1,
        reference.entries.values().next().unwrap().1
    );
    if let Some(path) = std::env::var_os("RELIFT_QUAD_HELPER_FIXTURE") {
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        rows.emit_indirect(&mut text).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    let mut chained = words.clone();
    chained.splice(3..5, [0xbf8cc07f, 0xf4100c14, 0xfa000000]);
    assert!(run(&chained).is_err());
    chained[4] = 0xf40c0c14;
    run(&chained).unwrap();
    let mut late = words.clone();
    late.swap(7, 8);
    run(&late).unwrap();
    for (at, raw) in [
        (1, 0xf4080300),
        (1, 0xf4080000),
        (1, 0xf4080800),
        (1, 0xf4080a3f),
        (2, 0xfc000000),
        (3, 0xf4040a01),
        (3, 0xf4040b14),
        (7, 0xbf8c3f70),
        (7, 0x7e080204),
        (7, 0xbefe0420),
    ] {
        let mut bad = words.clone();
        bad[at] = raw;
        assert!(run(&bad).is_err());
    }
}

#[test]
fn guarded_quad_uses_only_proven_launch_sgprs() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = (words[4] & !0xff00) | (11 << 8);
    let rows = catalog(&words, 4, 2, 2, 12).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.users, 12);
    let mut generated = String::new();
    rows.emit(&mut generated).unwrap();
    rows.emit_indirect(&mut generated).unwrap();
    assert!(generated.contains(".guard = 12,"));
    if let Some(path) = std::env::var_os("RELIFT_GUARDED_QUAD_USERS_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), generated.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_quad_multiple_fp16_targets_with_unused_launch_parameter() {
    let mut words = packed_indices();
    let tail = words.len() - 3;
    let sources = words[tail + 1];
    words[tail] &= !(1 << 11);
    let second = ((sources & 255) << 8) | ((sources >> 8) & 255);
    words.splice(tail + 2..tail + 2, [0xf800_0c1f, second]);
    let rows = catalog_inputs(&words, 0x44, [2, 2, 6, 0xc0000, 0, 2]).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.colour, 0x44);
    assert!(key.indirect.is_some());
    let mut generated = String::new();
    rows.emit(&mut generated).unwrap();
    rows.emit_indirect(&mut generated).unwrap();
    assert!(generated.contains(".shader_mask = 255u"));
    if let Some(path) = std::env::var_os("RELIFT_GUARDED_QUAD_FORMAT_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), generated.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_quad_checks_each_target_and_declared_interpolants() {
    let mut words = packed_indices();
    let tail = words.len() - 3;
    words[tail] &= !(1 << 11);
    words.splice(tail + 2..tail + 2, [0xf800_0c13, 0xff07]);
    let run = |code: &[u32], format, control| {
        catalog_inputs(code, format, [2, 2, 6, 0xc0000, 0, control])
    };
    let rows = run(&words, 0x44, 31).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements & (31 << 19 | 512), 31 << 19 | 512);
    assert_eq!(rows.shader_masks[&key.code], 0x3f);
    for control in [0, 32, 0x42, 0x8002] {
        assert!(run(&words, 0x44, control).is_err());
    }
    for format in [0, 4, 0x14, 0x404, 0x444] {
        assert!(run(&words, format, 2).is_err());
    }
    for (word, flip) in [
        (0, 1 << 12),
        (0, 1 << 11),
        (2, 1 << 12),
        (2, 1 << 11),
        (2, 1 << 10),
        (2, 1 << 4),
        (2, 1),
        (3, 128),
    ] {
        let mut bad = words.clone();
        bad[tail + word] ^= flip;
        assert!(run(&bad, 0x44, 2).is_err());
    }
    words[5] |= 1 << 10;
    assert!(run(&words, 0x44, 2).is_err());
}

#[test]
fn guarded_quad_extra_slots_do_not_change_live_attributes() {
    let mut words = packed_indices();
    let tail = words.len() - 3;
    let single = catalog(&words, 4, 2, 2, 6).unwrap();
    let extra = catalog_inputs(&words, 4, [2, 2, 6, 0xc0000, 0, 4]).unwrap();
    assert_eq!(
        single.entries.values().next(),
        extra.entries.values().next()
    );
    words[tail] &= !(1 << 11);
    words.splice(
        tail + 2..tail + 2,
        [
            0xf800_041f,
            0x0507,
            0xf800_042f,
            0x0705,
            0xf800_043f,
            0x0707,
            0xf800_0c4f,
            0x0505,
        ],
    );
    let rows = catalog_inputs(&words, 0x44444, [2, 2, 6, 0xc0000, 0, 4]).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.shader_masks[&key.code], 0xfffff);
}

#[test]
fn guarded_quad_refuses_unproven_launch_sgprs() {
    let mut base = packed_indices();
    base[1] = 0xbefc030c;
    for (word, raw, reason) in [
        (1, 0xbefc0306, "guarded quad primitive mask USER_SGPR"),
        (4, 0xbf070c80, "guarded quad uniform guard source"),
        (14, 0x906a880c, "guarded quad descriptor offset source"),
        (15, 0xf40c0406, "guarded quad table pointer"),
    ] {
        let mut words = base.clone();
        words[word] = raw;
        assert_eq!(catalog(&words, 4, 2, 2, 12).err().as_deref(), Some(reason));
    }
    assert_eq!(
        catalog(&base, 4, 2, 2, 33).err().as_deref(),
        Some("guarded quad launch SPI_SHADER_PGM_RSRC2_PS.USER_SGPR=0x21")
    );
}

#[test]
fn guarded_quad_follows_waited_definitions_across_rescheduling() {
    let mut words = packed_indices();
    words[14..17].rotate_left(1);
    words[17..20].rotate_left(1);
    words[12] += 2;
    words.splice(40..40, [0x7e1402fa, 0xff080007]);
    let rows = catalog(&words, 4, 2, 2, 6).unwrap();
    let reference = catalog(&packed_indices(), 4, 2, 2, 6).unwrap();
    let mut actual = String::new();
    let mut expected = String::new();
    rows.emit_indirect(&mut actual).unwrap();
    reference.emit_indirect(&mut expected).unwrap();
    assert_eq!(actual, expected);
    if let Some(path) = std::env::var_os("RELIFT_QUAD_SCHEDULE_FIXTURE") {
        let mut text = String::new();
        let mut wide = words.clone();
        wide[1] = 0xbefc030c;
        wide[4] = (wide[4] & !0xff00) | (11 << 8);
        let wide = catalog(&wide, 4, 2, 2, 12).unwrap();
        wide.emit(&mut text).unwrap();
        wide.emit_indirect(&mut text).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    for (at, raw) in [
        (12, 0xbf840046),
        (16, 0x906a8810),
        (20, 0xbf800000),
        (35, 0xbf8c3f71),
        (41, 0xff0800ff),
    ] {
        let mut bad = words.clone();
        bad[at] = raw;
        assert!(catalog(&bad, 4, 2, 2, 6).is_err(), "{at}");
    }
}

#[test]
fn guarded_quad_retires_only_issued_image_results() {
    let mut words = packed_indices();
    words.splice(32..35, [0x7e0a2204, 0x7e0c2404]);
    words.drain(24..26);
    words.remove(13);
    words[12] -= 4;
    let run = |code: &[u32]| catalog(code, 4, 2, 2, 6);
    run(&words).unwrap();
    words[31] = 0xbf8c3f71;
    assert_eq!(
        run(&words).err().as_deref(),
        Some("guarded quad image wait")
    );
}

#[test]
fn guarded_quad_reads_p0_from_the_linked_center_attribute() {
    let mut words = packed_indices();
    words[7] = 0xc8120002;
    let run = |code: &[u32]| catalog(code, 4, 2, 2, 6);
    let rows = run(&words).unwrap();
    let reference = run(&packed_indices()).unwrap();
    let (key, emitted) = rows.entries.first_key_value().unwrap();
    let (old, previous) = reference.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, old.requirements);
    assert_ne!(emitted.1, previous.1);
    for raw in [0xc8120000, 0xc8120001, 0xc8120402, 0xc80a0002] {
        words[7] = raw;
        assert!(run(&words).is_err());
    }
}

#[test]
fn guarded_quad_links_p0_channels() {
    let mut words = packed_indices();
    words[1] = 0xbefc030c;
    words[4] = (words[4] & !0xff00) | (11 << 8);
    let run = |w: &[u32], count| catalog_inputs(w, 4, [2, 2, 12, 0xc0000, 0, count]);
    words[7] = 0xc8120202;
    let rows = run(&words, 1).unwrap();
    let key = rows.entries.keys().next().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [7, 0, 0, 0]);
    assert_eq!(key.requirements, 15634 | 128);
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".param_channels = { 7u, 0u, 0u, 0u }"));
    if let Some(path) = std::env::var_os("RELIFT_QUAD_P0_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
    words[7] = 0xc8120702;
    let rows = run(&words, 2).unwrap();
    let key = rows.entries.keys().next().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [0x83, 0, 0, 0]);
    assert_eq!(key.requirements, 15634 | (2 << 19) | (1 << 17));
    assert_eq!(
        run(&words, 1).err().unwrap(),
        "guarded quad parameter count"
    );
    words[7] = 0xc8120802;
    assert_eq!(
        run(&words, 3).err().unwrap(),
        "guarded quad sparse parameters"
    );
    for raw in [0xc8120200, 0xc8120201, 0xc8127c02] {
        words[7] = raw;
        assert!(run(&words, 31).is_err());
    }
}

#[test]
fn guarded_quad_refuses_stale_definitions() {
    for (index, word, rule) in [
        (82, 0x7e0a2200, "guarded quad overwritten user"),
        (89, 0x42100a01, "guarded quad scalar multiply source"),
        (10, 0x102e08ff, "guarded quad missing incoming alpha"),
        (129, 0x5e0e1307, "guarded quad bypass alpha"),
        (119, 0xbf0b8a00, "guarded quad scalar comparison source"),
        (28, 0xd4000010, "guarded quad descriptor dependency"),
        (32, 0xbf8c3f72, "guarded quad image wait"),
        (20, 0xbf800000, "guarded quad descriptor wait"),
        (
            41,
            0xff0800ff,
            "guarded quad undefined helper or bypass value",
        ),
        (130, 0xbefe0422, "guarded quad EXEC restore"),
        (132, 0x00000710, "guarded quad packed export"),
    ] {
        let mut words = WALK.to_vec();
        words[index] = word;
        assert_eq!(
            catalog(&words, 4, 2, 2, 6).err().as_deref(),
            Some(rule),
            "{index}"
        );
    }
}

#[test]
fn guarded_quad_ignores_unread_launch_slots() {
    let words = packed_indices();
    let run = |ena, addr| catalog_bary(&words, 4, ena, addr, 6, 0x2c0000, 1 << 24);
    let base = run(2, 2).unwrap();
    let (key, output) = base.entries.first_key_value().unwrap();
    for addr in [0x1002, 0x302, 0x2002, 0xfffe, 0x22] {
        for ena in [2, addr] {
            let rows = run(ena, addr).unwrap();
            let (row, actual) = rows.entries.first_key_value().unwrap();
            assert_eq!(row.inputs, addr);
            assert_eq!(row.requirements, key.requirements);
            assert!(row.indirect == key.indirect);
            assert_eq!(actual, output);
        }
    }
    for (ena, addr) in [(4098, 2), (0, 2), (2, 3), (3, 3), (2, 0x10002)] {
        assert!(run(ena, addr).is_err());
    }
}

#[test]
fn guarded_quad_checks_barycentric_controls() {
    let words = packed_indices();
    let run = |ena, addr, bary| catalog_bary(&words, 4, ena, addr, 6, 0x2c0000, bary);
    let base = run(2, 2, 0).unwrap();
    assert!(base.entries == run(2, 2, 1 << 24).unwrap().entries);
    for (bit, name) in [
        (0, "PERSP_CENTER_CNTL"),
        (4, "PERSP_CENTROID_CNTL"),
        (8, "LINEAR_CENTER_CNTL"),
        (12, "LINEAR_CENTROID_CNTL"),
        (16, "POS_FLOAT_LOCATION"),
        (17, "POS_FLOAT_LOCATION"),
        (20, "POS_FLOAT_ULC"),
        (30, "reserved"),
    ] {
        assert_eq!(
            run(2, 2, 1 << bit).err(),
            Some(format!("SPI_BARYC_CNTL {name}"))
        );
    }
}

const DISCARD: &[u32] = &[
    0xbfa00001, 0xbefc0306, 0xbea0047e, 0xbefe0a7e, 0xbf070280, 0xc8100000, 0xc8140100, 0x7e1002f2,
    0x7e1202f2, 0x7e1402f2, 0xc8110001, 0xc8150101, 0x7e1602f2, 0xbf840016, 0xd5480006, 0x02051102,
    0x876aff05, 0x000000ff, 0x906b8805, 0x8f6a846a, 0xf40c0400, 0xfa000000, 0x7d840cf9, 0x06868c81,
    0xbf8cc07f, 0xf4280008, 0xd4000000, 0x8f6b856b, 0xf42c060a, 0xd6000000, 0xbeea2d0c, 0x8f6a8c6a,
    0xbf8cc07f, 0x88036a03, 0xf0800f09, 0x00060804, 0x7e182804, 0xbeea03ff, 0x43000000, 0xbf8c3f70,
    0x1018170c, 0x7c08186a, 0x8aa26a20, 0xbf84003a, 0xbefe0a22, 0x93eaff04, 0x00080008, 0x7e1a2404,
    0x7e1c2204, 0x7e1e2604, 0x876bff04, 0x000000ff, 0x9385ff04, 0x00080010, 0xbf0b8a6a, 0xbeea03ff,
    0x3b739b09, 0x8580807e, 0x42201a6a, 0x3d558919, 0x42221c6a, 0x3d558919, 0x42241e6a, 0x3d558919,
    0x101a1aff, 0x399f22b4, 0x101c1cff, 0x399f22b4, 0x7e204f10, 0x7e224f11, 0x7e244f12, 0x101e1eff,
    0x399f22b4, 0xbf0b8a6b, 0x102020ff, 0x4019999a, 0x102222ff, 0x4019999a, 0x102424ff, 0x4019999a,
    0x8582807e, 0xbf0b8a05, 0x7e204b10, 0x7e224b11, 0x7e244b12, 0x85ea807e, 0x101818ff, 0x3b808081,
    0xd501000d, 0x00021b10, 0xd501000e, 0x000a1d11, 0x021e1f12, 0x101a1b09, 0x101c1d08, 0x101e1f0a,
    0x5e1c1b0e, 0x5e1e190f, 0xbefe0422, 0xf8001c0f, 0x00000f0e, 0xbf810000, 0xbefe0480, 0xf8001800,
    0x00000000, 0xbf810000,
];

#[test]
fn exact_discard_compare_catalog_proves_depth_binding() {
    let code = [
        0x7e0602ff, 0x3f000000, 0x7e0a02ff, 0x3e800000, 0x7c2200ff, 0x41880000, 0xbf880008,
        0x100800ff, 0x3d000000, 0xf0bc0108, 0x00400803, 0xbf8c3f70, 0xf800180f, 0x03080808,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let rows = catalog_inputs(&code, 9, [256, 256, 12, 0xc0000, 0, 0]).unwrap();
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(text.contains(".requirements = 16406, .depth_compare_sample = true"));
    for (index, bits, reason) in [
        (9, 1 << 7, "IMAGE_SAMPLE_C_LZ operand support"),
        (10, 1 << 21, "IMAGE_SAMPLE_C_LZ descriptor linkage"),
    ] {
        let mut altered = code;
        altered[index] ^= bits;
        let error = catalog_inputs(&altered, 9, [256, 256, 12, 0xc0000, 0, 0])
            .err()
            .unwrap();
        assert!(error.contains(reason), "{error}");
    }
}

#[test]
fn guarded_discard_keeps_the_sampler_and_image_paths() {
    for mode in [0xc0000, 0x2c0000] {
        let rows = catalog_mode(DISCARD, 4, 0x2002, 0x2002, 6, mode).unwrap();
        let (key, _) = rows.entries.first_key_value().unwrap();
        assert_eq!(
            (key.requirements, key.mode, key.inputs, key.wave),
            (256 | 2 | 16 | 1024 | 16384 | 4096 | 8192, mode, 0x2002, 64)
        );
        let mut text = String::new();
        rows.emit_indirect(&mut text).unwrap();
        assert!(text.contains(".guard = 3, .guard_value = 0"));
        assert!(text.contains(".image = { 0, 0, 4, 0, 8, 2, 5, 0, 8, 5 }"));
        assert!(text.contains(".sampler = { 0, 0, 0, 0, 4, 1, 5, 255, 0, 4 }"));
    }
}

fn discard_users(users: u32, table: u32, offset: u32, palette: u32) -> Vec<u32> {
    let mut words = DISCARD.to_vec();
    words[1] = 0xbefc0300 | users;
    words[4] = (words[4] & !0xff00) | ((users - 1) << 8);
    for index in [16, 18] {
        words[index] = (words[index] & !255) | offset;
    }
    for index in [36, 45, 47, 48, 49, 50, 52] {
        let mask = if matches!(index, 36 | 47..=49) {
            511
        } else {
            255
        };
        words[index] = (words[index] & !mask) | palette;
    }
    words[20] = (words[20] & !63) | (table / 2);
    words[25] |= 36 << 6;
    words[28] = (words[28] & !(127 << 6)) | (40 << 6);
    words[33] = 0x88276a27;
    words[35] = (words[35] & 0xffff) | (10 << 16) | (9 << 21);
    words
}

#[test]
fn guarded_discard_uses_only_proved_entry_sgprs() {
    for users in [2, 12, 32] {
        let words = discard_users(users, users - 2, users - 1, users - 1);
        let rows = catalog(&words, 4, 0x2002, 0x2002, users)
            .unwrap_or_else(|e| panic!("discard USER_SGPR={users}: {e}"));
        let (key, _) = rows.entries.first_key_value().unwrap();
        assert_eq!(key.users, users);
        let mut text = String::new();
        rows.emit_indirect(&mut text).unwrap();
        assert!(text.contains(&format!(".guard = {}, .guard_value = 0", users)));
        assert!(text.contains(&format!(
            ".image = {{ {}, 0, 4, 0, 8, 2, {}, 0, 8, 5 }}",
            users - 2,
            users - 1
        )));
        assert!(text.contains(&format!(
            ".sampler = {{ {}, 0, 0, 0, 4, 1, {}, 255, 0, 4 }}",
            users - 2,
            users - 1
        )));
    }
}

#[test]
fn guarded_discard_rejects_nonentry_scalar_sources() {
    let users = 12;
    let run = |words: &[u32], count| catalog(words, 4, 0x2002, 0x2002, count).err();
    let words = discard_users(users, users - 2, users - 1, users - 1);
    for (index, mask, shift, value, reason) in [
        (1, 255, 0, 11, "primitive mask"),
        (4, 255, 8, 12, "guard source"),
        (16, 255, 0, 12, "sampler offset source"),
        (18, 255, 0, 12, "image offset source"),
        (20, 63, 0, 6, "descriptor table root"),
        (36, 511, 0, 12, "join overwrite"),
        (45, 255, 0, 12, "scalar source"),
        (47, 511, 0, 12, "scalar source"),
        (48, 511, 0, 12, "scalar source"),
        (49, 511, 0, 12, "scalar source"),
        (50, 255, 0, 12, "scalar source"),
        (52, 255, 0, 12, "scalar source"),
    ] {
        let mut bad = words.clone();
        bad[index] = (bad[index] & !(mask << shift)) | (value << shift);
        assert_eq!(
            run(&bad, users),
            Some(format!("discard {reason}")),
            "{index}"
        );
    }
    let mut clobbered = words.clone();
    clobbered[2] = 0xbe8a047e;
    for (index, reason) in [
        (4, "guard source"),
        (16, "sampler offset source"),
        (18, "image offset source"),
        (20, "descriptor table root"),
    ] {
        assert_eq!(run(&clobbered, users), Some(format!("discard {reason}")));
        clobbered[index] = DISCARD[index];
    }
    for users in [1, 33] {
        assert_eq!(run(&words, users).as_deref(), Some("discard USER_SGPR"));
    }
}

#[test]
fn guarded_discard_pixel_witness() {
    let mut rows = Catalog::default();
    for users in [8, 12] {
        let words = discard_users(users, users - 6, users - 2, users - 3);
        rows.entries
            .extend(catalog(&words, 4, 0x2002, 0x2002, users).unwrap().entries);
    }
    if let Some(path) = std::env::var_os("RELIFT_DISCARD_USERS_FIXTURE") {
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        rows.emit_indirect(&mut text).unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
}

#[test]
fn guarded_discard_tracks_independent_descriptor_displacements() {
    let mut words = DISCARD.to_vec();
    words[17] = 127;
    words[21] |= 32;
    words[26] |= 16;
    words[29] |= 64;
    let rows = catalog(&words, 4, 0x2002, 0x2002, 6).unwrap();
    let mut text = String::new();
    rows.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".image = { 0, 32, 4, 64, 8, 2, 5, 0, 8, 5 }"));
    assert!(text.contains(".sampler = { 0, 32, 0, 16, 4, 1, 5, 127, 0, 4 }"));
}

#[test]
fn guarded_discard_requires_exact_launch_state() {
    for (ena, addr, reason) in [
        (2, 2, "discard launch"),
        (2, 0x2002, "PS input enable or depth export"),
        (0x2002, 2, "PS input enable or depth export"),
        (0x2003, 0x2003, "discard launch"),
    ] {
        assert_eq!(
            catalog(DISCARD, 4, ena, addr, 6).err().as_deref(),
            Some(reason)
        );
    }
    for (users, colour, mode) in [(6, 9, 0xc0000), (6, 4, 0xc1000)] {
        assert_eq!(
            catalog_mode(DISCARD, colour, 0x2002, 0x2002, users, mode)
                .err()
                .as_deref(),
            Some("guarded quad launch")
        );
    }
    assert_eq!(
        catalog_bary(DISCARD, 4, 0x2002, 0x2002, 6, 0xc0000, 1)
            .err()
            .as_deref(),
        Some("SPI_BARYC_CNTL PERSP_CENTER_CNTL")
    );
}

#[test]
fn guarded_discard_rejects_misbound_channels_and_masks() {
    let run = |words: &[u32]| catalog(words, 4, 0x2002, 0x2002, 6).err();
    for (index, replacement, rule) in [
        (7, 0x7e1202f2, "default"),
        (8, 0x7e1002f2, "default"),
        (12, 0xbf800000, "default"),
        (13, 0xbf840017, "guard"),
        (15, 0x02051302, "ancillary BFE"),
        (18, 0x906b8905, "descriptor"),
        (21, 0xfa000001, "descriptor"),
        (23, 0x06868c80, "SDWA"),
        (23, 0x00868c81, "SDWA"),
        (24, 0xbf8cc17f, "descriptor wait"),
        (26, 0xd6000000, "descriptor"),
        (29, 0xd4000000, "descriptor"),
        (30, 0xbeea2d0e, "quad mask"),
        (31, 0x8f6a8c6b, "quad mask"),
        (32, 0xbf8cc17f, "descriptor wait"),
        (33, 0x88026a02, "sampler OR"),
        (35, 0x00070804, "sample"),
        (36, 0x7e102804, "join overwrite"),
        (39, 0xbf8c3f71, "VM wait"),
        (40, 0x1018150c, "sample use"),
        (41, 0x7c04186a, "ordered compare"),
        (42, 0x8aa2206a, "saved mask"),
        (43, 0xbf85003a, "SCC branch"),
        (43, 0xbf84003b, "SCC branch"),
        (44, 0xbefe0a20, "live expansion"),
        (47, 0x7e1a2502, "scalar source"),
        (55, 0xbea203ff, "live restore"),
        (55, 0xbea303ff, "live restore"),
        (57, 0x85808022, "mask select"),
        (58, 0x42201a00, "arithmetic"),
        (58, 0x42201a01, "arithmetic"),
        (91, 0x00021d11, "mask select"),
        (98, 0xbefe0420, "live restore"),
        (103, 0xf8001801, "empty tail"),
    ] {
        let mut words = DISCARD.to_vec();
        words[index] = replacement;
        assert_eq!(run(&words), Some(format!("discard {rule}")), "word {index}");
    }
    let mut words = DISCARD.to_vec();
    words[58..60].copy_from_slice(&DISCARD[34..36]);
    assert_eq!(run(&words).as_deref(), Some("discard arithmetic"));
    let mut words = DISCARD.to_vec();
    words.swap(39, 40);
    assert_eq!(run(&words).as_deref(), Some("discard VM wait"));
    let mut words = DISCARD.to_vec();
    words.insert(43, 0xbf0b8a04);
    assert_eq!(run(&words).as_deref(), Some("discard schedule"));
}

fn packed_indices() -> Vec<u32> {
    let mut w = WALK.to_vec();
    w[14] = 0x906a8805;
    w[16] = 0xfa000000;
    w[18] = 0x876bff05;
    w[19] = 255;
    w[21] = 0xf42c060a;
    w[22] = 0xd4000000;
    w[27] = 0xf4280008;
    w[28] = 0xd6000000;
    w
}

#[test]
fn packed_descriptor_indices_use_their_own_table_halves() {
    let packed = packed_indices();
    let a = catalog(WALK, 4, 2, 2, 6).unwrap();
    let b = catalog(&packed, 4, 2, 2, 6).unwrap();
    assert_eq!(a.entries.values().next(), b.entries.values().next());
    let mut text = String::new();
    b.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".image = { 0, 0, 4, 0, 8, 2, 5, 0, 8, 5 }"));
    assert!(text.contains(".sampler = { 0, 0, 0, 0, 4, 1, 5, 255, 0, 4 }"));
}

fn arithmetic_quad() -> Vec<u32> {
    let mut words = QUAD.to_vec();
    words[13] = 0x0a090807;
    words.splice(
        11..11,
        [
            0x100e0d05, 0x06100d05, 0x3e0e0d05, 0x42100c01, 0x3f000123, 0xd5410008, 0x03ca0cf0,
            0xd5540008, 0x04160cf0, 0xd5570009, 0x03fe0cf0, 0x3f000123, 0x7e122203, 0x7e122403,
            0x7e122603, 0x7e122803, 0xbf0b8100, 0x8580807e, 0xd501000a, 0x00020d05, 0x85ea807e,
            0x02140d05, 0x100e0cf0, 0x100e0cff, 0x3f000123, 0x42100cf2, 0x3f000123,
        ],
    );
    words
}

#[test]
fn pixel_arithmetic_checks_sources_masks_and_modifiers() {
    let words = arithmetic_quad();
    assert_eq!(compile(&words), Ok(1));
    for (at, replacement) in [
        (11, 0x100e0d07),
        (13, 0x3e180d05),
        (14, 0x42100c04),
        (16, 0xd5418008),
        (17, 0x23ca0cf0),
        (18, 0xd5540108),
        (21, 0x0bfe0cf0),
        (23, 0x7e122204),
        (27, 0xbf0b8105),
        (28, 0x8580817e),
        (28, 0x85808000),
        (28, 0x8581807e),
        (28, 0x8582807e),
        (30, 0x000a0d05),
        (31, 0x8582807e),
        (32, 0x02140d0b),
        (36, 0x42100c01),
    ] {
        let mut bad = words.clone();
        bad[at] = replacement;
        assert!(compile(&bad).is_err(), "word {at}");
    }
    let mut missing = words;
    missing.remove(27);
    assert!(compile(&missing).is_err());
}

const SDWA: [u32; 8] = [
    0x060e0cf9, 0x26260605, 0x10100cf9, 0x06160605, 0x10120cf9, 0x0606c605, 0x10140cf9, 0x06062605,
];

fn sdwa_quad() -> Vec<u32> {
    let mut words = QUAD.to_vec();
    words[13] = 0x05090807;
    words.splice(11..11, SDWA[..6].iter().copied());
    words
}

#[test]
fn pixel_quad_sdwa_requires_full_width_defined_operands() {
    let words = sdwa_quad();
    assert_eq!(compile(&words), Ok(1));
    for (at, bit) in [
        (12, 8),
        (12, 11),
        (12, 13),
        (12, 16),
        (12, 19),
        (12, 20),
        (12, 21),
        (12, 22),
        (12, 23),
        (12, 24),
        (12, 27),
        (12, 28),
        (12, 29),
        (12, 30),
        (12, 31),
        (14, 20),
        (16, 14),
    ] {
        let mut bad = words.clone();
        bad[at] ^= 1 << bit;
        assert_eq!(refusal(&bad, 4), "pixel quad SDWA modifiers");
    }
    let mut bad = words.clone();
    bad.splice(11..11, SDWA[6..].iter().copied());
    let mut modules = Vec::new();
    for mode in [0xc0000, 0x2c0000] {
        let rows = catalog_mode(&bad, 9, 2, 2, 4, mode).unwrap();
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!((key.mode, key.requirements), (mode, 2304 | 8192));
        modules.push(spv.clone());
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        assert!(text.contains(&format!(".dx10_clamp_key = {}", 1 + (mode >> 21))));
    }
    assert_ne!(modules[0], modules[1]);
    let old = catalog(&words, 9, 2, 2, 4).unwrap();
    let other = catalog_mode(&words, 9, 2, 2, 4, 0x2c0000).unwrap();
    assert!(old.entries == other.entries);
    let mut bad = words;
    bad[12] ^= 16;
    assert_eq!(refusal(&bad, 4), "pixel undefined VGPR on incoming edge");
}

fn rounding_fixture(mrt: bool) -> Catalog {
    let mut code = Vec::new();
    let users = if mrt { 8 } else { 4 };
    for index in 0..users {
        code.push(0x7e000200 | (index << 17) | index);
    }
    if mrt {
        code.extend([
            0xf800140f, 0x0100, 0xf800041f, 0x0302, 0xf800042f, 0x0504, 0xf8000c3f, 0x0706,
        ]);
    } else {
        code.extend([0xf800180f, 0x03020100]);
    }
    code.push(0xbf810000);
    catalog(&code, if mrt { 0x4444 } else { 9 }, 0, 0, users).unwrap()
}

#[test]
fn packed_color_exports_follow_each_live_nibble() {
    for count in 2..=8 {
        let mut code = vec![0x7e0002ff, 0x78007800, 0x30020081];
        let mut format = 0;
        for target in 0..count {
            format |= 4 << (4 * target);
            let vm = u32::from(target == 0) << 12;
            let done = u32::from(target + 1 == count) << 11;
            code.extend([0xf800040f | (target << 4) | vm | done, 0x0100]);
        }
        code.push(0xbf810000);
        let build =
            |words: &[u32], fmt| catalog_inputs(words, fmt, [2, 2, 10, 0x2c0000, 1 << 24, 0]);
        let rows = build(&code, format).unwrap();
        let (row, (_, module)) = rows.entries.first_key_value().unwrap();
        assert_eq!(row.requirements, 4 | 512);
        if count == 3 {
            let mut data = String::new();
            rows.emit(&mut data).unwrap();
            assert_eq!(
                data,
                include_str!("../../../../../../runtime/guests/orbis/tests/triple_half.inc")
            );
        }
        for location in 0..count {
            assert!(
                module
                    .windows(4)
                    .any(|w| w[0] == 0x40047 && w[2..] == [30, location])
            );
        }
        for (index, flip) in [
            (2, 1 << 10),
            (3, 1 << 12),
            (3, 1 << 11),
            (5, 16),
            (5, 1),
            (6, 2),
        ] {
            let mut bad = code.clone();
            bad[index] ^= flip;
            assert!(build(&bad, format).is_err(), "{index} {flip}");
        }
        assert!(build(&code, format & !0xf0).is_err());
        assert!(build(&code, format | 0x20).is_err());
    }
}

#[test]
fn pixel_unorm8_mask_is_unique_and_off_by_default() {
    for mrt in [false, true] {
        let rows = rounding_fixture(mrt);
        let (_, (_, words)) = rows.entries.first_key_value().unwrap();
        let ids: Vec<_> = words
            .windows(4)
            .filter(|w| w[0] == (4 << 16 | 71) && w[2..] == [1, 0x554e])
            .map(|w| w[1])
            .collect();
        assert_eq!(ids.len(), 1);
        assert!(
            words
                .windows(4)
                .any(|w| w[0] == (4 << 16 | 50) && w[2..] == [ids[0], 0])
        );
    }
}

const SCHEDULED: [u32; 15] = [
    0xbfa00001, 0xbefc0304, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xbf070080, 0xbf840002,
    0x5e080702, 0xbf820001, 0x5e080503, 0x5e0a0503, 0xf8001c0f, 0x0504, 0xbf810000,
];

#[test]
fn perspective_mask_after_entry_hints() {
    let body = [
        0xbefc0304, 0xc8080000, 0xc8090001, 0xc80c0100, 0xc80d0101, 0xf8001803, 0x0302, 0xbf810000,
    ];
    let reference = catalog(&body, 2, 2, 2, 4).unwrap();
    let (key, (_, expected)) = reference.entries.first_key_value().unwrap();
    for prefix in [&[0xbfa00001][..], &[0xbf800000, 0xbfa00001]] {
        let words = [prefix, &body].concat();
        let admitted = catalog(&words, 2, 2, 2, 4).unwrap();
        let (hinted, (_, spv)) = admitted.entries.first_key_value().unwrap();
        assert_eq!(hinted.code, words);
        assert_eq!(hinted.requirements, key.requirements);
        assert_eq!(spv, expected);
        assert!(catalog(&words, 2, 2, 2, 3).is_err());
        assert!(catalog_mode(&words, 2, 2, 2, 4, 0).is_err());
    }
    for op in [0xbe840380, 0xbefc0303, 0xbefe0380] {
        assert!(catalog(&[&[op][..], &body].concat(), 2, 2, 2, 4).is_err());
    }
}

#[test]
fn scheduled_center_and_branched_half_export() {
    assert_eq!(launch(&SCHEDULED, 4, 2, 2), Ok(1));
    assert_eq!(launch(&SCHEDULED[1..], 4, 2, 2), Ok(1));
    let mut direct = SCHEDULED;
    direct[0..6].copy_from_slice(&[
        0xbf800000, 0xbf800000, 0x7e040201, 0x7e060202, 0xbf800000, 0xbf800000,
    ]);
    assert_eq!(launch(&direct, 4, 2, 2), Ok(1));
}

#[test]
fn scheduled_center_provenance_and_masks() {
    for (index, word, reason) in [
        (2, 0xbf800000, "pixel P2 without matching P1"),
        (4, 0xc8090101, "pixel P2 attribute mismatch"),
        (4, 0xc8090401, "pixel P2 attribute mismatch"),
        (1, 0xbefc0303, "pixel M0 primitive source"),
        (1, 0xbf800000, "pixel interpolation without primitive mask"),
        (3, 0x7e06027c, "pixel raw M0 read"),
        (10, 0xbf800000, "pixel undefined VGPR on incoming edge"),
        (10, 0x7e080202, "pixel export requires PKRTZ pairs"),
        (2, 0xc8000000, "pixel interpolation overwrites center I/J"),
    ] {
        let mut bad = SCHEDULED;
        bad[index] = word;
        assert_eq!(launch(&bad, 4, 2, 2).unwrap_err(), reason, "{index}");
    }
    assert!(launch(&SCHEDULED, 4, 0x2002, 0x2002).is_ok());
    for (ena, addr, reason) in [
        (3, 2, "PS input enable or depth export"),
        (2, 3, "PS input enable or depth export"),
        (3, 3, "PS requires one center parameter"),
        (0x2000, 0x2002, "PS input enable or depth export"),
    ] {
        assert_eq!(launch(&SCHEDULED, 4, ena, addr).unwrap_err(), reason);
    }
}
const GUARDED: [u32; 27] = [
    0xbf070280, 0xbf840018, 0xf40c0400, 0xfa000020, 0xbf8cc07f, 0x876a8f02, 0x8f6a846a, 0xf428080a,
    0xd4000010, 0x906b8402, 0x8f6a856b, 0xf42c0608, 0xd4000010, 0xbf8cc07f, 0xbea4047e, 0xbefe0a7e,
    0x100c040c, 0x100e060d, 0xf0800f08, 0x1060806, 0xbf8c3f70, 0xbefe0424, 0x5e001308, 0x5e02170a,
    0xf8001c0f, 0xffff0100, 0xbf810000,
];

#[test]
fn pixel_scalar_overwrites_stop_before_entry_reads() {
    for (word, stop) in [
        (0xbe840380, "pixel primitive mask overwritten"),
        (0xbe800380, "pixel user SGPR overwritten"),
    ] {
        let mut bad = SCHEDULED;
        bad[0] = word;
        assert_eq!(refusal(&bad, 4), stop);
    }
}

fn size_query(height: bool) -> Vec<u32> {
    let mut words = CENTER_SAMPLE.to_vec();
    words[2] += 7;
    words[21] = 0x01060c02;
    words.splice(
        22..22,
        [
            0xbf8c3f71,
            if height { 0x7e160b09 } else { 0x7e100b09 },
            if height { 0x7e100b0a } else { 0x7e140b0a },
        ],
    );
    words.splice(20..20, [0x7e120280, 0xf0380308, 0x00060909, 0xbf8cc07f]);
    words
}

#[test]
fn pixel_size_waits_for_the_older_load_before_converting() {
    for height in [false, true] {
        let words = size_query(height);
        let rows = catalog(&words, 4, 2, 2, 6).unwrap();
        let (_, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(spv.iter().filter(|&&w| w == (5 << 16 | 103)).count(), 1);
        for (i, v, why) in [
            (26, 0xbf8c3f72, "pixel size wait"),
            (25, 0x01060c08, "pixel size sample alias"),
            (25, 0x01060a02, "pixel size sample alias"),
            (22, 0x00050909, "pixel size resource"),
            (20, 0x7e120281, "pixel size LOD"),
            (21, 0xf0380108, "pixel size controls"),
            (22, 0x0006ffff, "pixel size destination"),
            (27, 0x7e100d09, "pixel size signed conversion"),
        ] {
            let mut bad = words.clone();
            bad[i] = v;
            assert_eq!(catalog(&bad, 4, 2, 2, 6).err().unwrap(), why);
        }
        let mut extra = words;
        extra[2] += 2;
        extra.splice(24..24, [0xf0380308, 0x00060909]);
        assert_eq!(
            catalog(&extra, 4, 2, 2, 6).err().unwrap(),
            "pixel size operation order"
        );
    }
}

fn layered_sample_program(mask: u32, gain: f32) -> Vec<u32> {
    let load = |op: u32, dst: u32, base: u32, off: u32| {
        [
            0xf400_0000 | op << 18 | dst << 6 | (base / 2),
            125 << 25 | off,
        ]
    };
    let mov = |dst: u32, src: u32| 0xbe80_0300 | dst << 16 | src;
    let unary = |op: u32, dst: u32, src: u32| 0x7e00_0000 | dst << 17 | op << 9 | src;
    let binary = |op: u32, dst: u32, a: u32, b: u32| op << 25 | dst << 17 | b << 9 | a;
    let interp =
        |d: u32, a: u32, c: u32, p: u32| 0xc800_0000 | d << 18 | p << 16 | a << 10 | c << 8 | p;
    let mut code = vec![0xbfa0_0001];
    code.extend(load(3, 8, 2, 8));
    code.push(0xbf8c_c07f);
    code.extend(load(0, 107, 8, 0));
    code.extend([mov(124, 5), mov(5, 15)]);
    code.extend(load(1, 6, 2, 40));
    code.extend([0x8f6a_8404, mov(4, 14)]);
    code.extend(load(2, 16, 0, 0));
    code.extend([mov(0, 10), mov(1, 11), 0xbf8c_c07f]);
    code.extend([0xf428_0208, 106 << 25]);
    code.extend(load(3, 24, 2, 48));
    code.extend([mov(2, 12), mov(3, 13), 0xbe94_047e, 0xbefe_0a7e]);
    code.extend([unary(8, 4, 107), unary(8, 5, 258), unary(8, 6, 259)]);
    code.extend([interp(2, 1, 0, 0), interp(3, 1, 1, 0)]);
    code.extend([
        binary(27, 7, 159, 4),
        binary(27, 5, 191, 5),
        binary(27, 6, 191, 6),
    ]);
    code.extend([interp(2, 1, 0, 1), interp(3, 1, 1, 1), interp(0, 0, 3, 0)]);
    code.extend([0xf000_0128, 0x605, 0xbf8c_c07f, 0xf080_0f08, 0x0046_0202]);
    code.extend([interp(0, 0, 3, 1), 0xbf8c_3f71]);
    code.extend([0xd541_0001, 244 | 262 << 9 | 243 << 18, 0xbf8c_3f70]);
    code.extend([binary(8, 0, 261, 0), binary(3, 5, 249, 1), 0x3686_06f2]);
    code.extend([0xd54a_0001, 255 | 242 << 9 | 257 << 18, mask]);
    code.extend([unary(51, 5, 261), 0xd51f_0001, 257 | 261 << 9 | 2 << 29]);
    for dst in [2, 3, 4, 0] {
        code.extend([binary(32, dst, 257, dst), gain.to_bits()]);
    }
    code.extend([binary(47, 1, 258, 3), binary(47, 0, 260, 0)]);
    code.extend([0xbefe_0414, 0xf800_1c0f, 1, 0xbf81_0000]);
    code
}

#[test]
fn layered_sample_refuses_unproved_inputs() {
    let p = layered_sample_program(0x7fff_ffff, 0.25);
    let launch = [0x302, 0x302, 5, 0x2c0000, 1 << 24, 2];
    let mut lane = p.clone();
    let wqm = p.iter().position(|&word| word == 0xbefe_0a7e).unwrap();
    lane.insert(wqm + 1, 0x7e14_0502);
    assert!(catalog_inputs(&lane, 4, launch).is_err());
    for (k, bad) in [
        (0, 2),
        (1, 0x102),
        (2, 4),
        (3, 0xc0000),
        (3, 0xac0000),
        (3, 0x2f0000),
        (4, 0),
        (5, 1),
        (5, 0x8002),
    ] {
        let mut regs = launch;
        regs[k] = bad;
        assert!(catalog_inputs(&p, 4, regs).is_err(), "launch {k}={bad}");
    }
    for (word, flips) in [
        (0xfa00_0008, 4u32),
        (0xfa00_0028, 8),
        (0xfa00_0030, 16),
        (0xbefc_0305, 1),
        (0xbe94_047e, 2),
        (0xbefe_0a7e, 2),
        (0x8f6a_8404, 1 << 8),
        (0x7e08_106b, 1),
        (0x7e0a_1102, 1),
        (0x7e0c_1103, 2),
        (0xc808_0400, 0x501),
        (0xc80d_0501, 0x501),
        (0xc800_0300, 0x501),
        (0x360e_089f, 1),
        (0x360a_0abf, 1),
        (0x360c_0cbf, 1),
        (0xf000_0128, 0x83ff_fff8),
        (0x0000_0605, 0x8001_0101),
        (0xf080_0f08, 0x83ff_fff8),
        (0x0046_0202, 0x8021_0101),
        (0xbf8c_3f71, 2),
        (0x3686_06f2, 0x3181_0101),
        (0x7e0a_6705, 0x101),
        (0x4000_0101, 0x201),
        (0xbefe_0414, 2),
        (0xf800_1c0f, 0x1c11),
    ] {
        let k = p
            .iter()
            .position(|&x| x == word)
            .expect("authored operation");
        for bit in 0..32 {
            if flips & (1u32 << bit) == 0 {
                continue;
            }
            let mut bad = p.clone();
            bad[k] ^= 1 << bit;
            if (word, bit) == (0xf000_0128, 5) {
                assert_eq!(bad[k], 0xf000_0108);
                let rows = sampled_catalog(&bad, 4, launch).expect("2D fetch with split image");
                let plan = rows.pixel_snapshots.values().next().unwrap();
                assert_eq!(plan.samples.len(), 2);
                assert_eq!(plan.samples[0][1], u32::MAX);
                assert_eq!(plan.samples[1], [19, 15]);
                assert!(sampled_opcode(&rows, 95) && sampled_opcode(&rows, 87));
                let mut recipe = String::new();
                rows.emit_indirect(&mut recipe).unwrap();
                assert_eq!(recipe.matches(".dimension = 1,").count(), 2);
                assert!(recipe.contains(".image_ids = &(const uint32_t[8]){ 35u, 36u, 37u, 38u, 39u, 40u, 42u, 43u }, .dimension = 1, .inline_sampler = { 4294967295u }"));
                bad[k + 1] = 0x0000_0685;
                let why = sampled_catalog(&bad, 4, launch)
                    .err()
                    .expect("undefined v133");
                assert!(why.contains("image undefined helper input"), "{why}");
                continue;
            }
            assert!(
                catalog_inputs(&bad, 4, launch).is_err(),
                "operation {k} bit {bit}"
            );
        }
    }
}

#[test]
fn layered_sample_snapshot() {
    let words = layered_sample_program(0x7fff_ffff, 0.125);
    let c = catalog_inputs(&words, 4, [0x302, 0x302, 5, 0x2c0000, 1 << 24, 2]).unwrap();
    let mut paths = String::new();
    c.emit_indirect(&mut paths).unwrap();
    assert!(paths.contains(".version = 5"));
    let mut rows = String::new();
    c.emit(&mut rows).unwrap();
    rows.push_str(&paths);
    assert_eq!(
        rows,
        include_str!("../../../../../../runtime/guests/orbis/tests/layered_sampler_spv.inc")
    );
    let (_, (_, shader)) = c.entries.first_key_value().unwrap();
    for binding in [3, 4] {
        assert!(
            shader
                .windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [33, binding])
        );
    }
}

fn indexed_sampler_pixels(alpha: bool) -> Vec<u32> {
    let mut p = vec![
        0xbfa00002, 0xbefc0305, 0x8f6a8404, 0xf4080100, 0xfa000000, 0xbf8cc07f, 0xf4280202,
        0xd4000000, 0xf40c0301, 0xfa000008, 0xbeea047e, 0xbefe0a7e,
    ];
    for (d, a) in [(8, 4), (9, 5), (10, 3), (11, 2), (12, 0), (13, 1)] {
        if !alpha && a < 3 {
            continue;
        }
        let w = 0xc8000000 | d << 18 | a << 8;
        p.extend([w, w | 0x10001]);
    }
    p.push(0xbf8cc07f);
    if alpha {
        p.extend([
            0xf0800808, 0x00430208, 0x5e001b0c, 0xbf8c3f70, 0x10021502, 0x5e02030b,
        ]);
    } else {
        p.extend([
            0xf0800f08, 0x00430008, 0xbf8c3f70, 0x10061503, 0x5e000300, 0x5e020702,
        ]);
    }
    p.extend([0xbefe046a, 0xf8001c0f, 0x00000100, 0xbf810000]);
    p
}

fn indexed_mac_pixels(extra: bool, clamp: Option<bool>) -> Vec<u32> {
    let mut p = indexed_sampler_pixels(false)[..12].to_vec();
    for a in 0..if extra { 20u32 } else { 16 } {
        if a == 7 || (8..12).contains(&a) {
            continue;
        }
        let w = 0xc8000000 | (8 + a) << 18 | a << 8;
        p.extend([w, w | 0x10001]);
    }
    p.extend([0xbf8cc07f, 0xf0800f08, 0x0043000c, 0xbf8c3f70]);
    p.push(0x1000_0000 | 14 << 17 | 14 << 9 | 270);
    if extra {
        p.push(0x1000_0000 | 14 << 17 | 24 << 9 | 270);
    }
    for n in 0..4 {
        let rhs = if extra { 24 + n } else { 20 + n };
        match clamp {
            Some(clamp) => p.extend([
                0xd51f_0000 | u32::from(clamp) << 15 | n,
                (256 + rhs) << 9 | (264 + n),
            ]),
            None => p.push(0x3e00_0000 | n << 17 | rhs << 9 | (264 + n)),
        }
    }
    p.extend([
        0x5e000300, 0x5e020702, 0xbefe046a, 0xf8001c0f, 0x00000100, 0xbf810000,
    ]);
    p
}

fn stored_dx10_unit_clamps(shader: &[u32]) -> usize {
    let mut instructions = Vec::new();
    let mut words = &shader[5..];
    while let Some(&header) = words.first() {
        let (inst, rest) = words.split_at((header >> 16) as usize);
        instructions.push(inst);
        words = rest;
    }
    let args = |id, op| {
        instructions.iter().find_map(|inst| match *inst {
            [head, _, result, operands @ ..] if *head as u16 == op && *result == id => {
                Some(operands)
            }
            _ => None,
        })
    };
    let constant = |id, bits| args(id, 43) == Some(&[bits]);
    let greater_than = |id, value, threshold| matches!(args(id, 172), Some(&[tested, limit]) if tested == value && constant(limit, threshold));
    instructions.iter().filter(|inst| {
        let [header, _, result] = **inst else { return false; };
        if *header != 0x0003_003e { return false; }
        let Some(&[nan, zero, clamped]) = args(*result, 169) else { return false; };
        let Some(&[negative, lower, upper]) = args(clamped, 169) else { return false; };
        let Some(&[above, one, sum]) = args(upper, 169) else { return false; };
        let Some(&[magnitude, inf]) = args(nan, 172) else { return false; };
        matches!(args(magnitude, 199), Some(&[value, signless]) if value == sum && constant(signless, 0x7fff_ffff))
            && constant(inf, 0x7f80_0000)
            && constant(zero, 0)
            && constant(lower, 0)
            && constant(one, 0x3f80_0000)
            && greater_than(negative, sum, 0x7fff_ffff)
            && greater_than(above, sum, 0x3f80_0000)
    }).count()
}

#[test]
fn indexed_mac_channels() {
    for (extra, declared, mask) in [(false, 4, 0xf07f), (true, 5, 0xff07f)] {
        for clamp in [Some(true), Some(false), None] {
            let words = indexed_mac_pixels(extra, clamp);
            let c = catalog_inputs(&words, 4, [2, 2, 5, 0x2c0000, 1 << 24, declared]).unwrap();
            let (key, (_, shader)) = c.entries.first_key_value().unwrap();
            assert_eq!(key.mode & (1 << 21), 1 << 21);
            assert_eq!(
                stored_dx10_unit_clamps(shader),
                if clamp == Some(true) { 4 } else { 0 }
            );
            let mut rows = String::new();
            c.emit(&mut rows).unwrap();
            assert!(rows.contains(&format!(".param_channels = {{ {mask}u,")));
        }
    }
}

#[test]
fn indexed_mac_rejects_swapped_sample_coordinates() {
    let mut words = indexed_mac_pixels(true, Some(true));
    for word in &mut words {
        if *word & 0xfc00_0000 == 0xc800_0000 && matches!(*word >> 8 & 255, 4 | 5) {
            *word ^= 1 << 8;
        }
    }
    assert_eq!(
        catalog_inputs(&words, 4, [2, 2, 5, 0x2c0000, 1 << 24, 5])
            .err()
            .as_deref(),
        Some("pixel inline sampler PARAM1.xy coordinates or result")
    );
}

#[test]
fn indexed_mac_requires_ready_operands() {
    let words = indexed_mac_pixels(false, Some(false));
    let mac = words.iter().position(|w| *w == 0xd51f_0000).unwrap();
    let refusal = |words: &[u32]| {
        catalog_inputs(words, 4, [2, 2, 5, 0x2c0000, 1 << 24, 4])
            .err()
            .unwrap()
    };
    for (word, mutation) in [
        (mac, words[mac] | 255),
        (mac + 1, words[mac + 1] | 255),
        (mac + 1, words[mac + 1] | 255 << 9),
    ] {
        let mut mutated = words.clone();
        mutated[word] = mutation;
        assert!(refusal(&mutated).contains("undefined VGPR"));
    }
    let mut pending = words.clone();
    let wait = pending.iter().position(|w| *w == 0xbf8c3f70).unwrap();
    pending.remove(wait);
    assert_eq!(refusal(&pending), "pixel sample not ready");
    let mut modifiers = words.clone();
    modifiers[mac] |= 1 << 11;
    assert_eq!(refusal(&modifiers), "pixel inline sampler MAC modifiers");
}

fn indexed_dual_pixels(high_first: bool) -> Vec<u32> {
    let mut p = indexed_sampler_pixels(false)[..12].to_vec();
    p[8] = 0xf4100301;
    for a in 0..8u32 {
        let w = 0xc8000000 | (8 + a) << 18 | a << 8;
        p.extend([w, w | 0x10001]);
    }
    let mut samples = [[0xf0800808, 0x00450408], [0xf0800f08, 0x0043000c]];
    if !high_first {
        samples.swap(0, 1);
    }
    p.push(0xbf8cc07f);
    p.extend(samples.into_iter().flatten());
    p.extend([
        0xbf8c3f70, 0x10060903, 0x10041502, 0x5e000300, 0x5e020702, 0xbefe046a, 0xf8001c0f,
        0x00000100, 0xbf810000,
    ]);
    p
}

#[test]
fn indexed_dual_channels() {
    let mut catalog = indexed_sampler_catalog(&indexed_dual_pixels(true)).unwrap();
    let mut forward = indexed_sampler_catalog(&indexed_dual_pixels(false)).unwrap();
    catalog.entries.append(&mut forward.entries);
    let mut graphics = String::new();
    catalog.emit(&mut graphics).unwrap();
    assert!(graphics.contains(".param_channels = { 255u,"));
    let mut indirect = String::new();
    catalog.emit_indirect(&mut indirect).unwrap();
    assert!(indirect.contains(".version = 6"));
    assert!(indirect.contains(".image_byte_offset = 8, .image_halves = { 1, 0 }"));
    assert!(indirect.contains(".image_byte_offset = 8, .image_halves = { 0, 1 }"));
    graphics.push_str(&indirect);
    assert_eq!(
        graphics,
        include_str!("../../../../../../runtime/guests/orbis/tests/indexed_pair_spv.inc")
    );
    let (_, (_, spv)) = catalog.entries.first_key_value().unwrap();
    for binding in [3, 4] {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [33, binding])
        );
    }
}

#[test]
fn indexed_dual_rejects_unproved_descriptor_use_and_waits() {
    let words = indexed_dual_pixels(true);
    for (from, to) in [
        (0x00450408, 0x00440408),
        (0x00450408, 0x00430408),
        (0x00450408, 0x00650408),
        (0x0043000c, 0x0043040c),
        (0xbf8c3f70, 0xbf8c3f71),
    ] {
        let mut bad = words.clone();
        let op = bad.iter_mut().find(|w| **w == from).unwrap();
        *op = to;
        sampled_mutations::check(&format!("dual-{to:08x}"), indexed_sampler_catalog(&bad));
    }
    for y in [0, 5] {
        let mut bad = words.clone();
        bad[12] = (bad[12] & !0x700) | 0x100;
        bad[13] = (bad[13] & !0x700) | 0x100;
        bad[14] = (bad[14] & !0x700) | y << 8;
        bad[15] = (bad[15] & !0x700) | y << 8;
        sampled_mutations::check(&format!("coord-{y}"), indexed_sampler_catalog(&bad));
    }
    let mut early = words.clone();
    let second_wait = early
        .iter_mut()
        .filter(|w| **w == 0xbf8cc07f)
        .nth(1)
        .unwrap();
    *second_wait = 0xbf8cc17f;
    sampled_mutations::check("dual-lgkm", indexed_sampler_catalog(&early));
}

fn indexed_sampler_catalog(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 4, [2, 2, 5, 0x2c0000, 1 << 24, 2])
}

#[test]
fn indexed_sampler_requires_proven_scalar_and_lane_dependencies() {
    let words = indexed_sampler_pixels(false);
    for (i, replacement) in [
        (1, 0xbefc0304),
        (2, 0x8f6a8304),
        (2, 0x8f6a8403),
        (3, 0xf4080101),
        (4, 0xfa000004),
        (5, 0xbf8cc17f),
        (6, 0xf4280200),
        (7, 0xd6000000),
        (8, 0xf40c0300),
        (9, 0xfa00000c),
        (10, 0xbe8e047e),
        (11, 0xbf800000),
        (13, 0xc8210301),
        (18, 0xbf8cc17f),
        (19, 0xf0800708),
        (20, 0x00430009),
        (20, 0x00230008),
        (21, 0xbf8c3f71),
        (25, 0xbefe040e),
    ] {
        let mut bad = words.clone();
        bad[i] = replacement;
        sampled_mutations::check(
            &format!("index-{i}-{replacement:08x}"),
            indexed_sampler_catalog(&bad),
        );
    }
    for (mode, bary) in [(0xc0000, 1 << 24), (0x2c0000, 0)] {
        let rows = catalog_inputs(&words, 4, [2, 2, 5, mode, bary, 2]).unwrap();
        let key = rows.entries.first_key_value().unwrap().0;
        assert_eq!((key.mode, key.inputs), (mode, 2));
        assert_eq!((key.users, key.wave), (5, 64));
        assert_eq!(key.requirements, 0xc012_2592);
        assert_eq!(rows.arithmetic_channels[&key.code], [0x38, 0, 0, 0]);
        let mut text = String::new();
        rows.emit_indirect(&mut text).unwrap();
        rows.emit(&mut text).unwrap();
        assert!(text.contains(".version = 7, .load_count = 1"));
        assert!(text.contains(&format!(".dx10_clamp_key = {}", 1 + (mode >> 21))));
        sampled_mutations::check(if bary == 0 { "bary" } else { "mode" }, Ok(rows));
    }
    let missing = catalog_inputs(&words, 4, [2, 2, 5, 0x2c0000, 1 << 24, 1]);
    sampled_mutations::check("missing", missing);
    let layered = catalog_inputs(&words, 4, [0x302, 0x302, 5, 0x2c0000, 1 << 24, 2]);
    sampled_mutations::check("layered", layered);
    let mut alpha = indexed_sampler_pixels(true);
    let sample = alpha.iter().position(|w| *w == 0xf0800808).unwrap();
    alpha[sample + 4] = 0x10021503;
    sampled_mutations::check("alpha", indexed_sampler_catalog(&alpha));
}

#[test]
fn indexed_sampler_alpha_only() {
    indexed_sampler_catalog(&indexed_sampler_pixels(true)).unwrap();
}

#[test]
fn indexed_sampler_subtract_requires_waited_vector_sources() {
    let mut words = indexed_sampler_pixels(false);
    let at = words.iter().position(|&w| w == 0x10061503).unwrap();
    for sub in [&[0x08061503][..], &[0xd5040003, 0x00021503][..]] {
        words.splice(at..=at, sub.iter().copied());
        let c = indexed_sampler_catalog(&words).expect("indexed sampler subtracts waited VGPRs");
        let (_, (_, spv)) = c.entries.first_key_value().unwrap();
        assert!(spv.contains(&0x00050083));
        let mut pending = words.clone();
        pending.remove(at - 1);
        sampled_mutations::check(
            &format!("pending-{:08x}", sub[0]),
            indexed_sampler_catalog(&pending),
        );
        words.splice(at..at + sub.len(), [0x10061503]);
    }
    for bad in [0x08061404, 0x080615ff] {
        words[at] = bad;
        sampled_mutations::check(&format!("sub-{bad:08x}"), indexed_sampler_catalog(&words));
    }
    words.splice(at..=at, [0xd5048003, 0x00021503]);
    sampled_mutations::check("sub-d5048003", indexed_sampler_catalog(&words));
}

#[test]
fn indexed_sampler_mad_ready_sources() {
    let mut words = indexed_sampler_pixels(false);
    let at = words.iter().position(|&w| w == 0x10061503).unwrap();
    words.splice(at..=at, [0xd5410003, 0x04020503]);
    let rows = indexed_sampler_catalog(&words).expect("indexed MAD after sample wait");
    let (_, (_, shader)) = rows.entries.first_key_value().unwrap();
    assert_eq!(stored_dx10_unit_clamps(shader), 0);
    let mut clamped = words.clone();
    clamped[at] |= 1 << 15;
    let rows = indexed_sampler_catalog(&clamped).unwrap();
    let (_, (_, shader)) = rows.entries.first_key_value().unwrap();
    assert_eq!(stored_dx10_unit_clamps(shader), 1);
    let check = |id: &str, w: &[u32]| sampled_mutations::check(id, indexed_sampler_catalog(w));
    let mut pending = words.clone();
    pending.remove(at - 1);
    check("mad-pending", &pending);
    pending[at] = 0x042a150a;
    check("mad-overwrite", &pending);
    for shift in [0, 9, 18] {
        let mut bad = words.clone();
        bad[at + 1] &= !(511 << shift);
        check(&format!("mad-{shift}-0"), &bad);
        bad[at + 1] |= 280 << shift;
        check(&format!("mad-{shift}-280"), &bad);
    }
    for (k, bit) in [(at, 8), (at, 11), (at + 1, 27), (at + 1, 29)] {
        let mut bad = words.clone();
        bad[k] |= 1 << bit;
        check(&format!("mad-bit-{bit}"), &bad);
    }
    let mut literal = words.clone();
    literal[at + 1] = 0x040204ff;
    literal.insert(at + 2, 0x3f400000);
    check("mad-literal", &literal);
    let mut inline = words.clone();
    inline[at + 1] = 0x040204f2;
    check("mad-inline", &inline);
    let mut dual = indexed_dual_pixels(true);
    let pos = dual.iter().position(|&w| w == 0x10060903).unwrap();
    dual.splice(pos..=pos, [0xd5410003, 0x04020503]);
    check("mad-dual", &dual);
    let mut curve = inline_curve();
    let pos = curve.iter().position(|&w| w == 0x1018050c).unwrap();
    curve.splice(pos..=pos, [0xd541000c, 0x040e050c]);
    sampled_mutations::check("mad-curve", inline_catalog(&curve));
    for dst in [0, 1] {
        let mut early = words.clone();
        early.splice(16..16, [0xd5410000 | dst, 0x04221308]);
        check(&format!("mad-early-{dst}"), &early);
    }
    words.swap(at, at + 2);
    words.swap(at + 1, at + 2);
    check("mad-packed", &words);
}

#[test]
fn indexed_sampler_offset_does_not_select_version() {
    let mut text = String::new();
    super::indirect::Record::indexed(48)
        .emit(&mut text, 0)
        .unwrap();
    assert!(text.contains(".version = 4"));
    assert!(text.contains(".image_byte_offset = 48"));
}

#[test]
fn indexed_sampler_full_colour() {
    let c = indexed_sampler_catalog(&indexed_sampler_pixels(false)).unwrap();
    let mut paths = String::new();
    c.emit_indirect(&mut paths).unwrap();
    assert!(paths.contains(".version = 4"));
    assert!(paths.contains(".sampler_vsharp"));
}

const CENTER_SAMPLE: [u32; 27] = [
    0x7e100203, 0xbf070280, 0xbf840014, 0xf40c0400, 0xfa000020, 0xbf8cc07f, 0x876a8f02, 0x8f6a846a,
    0xf428080a, 0xd4000010, 0x906b8402, 0x8f6a856b, 0xf42c0608, 0xd4000010, 0xbf8cc07f, 0xbefc0306,
    0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xf0800109, 0x01060802, 0xbf8c3f70, 0x5e081108,
    0xf8001c0f, 0xffff0404, 0xbf810000,
];

const INLINE_SAMPLER: [u32; 38] = [
    0xf40c0400, 0xfa000020, 0xbe880480, 0x92099484, 0xbe8a04ff, 0x04000000, 0xb00b0000, 0xbe8803ff,
    0x08000012, 0xbe8e047e, 0xbefe0a7e, 0xbefc0302, 0xc8080000, 0xc8090001, 0xc80c0100, 0xc80d0101,
    0xc8100200, 0xc8110201, 0xc8140300, 0xc8150301, 0xc8180400, 0xc8190401, 0xc81c0500, 0xc81d0501,
    0xbf8cc07f, 0xf0800f08, 0x00440c06, 0xbf8c3f70, 0x1018050c, 0x101a070d, 0x101c090e, 0x101e0b0f,
    0xbefe040e, 0x5e001b0c, 0x5e021f0e, 0xf8001c0f, 0xffff0100, 0xbf810000,
];

fn inline_curve() -> Vec<u32> {
    let mut words = INLINE_SAMPLER[..33].to_vec();
    words[7] = 0xbe8804ff;
    words.push(0xbeea047e);
    for v in 12..15 {
        words.extend([
            0xbe9803ff,
            0x3f000000,
            0x100000ff | (16 << 17) | (v << 9),
            0x3f000000,
            0x7c3800f9 | (v << 9),
            0x06860018,
            0xbf880008,
            0x7e004f00 | (17 << 17) | v,
            0xbe9903ff,
            0x3f800000,
            0x100000ff | (17 << 17) | (17 << 9),
            0x40000000,
            0x7e004b11 | (17 << 17),
            0x42000019 | (v << 17) | (17 << 9),
            0x3e000000,
            0xbefe046a,
        ]);
    }
    words.extend_from_slice(&INLINE_SAMPLER[33..]);
    let literal = words.drain(34..36).collect::<Vec<_>>();
    words.splice(12..12, literal);
    let vcc = words.remove(35);
    let exec = words.remove(34);
    words.insert(29, vcc);
    words.insert(words.len() - 3, exec);
    words
}

#[test]
fn logexp_abi_tracks_the_emitted_pixel_module() {
    let mut curve = inline_catalog(&inline_curve()).unwrap();
    let mut plain = inline_catalog(&INLINE_SAMPLER).unwrap();
    let check = |catalog: &Catalog, uses_table: bool| {
        let mut c = String::new();
        assert_eq!(catalog.emit(&mut c).unwrap(), ("graphics", 1));
        let row = c.lines().find(|s| s.contains(".spv = ps_spv0,")).unwrap();
        assert_eq!(row.contains(".logexp_abi = 1"), uses_table, "{row}");
        assert_eq!(row.matches(".logexp_abi").count(), usize::from(uses_table));
    };
    check(&plain, false);
    check(&curve, true);
    std::mem::swap(
        &mut curve.entries.values_mut().next().unwrap().1,
        &mut plain.entries.values_mut().next().unwrap().1,
    );
    check(&curve, false);
    check(&plain, true);
}

#[test]
fn inline_curve_projects_three_execz_regions() {
    let words = inline_curve();
    let catalog = inline_catalog(&words).unwrap();
    let (variant, (_, spv)) = catalog.entries.first_key_value().unwrap();
    assert!(variant.indirect.is_some());
    assert_eq!(spv.iter().filter(|&&w| w == 0x50057).count(), 1);
    for (k, bad) in [
        (30, 0xbf800000),
        (words.len() - 4, 0xbefe040c),
        (29, 0xbe92047e),
        (39, 0xbf880007),
        (40, 0x7e224f55),
        (48, 0xbefe040e),
    ] {
        let mut changed = words.clone();
        changed[k] = bad;
        assert!(inline_catalog(&changed).is_err(), "mutation {k}");
    }
}

fn plane_pixels() -> Vec<u32> {
    let mut p = vec![
        0xf4100200, 0xfa000018, 0xf40c0600, 0xfa000058, 0xf4041a80, 0xfa000098, 0xbf8cc07f,
        0xf40c0c35, 0xfa000070, 0xf4100e35, 0xfa000000, 0xb0200092, 0x92218c8c, 0xbea204ff,
        0x06500000, 0xbeea047e, 0xbefe0a7e, 0xbf8cc07f, 0xbefc0302,
    ];
    for attr in 0..8 {
        let w = 0xc8000000 | ((attr + 2) << 18) | (attr << 8);
        p.extend([w, w | 0x10001]);
    }
    for k in 0..3 {
        p.extend([
            0xf0800108,
            0x01000006 | ((2 + k * 2) << 16) | ((12 + k) << 8),
        ]);
    }
    p.extend([
        0xbf8c3f72, 0x1018050c, 0xbf8c3f71, 0x101a070d, 0xbf8c3f70, 0x101c090e, 0xbf073080,
        0xbf840006, 0xf40c1200, 0xfa000078, 0xbf8cc07f, 0xf09c0710, 0x01120c0c, 0xbf8c3f70,
        0x5e001b0c, 0x5e020b0e, 0xbefe046a, 0xf8001c0f, 0xffff0100, 0xbf810000,
    ]);
    p
}

#[test]
fn snapshot_three_planes_and_guarded_volume() {
    use relift_gpu_amdgpu::Decode;
    let words = plane_pixels();
    let program = relift_gpu_amdgpu::Isa::Ps5.decode_all(&words).unwrap();
    assert_eq!(
        program
            .iter()
            .filter(|i| i.name() == "IMAGE_SAMPLE_LZ")
            .count(),
        1
    );
    let c = inline_catalog(&words).unwrap();
    let mut common_wait = words.clone();
    let jump = common_wait.iter_mut().find(|w| **w == 0xbf840006).unwrap();
    *jump = 0xbf840005;
    inline_catalog(&common_wait).unwrap();
    let first = words.iter().position(|w| *w == 0xc8140300).unwrap();
    for before in [0x5e001b0c, 0xbf8c3f70] {
        let mut late = words.clone();
        let pair = late.drain(first..first + 2).collect::<Vec<_>>();
        let at = late.iter().rposition(|w| *w == before).unwrap();
        if before == 0xbf8c3f70 {
            *late.iter_mut().find(|w| **w == 0xbf840006).unwrap() = 0xbf840008;
            late.splice(at..at, pair);
            assert!(inline_catalog(&late).is_err());
        } else {
            late.splice(at..at, pair);
            inline_catalog(&late).unwrap();
        }
    }
    let mut paths = String::new();
    c.emit_indirect(&mut paths).unwrap();
    assert!(paths.contains(".version=3"));
    assert!(paths.contains(".guard_sgpr_plus1=49"));
    assert!(paths.contains(".image_sgpr=50,.dimension=2"));
    assert_eq!(paths.matches(".allow_skipped=1").count(), 1);
    assert_eq!(paths.matches(".dimension=1").count(), 3);
}

#[test]
fn plane_guarded_interpolation_is_private_to_its_block() {
    let mut words = plane_pixels();
    let start = words.iter().position(|w| *w == 0xc8200600).unwrap();
    let pair = words.drain(start..start + 2).collect::<Vec<_>>();
    let branch = words.iter().position(|w| *w == 0xbf840006).unwrap();
    let at = words.iter().rposition(|w| *w == 0xbf8c3f70).unwrap();
    words.splice(at..at, pair);
    words[branch] = 0xbf840008;
    inline_catalog(&words).unwrap();
    let mut m0 = words.clone();
    m0.insert(at + 1, 0xbefc0302);
    m0[branch] += 1;
    assert!(inline_catalog(&m0).is_err());
    let mut split = words.clone();
    split[branch] -= 2;
    assert!(inline_catalog(&split).is_err());
    let mut live = words;
    *live.iter_mut().find(|w| **w == 0x5e020b0e).unwrap() = 0x5e02110e;
    assert!(inline_catalog(&live).is_err());
}

#[test]
fn plane_snapshot_requires_readiness() {
    for (needle, replacement) in [
        (0xbf8c3f72, 0xbf8c3f73),
        (0xbf8c3f71, 0xbf8c3f72),
        (0xbf8c3f70, 0xbf8c3f71),
        (0xbeea047e, 0xbf800000),
        (0xbefe0a7e, 0xbf800000),
        (0xbefe046a, 0xbf800000),
        (0xbf8cc07f, 0xbf8cc17f),
        (0xbf840006, 0xbf840003),
        (0x01120c0c, 0x01120cfe),
        (0x1018050c, 0x10180520),
        (0x5e020b0e, 0x5e020b1e),
    ] {
        let mut words = plane_pixels();
        for index in 0..words.len() {
            if words[index] != needle {
                continue;
            }
            words[index] = replacement;
            assert!(inline_catalog(&words).is_err(), "mutation accepted {index}");
            words[index] = needle;
        }
    }
}

fn inline_catalog(words: &[u32]) -> Result<Catalog, String> {
    catalog_inputs(words, 4, [2, 2, 2, 0x22c0042, 1 << 24, 2])
}

const CENTER_INLINE: [u32; 24] = [
    0xbfa00001, 0xbefc0302, 0xbe8a04ff, 0x04500000, 0xb0080012, 0x92098c8c, 0xf40c0400, 0xfa000020,
    0xbeea047e, 0xbefe0a7e, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xbf8cc07f, 0xf0800f08,
    0x00440c02, 0xbf8c3f70, 0xbefe046a, 0x5e001b0c, 0x5e021f0e, 0xf8001c0f, 0xffff0100, 0xbf810000,
];

#[test]
fn center_inline_sampler_needs_only_param0_xy() {
    let run = |words: &[u32]| catalog_inputs(words, 4, [2, 2, 2, 0x22c0042, 1 << 24, 1]);
    let mut four = CENTER_INLINE;
    four[1] = 0xbefc0304;
    four[6] = 0xf40c0001;
    four[16] = 0x00400002;
    four[19] = 0x5e000300;
    four[20] = 0x5e020702;
    four[18..21].rotate_left(1);
    let launch = |p: &[u32]| sampled_catalog(p, 4, [2, 2, 4, 0x22c0042, 0, 1]);
    let mut recipe = String::new();
    launch(&four).unwrap().emit_indirect(&mut recipe).unwrap();
    assert!(recipe.contains(".image = { 2, 32, 0, 0, 8,"));
    let mut overlap = four;
    overlap[16] = 0x00410002;
    let split = launch(&overlap).expect("s4:7 followed by the four sampler words");
    let text = computed_words(&split, [2147483651, 2147483655, 2147483649, 2147483650]);
    assert!(text.contains(".image_ids = &(const uint32_t[8]){ 37u, 38u, 39u, 40u, 2147483651u, 2147483655u, 2147483649u, 2147483650u }, .dimension = 1, .computed_sampler = true"));
    overlap[16] = 0x00430002;
    let why = launch(&overlap).err().expect("undefined s12:19");
    assert!(
        why.contains("pixel snapshot unavailable computed image"),
        "{why}"
    );
    for (index, word) in [(1, 0xbefc0302), (6, 0xf40c0002), (20, 0xbefe0408)] {
        let mut bad = four;
        bad[index] = word;
        assert!(launch(&bad).is_err(), "four-word mutation {index}");
    }
    let c = run(&CENTER_INLINE).unwrap();
    let (row, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(row.requirements, (1 << 31) | 8192 | 1024 | 256 | 16 | 2);
    assert_eq!(spv.iter().filter(|&&w| w == 0x50057).count(), 1);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".param_channels = { 3u, 0u, 0u, 0u }"));
    assert!(text.contains(".version = 2"));
    assert!(text.contains("0x00000012, 0x00fff000, 0x04500000, 0x00000000"));
    for (index, word) in [
        (1, 0xbefc0303),
        (4, 0xbe880301),
        (6, 0xf40c0401),
        (8, 0xbe90047e),
        (11, 0xc80c0400),
        (14, 0xbf800000),
        (16, 0x00440c03),
        (17, 0xbf8c3f71),
        (18, 0xbefe0410),
    ] {
        let mut bad = CENTER_INLINE;
        bad[index] = word;
        if (index, word) == (4, 0xbe880301) {
            let c = run(&bad).expect("s8 copied from user word one");
            computed_words(&c, [2, 2147483654, 2147483649, 2147483650]);
        } else {
            assert!(run(&bad).is_err(), "mutation {index}");
        }
    }
}

#[test]
fn two_parameter_inline_sampler_reads_one_direct_image() {
    let words = INLINE_SAMPLER;
    let c = inline_catalog(&words).unwrap();
    let (row, (_, spv)) = c.entries.first_key_value().unwrap();
    assert!(row.indirect.is_some());
    assert_eq!(spv.iter().filter(|&&word| word == 0x50057).count(), 1);
    let mut remaining = &spv[5..];
    let mut float = None;
    let mut vec2 = None;
    let mut vec2_array = None;
    let mut vec2_ptr = None;
    let mut input = None;
    let mut locations = Vec::new();
    while !remaining.is_empty() {
        let (inst, next) = remaining.split_at((remaining[0] >> 16) as usize);
        match inst[0] as u16 {
            22 if inst[2] == 32 => float = Some(inst[1]),
            23 if Some(inst[2]) == float && inst[3] == 2 => vec2 = Some(inst[1]),
            28 if Some(inst[2]) == vec2 => vec2_array = Some(inst[1]),
            32 if inst[2] == 1 && Some(inst[3]) == vec2_array => vec2_ptr = Some(inst[1]),
            59 if Some(inst[1]) == vec2_ptr => input = Some(inst[2]),
            71 if inst.len() == 4 && inst[2] == 30 && inst[3] == 1 => locations.push(inst[1]),
            _ => {}
        }
        remaining = next;
    }
    assert_eq!(locations.as_slice(), &[input.unwrap()]);
    let mut paths = String::new();
    c.emit_indirect(&mut paths).unwrap();
    assert!(paths.contains(".version = 2"), "{paths}");
    assert!(
        paths.contains("0x08000012, 0x00f00000, 0x04000000, 0x00000000"),
        "{paths}"
    );
    for (index, replacement) in [
        (23, 0xbf800000),
        (26, 0xbf8c3f71),
        (20, 0xc8180600),
        (31, 0x7e1c0280),
    ] {
        let mut bad = words;
        bad[index] = replacement;
        let result = catalog_inputs(&bad, 4, [2, 2, 2, 0x22c0042, 1 << 24, 2]);
        if (index, replacement) == (31, 0x7e1c0280) {
            let zero = result.expect("MOV zeros v14 and preserves waited v15");
            assert_ne!(sampled_words(&zero), spv.as_slice());
            assert!(sampled_opcode(&zero, 87));
            computed_words(&zero, [2147483659, 2147483654, 2147483656, 2147483658]);
        } else {
            assert!(result.is_err(), "{index}");
        }
    }
    if std::env::var_os("RELIFT_TEST_INLINE_SPV").is_some() {
        println!("INLINE_SPV {spv:?}");
    }
}

#[test]
fn inline_sampler_ignores_instruction_prefetch_and_nop() {
    let reference = inline_catalog(&INLINE_SAMPLER).unwrap();
    for scheduling in [0xbfa00001, 0xbf800005] {
        let words: Vec<_> = [scheduling].into_iter().chain(INLINE_SAMPLER).collect();
        let got = inline_catalog(&words).unwrap();
        assert_eq!(
            got.entries.values().next().map(|(_, spv)| spv),
            reference.entries.values().next().map(|(_, spv)| spv)
        );
    }
}

#[test]
fn inline_sampler_image_can_overwrite_exhausted_user_inputs() {
    let mut words = INLINE_SAMPLER.to_vec();
    words[0] = 0xf40c0000;
    words[1] = 0xfa000010;
    words[26] = 0x00400c06;
    let primitive = words.remove(11);
    words.insert(0, primitive);
    let c = inline_catalog(&words).unwrap();
    let mut paths = String::new();
    c.emit_indirect(&mut paths).unwrap();
    assert!(paths.contains(".image = { 0, 16, 0, 0, 8,"), "{paths}");
    let mut late_m0 = words.clone();
    late_m0.insert(15, primitive);
    assert!(inline_catalog(&late_m0).is_err());
    words.remove(0);
    words.insert(11, primitive);
    assert!(inline_catalog(&words).is_err());
}

#[test]
fn inline_sampler_saved_exec_can_use_vcc_without_clobbers() {
    let mut words = INLINE_SAMPLER;
    words[9] = 0xbeea047e;
    words[32] = 0xbefe046a;
    let got = inline_catalog(&words).unwrap();
    let reference = inline_catalog(&INLINE_SAMPLER).unwrap();
    assert_eq!(
        got.entries.values().next().map(|(_, spv)| spv),
        reference.entries.values().next().map(|(_, spv)| spv)
    );
    for overwritten in [0xbeea0380, 0xbeeb0380] {
        let mut bad = words.to_vec();
        bad.insert(11, overwritten);
        assert!(inline_catalog(&bad).is_err());
    }
}

#[test]
fn inline_sampler_reuses_i_only_after_last_p1_read() {
    let mut words = INLINE_SAMPLER.to_vec();
    words[28] = 0x1018010c;
    words.splice(12..14, []);
    words.splice(21..21, [0xc8000000, 0xc8010001]);
    inline_catalog(&words).unwrap();
    let mut early = words;
    early.drain(21..23);
    early.splice(12..12, [0xc8000000, 0xc8010001]);
    assert!(inline_catalog(&early).is_err());
}

#[test]
fn buffered_sample_uses_the_live_image_and_sampler_loads() {
    let words = [
        0xf40c0400, 0xfa000020, 0xbf8cc07f, 0xf4200208, 0xfa000010, 0xbf8cc07f, 0x8f288508,
        0xf42c0608, 0x50000010, 0xf428080a, 0xfa000010, 0xbefc0306, 0xbe8e047e, 0xbefe0a7e,
        0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xbf8cc07f, 0xf0800f08, 0x01060802,
        0xbf8c3f70, 0xbefe040e, 0x5e001308, 0x5e02170a, 0xf8001c0f, 0xffff0100, 0xbf810000,
    ];
    let translate = |w: &[u32]| catalog_mode(w, 4, 2, 2, 6, 0x2c0000);
    let c = translate(&words).unwrap();
    let mut recipe = String::new();
    c.emit_indirect(&mut recipe).unwrap();
    assert!(recipe.contains(".version = 7, .load_count = 1"));
    let mut add = words.to_vec();
    add[23] = 0x5e00120c;
    add.insert(22, 0x810c8108);
    translate(&add).unwrap();
    for inst in [0x810c810e, 0x810e8108, 0x810c817e, 0x810c8150] {
        add[22] = inst;
        assert!(translate(&add).is_err());
    }
    add.remove(22);
    add.insert(5, 0x810c8108);
    assert!(translate(&add).is_err());
    assert!(recipe.contains(".image_sgpr = 9, .dimension = 1, .inline_sampler = { 17u }"));
    for index in [2, 5, 11, 12, 13, 15, 18, 21, 22] {
        let mut bad = words;
        bad[index] = 0xbf800000;
        assert!(translate(&bad).is_err(), "{index}");
    }
}

fn guarded_user_words(users: u32) -> [u32; 27] {
    let mut words = CENTER_SAMPLE;
    let last = users - 1;
    let table = 36;
    let image = 48;
    let sampler = 56;
    words[0] = 0x7e100200 | last;
    words[1] = 0xbf070080 | (last << 8);
    words[3] = 0xf40c0000 | (table << 6);
    words[6] = 0x876a8f00 | last;
    words[8] = 0xf4280000 | (sampler << 6) | ((table + 4) / 2);
    words[10] = 0x906b8400 | last;
    words[12] = 0xf42c0000 | (image << 6) | (table / 2);
    words[15] = 0xbefc0300 | users;
    words[21] = 0x00000802 | (((image / 4) | ((sampler / 4) << 5)) << 16);
    words
}

#[test]
fn guarded_center_respects_the_declared_user_sgpr_range() {
    for users in [2, 4, 5, 12, 32] {
        let words = guarded_user_words(users);
        let rows =
            catalog(&words, 4, 2, 2, users).unwrap_or_else(|e| panic!("USER_SGPR={users}: {e}"));
        let (key, (_, spirv)) = rows.entries.first_key_value().unwrap();
        assert_eq!(key.users, users);
        assert_eq!(key.requirements, 5394);
        assert_eq!(spirv[0], 0x07230203);
        let mut paths = String::new();
        rows.emit_indirect(&mut paths).unwrap();
        assert!(paths.contains(&format!(".guard = {users}, .guard_value = 0")));
    }
}

#[test]
fn guarded_center_refuses_reads_outside_declared_user_sgprs() {
    let users = 4;
    let words = guarded_user_words(users);
    for (index, bad_word, reason) in [
        (0, 0x7e100204, "pixel move reads unknown scalar"),
        (1, 0xbf070480, "indirect guard source"),
        (
            6,
            0x876a8f04,
            "unsupported indirect descriptor operation S_AND_B32",
        ),
        (
            10,
            0x906b8404,
            "unsupported indirect descriptor operation S_LSHR_B32",
        ),
        (15, 0xbefc0303, "pixel M0 primitive source"),
    ] {
        let mut bad = words;
        bad[index] = bad_word;
        let stop = catalog(&bad, 4, 2, 2, users).err().unwrap();
        assert_eq!(stop, reason, "index {index}");
    }
    let mut split_pair = guarded_user_words(5);
    split_pair[3] |= 2;
    assert_eq!(
        catalog(&split_pair, 4, 2, 2, 5).err().as_deref(),
        Some("indirect table dependency")
    );
}

fn guarded_center_five_exports() -> Vec<u32> {
    let mut words = CENTER_SAMPLE[..24].to_vec();
    for target in 0..5 {
        let flags = (u32::from(target == 0) << 12) | (u32::from(target == 4) << 11);
        words.extend([0xf800040f | flags | (target << 4), 0xffff0404]);
    }
    words.push(0xbf810000);
    words
}

#[test]
fn guarded_center_position_xy() {
    let mut words = guarded_center_five_exports();
    for op in &mut words[16..20] {
        *op += 4 << 18;
    }
    words[21] += 4;
    words.insert(24, 0x5e0a0702);
    for exp in words[25..].as_chunks_mut::<2>().0 {
        exp[1] = 0xffff0405;
    }
    let translate =
        |w: &[u32], ena, addr| catalog_inputs(w, 0x44444, [ena, addr, 6, 0xc0000, 0, 4]);
    let rows = translate(&words, 0x302, 0x302).unwrap();
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.inputs, 0x302);
    assert!(
        spv.windows(4)
            .any(|x| x[0] == 0x40047 && x[2..] == [11, 15])
    );
    for (ena, addr, stop) in [
        (2, 2, "undefined VGPR"),
        (0x102, 0x302, "input enable"),
        (0x302, 0x102, "input enable"),
        (0x402, 0x402, "undefined VGPR"),
        (0x802, 0x802, "SPI_PS_INPUT_ADDR"),
    ] {
        assert!(translate(&words, ena, addr).err().unwrap().contains(stop));
    }
    let mut depth = words.clone();
    depth[24] = 0x5e0a0502;
    depth[15] = 0xbefc0304;
    let z = catalog_inputs(&depth, 0x44444, [0x402, 0x402, 4, 0xc0000, 0, 4]).unwrap();
    let (z_key, (_, z_spv)) = z.entries.first_key_value().unwrap();
    assert_eq!(z_key.inputs, 0x402);
    assert!(
        z_spv
            .windows(4)
            .any(|x| x[0] == 0x40047 && x[2..] == [11, 15])
    );
    let mut bad = words.clone();
    bad[24] = 0x5e0a0d02;
    assert!(
        translate(&bad, 0x302, 0x302)
            .err()
            .unwrap()
            .contains("undefined VGPR")
    );
    for (catalog, name) in [(rows, "position"), (z, "depth")] {
        let mut text = String::new();
        catalog.emit(&mut text).unwrap();
        catalog.emit_indirect(&mut text).unwrap();
        let fixture = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join(format!(
            "../../../runtime/guests/orbis/tests/guarded_center_{name}.inc"
        ));
        if std::env::var_os("RELIFT_REGENERATE_CENTER_POSITION").is_some() {
            relift_cache::write_if_changed(&fixture, text.as_bytes()).unwrap();
        }
        assert_eq!(std::fs::read_to_string(fixture).unwrap(), text);
    }
}

#[test]
fn guarded_center_format_largest() {
    let words = guarded_center_five_exports();
    let rows = catalog_inputs(&words, 0x44444, [2, 2, 6, 0xc0000, 0, 4]).unwrap();
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 5394 | 512 | (4 << 19));
    assert!(key.indirect.is_some());
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    rows.emit_indirect(&mut text).unwrap();
    let fixture = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../../runtime/guests/orbis/tests/guarded_center_format.inc");
    if std::env::var_os("RELIFT_REGENERATE_CENTER_FORMAT").is_some() {
        relift_cache::write_if_changed(&fixture, text.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(fixture).unwrap(), text);
}

#[test]
fn guarded_center_format_uses_only_live_channels() {
    for count in [2, 3, 4, 5, 7, 9, 12, 31] {
        let fields = [2, 2, 6, 0xc0000, 1 << 24, count];
        let single = catalog_inputs(&CENTER_SAMPLE, 4, fields).unwrap();
        let key = single.entries.keys().next().unwrap();
        assert_eq!(key.requirements, 5394 | (count << 19));
        let mut mixed = CENTER_SAMPLE[..24].to_vec();
        mixed.extend([0xf8001403, 0xfffffe04, 0xf8000811, 8, 0xbf810000]);
        let rows = catalog_inputs(&mixed, 0x14, fields).unwrap();
        assert_eq!(rows.shader_masks[&mixed], 0x13);
        mixed[27] = 5;
        assert!(catalog_inputs(&mixed, 0x14, fields).is_err());
        assert!(catalog_inputs(&CENTER_SAMPLE, 0x14, fields).is_err());
        let mut red = CENTER_SAMPLE;
        red[24] = 0xf8001801;
        red[25] = 8;
        catalog_inputs(&red, 1, fields).unwrap();
    }
}

#[test]
fn guarded_center_format_rejects_near_misses() {
    let words = guarded_center_five_exports();
    for (fields, field) in [
        ([2, 2, 6, 0xc0000, 0, 0x44], "one center parameter"),
        ([2, 2, 6, 0xc0000, 0, 0x8004], "SPI_PS_IN_CONTROL"),
        ([2, 2, 6, 0x8c0000, 0, 4], "MODE"),
        ([2, 2, 6, 0xc0000, 1, 4], "barycentric"),
    ] {
        assert!(
            catalog_inputs(&words, 0x44444, fields)
                .err()
                .unwrap()
                .contains(field)
        );
    }
    for (word, delta, field) in [
        (24, 1 << 12, "VM first"),
        (26, 1 << 11, "DONE last"),
        (28, 1 << 4, "consecutive MRT"),
        (31, 1, "undefined VGPR"),
        (16, 4 << 8, "requires ATTR0"),
    ] {
        let mut bad = words.clone();
        bad[word] ^= delta;
        assert!(
            catalog_inputs(&bad, 0x44444, [2, 2, 6, 0xc0000, 0, 4])
                .err()
                .unwrap()
                .contains(field)
        );
    }
}

#[test]
fn pixel_guarded_center_texture() {
    let c = catalog(&CENTER_SAMPLE, 4, 2, 2, 6).unwrap();
    let row = c.entries.keys().next().unwrap();
    assert_eq!(row.requirements, 5394);
    assert!(row.indirect.is_some());
    let mut changed = CENTER_SAMPLE;
    changed[1] = 0xbf070491;
    let other = catalog(&changed, 4, 2, 2, 6).unwrap();
    let mut paths = String::new();
    other.emit_indirect(&mut paths).unwrap();
    assert!(paths.contains(".guard = 5, .guard_value = 17"));
    assert_ne!(
        other.entries.values().next().unwrap().1,
        c.entries.values().next().unwrap().1
    );
    for (k, w) in [
        (15, 0xbefc0305),
        (16, 0xc8080200),
        (17, 0xc80c0000),
        (20, 0xf0800309),
        (21, 0x01060803),
        (23, 0x5e081308),
        (2, 0xbf840013),
    ] {
        let mut bad = CENTER_SAMPLE;
        bad[k] = w;
        assert!(catalog(&bad, 4, 2, 2, 6).is_err(), "{k}");
    }
    assert_eq!(
        catalog(&CENTER_SAMPLE, 4, 2, 2, 7).err().as_deref(),
        Some("pixel M0 primitive source")
    );
    for (users, control, colour, mode, field) in [
        (1, 1, 4, 0xc0000, "SPI_SHADER_PGM_RSRC2_PS.USER_SGPR=0x1"),
        (33, 1, 4, 0xc0000, "SPI_SHADER_PGM_RSRC2_PS.USER_SGPR=0x21"),
        (6, 1, 0x54, 0xc0000, "SPI_SHADER_COL_FORMAT=0x54"),
        (6, 1, 4, 0x8c0000, "SPI_SHADER_PGM_RSRC1_PS.MODE=0x8c0000"),
        (6, 0x8001, 4, 0xc0000, "SPI_PS_IN_CONTROL=0x8001"),
    ] {
        let err = catalog_inputs(&CENTER_SAMPLE, colour, [2, 2, users, mode, 0, control])
            .err()
            .unwrap();
        assert_eq!(err, format!("pixel guarded center launch {field}"));
    }
}

#[test]
fn pixel_guarded_center_rejects_observable_dummy() {
    for (k, w, why) in [
        (0, 0xbf800000, "pixel undefined VGPR on incoming edge"),
        (19, 0xbf800000, "pixel incomplete interpolation"),
        (22, 0xbf800000, "pixel sample not ready at join"),
    ] {
        let mut bad = CENTER_SAMPLE;
        bad[k] = w;
        assert_eq!(catalog(&bad, 4, 2, 2, 6).err().unwrap(), why);
    }
    let mut clobber = CENTER_SAMPLE.to_vec();
    clobber[2] += 1;
    clobber.insert(20, 0xbe980380);
    assert_eq!(
        catalog(&clobber, 4, 2, 2, 6).err().as_deref(),
        Some("pixel guarded scalar overwrite")
    );
    let mut race = CENTER_SAMPLE.to_vec();
    race[2] += 2;
    race.splice(22..22, [0xc8200000, 0xc8210001]);
    assert_eq!(
        catalog(&race, 4, 2, 2, 6).err().as_deref(),
        Some("pixel interpolation overwrites pending sample")
    );
    for op in [[0xf0380308, 0x00060602], [0xf0800109, 0x01060802]] {
        let mut bad = CENTER_SAMPLE.to_vec();
        bad.splice(23..23, op);
        assert_eq!(
            catalog(&bad, 4, 2, 2, 6).err().unwrap(),
            "pixel image access outside guard"
        );
    }
}

fn guarded(words: &[u32]) -> Result<String, String> {
    let graphics = catalog(words, 4, 0x302, 0x302, 15)?;
    let mut code = String::new();
    let init = super::super::Shaders {
        graphics,
        ..Default::default()
    }
    .emit(&mut code)
    .unwrap();
    Ok(code + &init)
}

#[test]
fn indirect_offsets_follow_definitions_not_schedule() {
    let mut words = CENTER_SAMPLE;
    words[5..8].copy_from_slice(&[0x87288f02, 0x8f298428, 0xbf8cc07f]);
    words[9] = 0x52000010;
    let translate = |p: &[u32]| {
        let c = catalog(p, 4, 2, 2, 6)?;
        let mut paths = String::new();
        c.emit_indirect(&mut paths).unwrap();
        Ok::<_, String>((paths, c.entries.into_values().next().unwrap().1))
    };
    assert_eq!(
        translate(&words).unwrap(),
        translate(&CENTER_SAMPLE).unwrap()
    );
    for (index, value) in [
        (5, 0x87108f02),
        (6, 0x8f29842a),
        (7, 0xbf800000),
        (9, 0x54000010),
    ] {
        let mut bad = words;
        bad[index] = value;
        assert!(translate(&bad).is_err(), "{index}");
    }
}

#[test]
fn indirect_guard_and_offset_metadata() {
    let text = guarded(&GUARDED).unwrap();
    for expected in [
        ".requirements = 1043 ",
        ".indirect = indirect, .indirect_count = 1",
        ".row = 0, .version = 1",
        ".guard = 3, .guard_value = 0",
        ".image = { 0, 32, 0, 16, 8, 2, 2, 0, 4, 5 }",
        ".sampler = { 0, 32, 4, 16, 4, 1, 2, 15, 0, 4 }",
    ] {
        assert!(text.contains(expected), "{expected}");
    }
    let mut other = GUARDED;
    other[0] = 0xbf070292;
    let changed = guarded(&other).unwrap();
    assert!(changed.contains(".guard = 3, .guard_value = 18"));
    let module = |text: &str| {
        text.split_once("static const uint32_t ps_spv0")
            .unwrap()
            .1
            .split_once("};")
            .unwrap()
            .0
            .to_owned()
    };
    assert_ne!(
        module(&text),
        module(&changed),
        "guard must also reach shader"
    );
}

#[test]
fn null_done_seals_position_exports_without_terminating_execution() {
    let mut code = vec![
        0xf8001890, 0, 0xbfa00001, 0xf40c0401, 0xfa000000, 0xf40c0601, 0xfa000040, 0xf4080101,
        0xfa000060, 0xbf8cc07f, 0xf42c0202, 0xfa000000, 0xbeea047e, 0xbefe0a7e, 0xbf8cc07f,
        0xf0800f08, 0x00440806, 0xbf8c3f70, 0xbefe046a, 0xf0200f10, 0x00060804, 0xbf810000,
    ];
    let stop = |words: &[u32]| {
        catalog_inputs(words, 4, [0x302, 0x302, 4, 0x2c0000, 1 << 24, 0])
            .err()
            .unwrap()
    };
    assert_eq!(stop(&code), "pixel NULL DONE requires IMAGE_STORE linkage");
    code[19] = 0xf0000f08;
    assert_eq!(stop(&code), "pixel NULL DONE requires colorless draw");
    code[19] = 0xf8001c0f;
    assert_eq!(stop(&code), "pixel export after NULL DONE");
    for mask in [1, 1 << 10, 1 << 11, 1 << 12] {
        code[0] = 0xf8001890 ^ mask;
        assert_eq!(stop(&code), "indirect guard source");
    }
}

#[test]
fn indirect_guard_rejects_unproved_loads() {
    for (index, word, stop) in [
        (0, 0xbf071080, "indirect guard source"),
        (1, 0xbf840002, "indirect guard bypass target"),
        (4, 0xbf800000, "indirect table dependency"),
        (13, 0xbf800000, "indirect descriptor dependency"),
        (6, 0x8f6aa06a, "indirect offset shift"),
        (8, 0xd4000011, "indirect load offset"),
        (12, 0xd0000010, "indirect offset source"),
        (19, 0x01070806, "indirect descriptor binding"),
        (5, 0x88236a23, "indirect sampler OR unsupported"),
    ] {
        let mut bad = GUARDED;
        bad[index] = word;
        assert_eq!(guarded(&bad).unwrap_err(), stop, "{index}");
    }
}
#[test]
fn new_pixel_direct_sample_compare_select() {
    let p = [
        0xbefc030c, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xf0800108, 0x00400402,
        0xbf8c3f70, 0x7e0a02f2, 0x7e0c0280, 0x7d840880, 0x020e0b06, 0x5e100d07, 0x5e120b06,
        0xf8001c0f, 0x00000908, 0xbf810000,
    ];
    let c = catalog(&p, 4, 2, 2, 12).unwrap();
    assert_eq!(
        c.entries.first_key_value().unwrap().0.requirements,
        32768 | 256 | 18
    );
    for (k, bad) in [
        (6, 0x00410402),
        (7, 0xbf800000),
        (10, 0xbf800000),
        (14, 0xf8000c0f),
        (15, 0x00000708),
    ] {
        let mut b = p;
        b[k] = bad;
        assert!(catalog(&b, 4, 2, 2, 12).is_err());
    }
}
