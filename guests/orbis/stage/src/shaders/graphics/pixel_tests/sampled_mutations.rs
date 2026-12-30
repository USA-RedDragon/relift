use super::{Catalog, sampled_opcode};
use sha2::{Digest, Sha256};

/// A binding is an offset into the concatenated loads, not the source SGPR.
/// Each origin below specifies site, destination, length, root, byte offset,
/// index, shift and buffer mode. Roots are one-based: 1 is user s0 and 33
/// is the first word of the first frozen load.
type Origin = (usize, u32, u32, u32, u32, u32, u32, bool);

fn origins(id: &str, pair: bool) -> Vec<Origin> {
    if id.starts_with("lane-") || matches!(id, "arm" | "moved") {
        return vec![(0, 8, 8, 1, 0, 0, 0, false), (1, 16, 4, 1, 32, 0, 0, false)];
    }
    if id.starts_with("class") || id.starts_with("neq") || id.starts_with("cnd") {
        return vec![
            (3, 16, 8, 3, 0, 0, 0, false),
            (12, 40, 4, 33, 0, 0, 0, true),
            (13, 24, 8, 37, 0, 5, 5, true),
        ];
    }
    let mut root = (3, 4, 4, 1, 0, 0, 0, false);
    let mut sampler = (5, 8, 4, 33, 0, 5, 4, true);
    let mut image = (6, 12, if pair { 16 } else { 8 }, 3, 8, 0, 0, false);
    match id {
        "index-2-8f6a8304" => sampler.6 = 3,
        "index-2-8f6a8403" => sampler.5 = 4,
        "index-3-f4080101" => root.3 = 3,
        "index-4-fa000004" => root.4 = 4,
        "index-6-f4280200" => sampler.3 = 1,
        "index-8-f40c0300" => image.3 = 1,
        "index-9-fa00000c" => image.4 = 12,
        _ => (),
    }
    vec![root, sampler, image]
}

/// Pin every loaded word, the resource and sampler selected for each image
/// instruction, and the complete little-endian SPIR-V result. A changed digest
/// needs inspection of the disassembly, not just a refresh of the fixture.
pub(super) fn check(id: &str, result: Result<Catalog, String>) {
    let expected = include_str!("sampled_results.tsv")
        .lines()
        .filter_map(|l| l.split_once('\t'))
        .find(|(k, _)| *k == id)
        .unwrap()
        .1;
    if let Some(reason) = expected.strip_prefix("refuse ") {
        assert_eq!(result.err().as_deref(), Some(reason), "{id}");
        return;
    }
    let c = result.unwrap_or_else(|e| panic!("{id}: {e}"));
    accepted(id, &c, expected);
}

fn accepted(id: &str, c: &Catalog, golden: &str) {
    let (key, (_, module)) = c.entries.first_key_value().unwrap();
    let plan = &c.pixel_snapshots[key];
    let slots: &[[u32; 2]] = match id {
        "dual-00440408" => &[[12, 4], [8, 4]],
        "dual-00430408" => &[[8, 4], [8, 4]],
        "dual-00650408" => &[[16, 8], [8, 4]],
        "coord-0" | "coord-5" | "mad-dual" => &[[16, 4], [8, 4]],
        "index-20-00230008" => &[[8, 0]],
        "lane-be820300" | "arm" | "moved" => &[[0, 8]],
        s if s.starts_with("class") || s.starts_with("neq") || s.starts_with("cnd") => &[[12, 8]],
        _ => &[[8, 4]],
    };
    assert_eq!(plan.samples, slots, "{id}");
    assert!(plan.inline.is_empty());
    let channels = match slots {
        [[0, 8]] | [[12, 8]] => 3,
        [_, _] if id == "coord-5" => 0xfe,
        [_, _] => 0xff,
        _ => 0x38,
    };
    assert_eq!(
        c.arithmetic_channels[&key.code],
        [channels, 0, 0, 0],
        "{id}"
    );
    let expected = origins(id, slots.len() == 2);
    assert_eq!(plan.loads.len(), expected.len());
    let mut text = String::new();
    plan.emit(&mut text, 0).unwrap();
    let mut offset = 0;
    for (load, (site, dst, words, root, bytes, index, shift, buffer)) in
        plan.loads.iter().zip(expected)
    {
        let f = load.frozen;
        assert_eq!(
            (f.site, f.dst, f.words, f.offset, f.guarded),
            (site, dst, words, offset, false),
            "{id}"
        );
        assert!(
            text.contains(&format!(
                "{{ {root}, {words}, {bytes}, {index}, {shift}, 0, 0, 0, {buffer} }},"
            )),
            "{id}: {text}"
        );
        offset += words;
    }
    let mut records = String::new();
    plan.emit_samples(&mut records, 0).unwrap();
    assert!(records.contains(&format!(".version = 7, .load_count = {}", slots.len())));
    for [image, sampler] in slots {
        assert!(
            records.contains(&format!(
                ".image_sgpr = {image}, .dimension = 1, .inline_sampler = {{ {sampler}u }}"
            )),
            "{id}: {records}"
        );
    }
    assert!(sampled_opcode(c, 87));
    if id.starts_with("mad-") {
        assert!(sampled_opcode(c, 133) && sampled_opcode(c, 129));
    }
    if id.starts_with("neq") {
        assert!(sampled_opcode(c, 183));
    }
    if id.starts_with("sub-") {
        assert!(sampled_opcode(c, 131));
    }
    let bytes = module
        .iter()
        .flat_map(|w| w.to_le_bytes())
        .collect::<Vec<_>>();
    let digest = Sha256::digest(bytes);
    assert_eq!(golden.len(), 64);
    for (i, &byte) in digest.iter().enumerate() {
        assert_eq!(
            byte,
            u8::from_str_radix(&golden[i * 2..i * 2 + 2], 16).unwrap(),
            "{id} digest byte {i}"
        );
    }
}
