use super::*;
use relift_gpu_amdgpu::lower::{Lower, Options, vertex_reader};
use relift_gpu_amdgpu::{Decode, Isa};

const USERS: [u8; 9] = [8, 9, 10, 11, 12, 13, 14, 16, 17];
const BODY: [u32; 14] = [
    0xbefe04c1, 0xbf850002, 0xd8340000, 0x00000504, 0xbf8a0000, 0xd8d80000, 0x06000004, 0x887c1110,
    0xbf900009, 0xf8000941, 7, 0xf80008cf, 0x03020100, 0xbf810000,
];

fn header() -> Vec<u8> {
    let mut h = vec![0; 96];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[24..32].copy_from_slice(&72i64.to_le_bytes());
    h[32..40].copy_from_slice(&112i64.to_le_bytes());
    h[68..72].copy_from_slice(&(BODY.len() as u32 * 4).to_le_bytes());
    h[90] = 2;
    h[92] = 4;
    for (reg, value) in [
        (0x1b1u32, 128u32),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 128),
        (0x2e4, 0),
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, (1 << 19) | 18),
    ] {
        h.extend(reg.to_le_bytes());
        h.extend(value.to_le_bytes());
    }
    h
}

fn code(prim: u32) -> Vec<u8> {
    let mut words = BODY;
    words[10] = prim;
    words.into_iter().flat_map(u32::to_le_bytes).collect()
}

/// Exercise serialization with authored compute and vertex binaries only.
/// These are not a joined geometry translation or evidence of runnable pixels.
#[derive(Default)]
struct Fixture {
    link_key: Option<[u32; 9]>,
    ranges: Option<u32>,
    missing_lane: bool,
    wide: bool,
    wrong_supply: Option<bool>,
    table: bool,
}

impl Emitter for Fixture {
    fn requirements(&self, contract: &Contract<'_>) -> Result<Requirements, String> {
        assert_eq!(contract.open().exports.len(), 2);
        Ok(Requirements {
            scalars: if self.wide {
                (8..20).collect()
            } else {
                vec![16, 17]
            },
            rows: vec![(4, u64::MAX), (5, 1)],
            math_table_required: self.table,
        })
    }

    fn emit(
        &self,
        contract: &Contract<'_>,
        waves: u32,
        users: &[u8],
        math_bank: bool,
    ) -> Result<Module, String> {
        let mut rows = self.requirements(contract)?.rows;
        if self.missing_lane && waves == 2 {
            rows[0].1 >>= 1;
        }
        let mut options = Options::compute_wave(0, [waves * 64, 1, 1], 0, 0);
        options.wave64 = true;
        let program = Isa::Ps5.decode_all(&[0xbf800000, 0xbf810000]).unwrap();
        let mut entry_users = users.to_vec();
        let mut unsupplied_users = Vec::new();
        if waves == 2
            && let Some(omit) = self.wrong_supply
        {
            if omit {
                unsupplied_users.push(users[0]);
            } else {
                entry_users.swap(0, 1);
            }
        }
        Ok(Module {
            compute: Isa::Ps5.lower(&program, &options).unwrap(),
            reader: vertex_reader(),
            link_key: self.link_key,
            ranges: self.ranges,
            publication_words: 901,
            waves,
            users: users.to_vec(),
            entry_users,
            unsupplied_users,
            rows,
            math_bank,
        })
    }
}

fn catalog(order: &[u32]) -> Catalog {
    let mut file = Catalog::default();
    for &prim in order {
        file.record(&header(), &code(prim), &USERS, false, &Fixture::default())
            .unwrap();
    }
    file
}

#[test]
fn canonical_round_trip() {
    let file = catalog(&[7]);
    let bytes = file.bytes();
    let parsed: Value = serde_json::from_slice(&bytes).unwrap();
    assert_eq!(parsed["version"], 1);
    assert_eq!(parsed["entries"][0]["original"], json!(BODY));
    assert_eq!(parsed["entries"][0]["waves"], 1);
    assert_eq!(parsed["entries"][1]["waves"], 2);
    assert_eq!(parsed["entries"][0]["grant"], 7);
    assert_eq!(parsed["entries"][0]["runtime_nan_stop_required"], false);
    assert!(
        file.verified_totals(&bytes)
            .unwrap()
            .contains("\"runtime_nan_stop_required\": 0")
    );
    assert_eq!(parsed["entries"][0]["vectors"][0][1], u64::MAX);
    assert_eq!(
        file.verified_totals(&bytes).unwrap().matches(": 2").count(),
        18
    );
    assert!(serde_json::to_vec(&parsed).unwrap() == bytes);
}

#[test]
fn missing_or_unknown_is_not_a_row() {
    let file = catalog(&[7]);
    let parsed: Value = serde_json::from_slice(&file.bytes()).unwrap();
    let refused = |bad: &Value| {
        assert!(
            file.verified_totals(&serde_json::to_vec(bad).unwrap())
                .is_err()
        )
    };
    let mut bad = parsed.clone();
    bad["version"] = json!(2);
    refused(&bad);
    let mut bad = parsed.clone();
    bad["entries"][0]["compute"]["extra"] = json!(1);
    refused(&bad);
    for (i, row) in parsed["entries"].as_array().unwrap().iter().enumerate() {
        for key in row.as_object().unwrap().keys() {
            let mut bad = parsed.clone();
            bad["entries"][i].as_object_mut().unwrap().remove(key);
            refused(&bad);
        }
        for field in [
            "open",
            "required",
            "vectors",
            "users",
            "entry_users",
            "unsupplied_users",
            "links",
            "entry_scalars",
            "set0",
        ] {
            for n in 0..row[field].as_array().unwrap().len() {
                let mut bad = parsed.clone();
                bad["entries"][i][field].as_array_mut().unwrap().remove(n);
                refused(&bad);
            }
        }
        for module in ["reader", "compute"] {
            let mut bad = parsed.clone();
            bad["entries"][i][module]["words"][0] = json!(0);
            refused(&bad);
        }
    }
}

#[test]
fn full_key_not_prefix() {
    let a = catalog(&[7, 6, 7]);
    let b = catalog(&[6, 7]);
    assert_eq!(&code(7)[..32], &code(6)[..32]);
    assert!(a.bytes() == b.bytes());
    let totals = a.verified_totals(&a.bytes()).unwrap();
    assert!(totals.starts_with("entries=4 distinct_programs=2 "));
    let mut c = catalog(&[7]);
    let mut placement = USERS;
    placement.swap(0, 1);
    c.record(&header(), &code(7), &placement, false, &Fixture::default())
        .unwrap();
    let totals = c.verified_totals(&c.bytes()).unwrap();
    assert!(totals.starts_with("entries=4 distinct_programs=1 "));
}

#[test]
fn missing_requirements_are_atomic() {
    let mut file = Catalog::default();
    let mut placement = USERS;
    placement[8] = 15;
    let mut fixture = Fixture::default();
    assert_eq!(
        file.record(&header(), &code(7), &placement, false, &fixture)
            .unwrap_err(),
        "FAST missing entry scalar"
    );
    fixture.table = true;
    assert_eq!(
        file.record(&header(), &code(7), &USERS, false, &fixture)
            .unwrap_err(),
        "FAST math table"
    );
    fixture.missing_lane = true;
    assert_eq!(
        file.record(&header(), &code(7), &USERS, true, &fixture)
            .unwrap_err(),
        "FAST entry lanes"
    );
    let mut bad = header();
    bad[96 + 5 * 8 + 4] = 1;
    assert_eq!(
        file.record(&bad, &code(7), &USERS, true, &fixture)
            .unwrap_err(),
        "FAST GS instances"
    );
    assert!(file.pairs.is_empty());
}

#[test]
fn supply_mismatch_in_second_wave_rejects_the_pair() {
    for omit in [false, true] {
        let mut file = Catalog::default();
        let fixture = Fixture {
            wrong_supply: Some(omit),
            ..Fixture::default()
        };
        assert_eq!(
            file.record(&header(), &code(7), &USERS, false, &fixture)
                .unwrap_err(),
            "FAST entry user key"
        );
        assert!(file.pairs.is_empty());
    }
}

#[test]
fn v1_never_drops_a_variant_key() {
    for (link_key, ranges, reason) in [
        (
            Some([2, 15, 0, 0, 0, 0, 0, 0, 0]),
            None,
            "FAST v1 output links",
        ),
        (None, Some(2), "FAST v1 range table"),
    ] {
        let mut file = Catalog::default();
        let fixture = Fixture {
            link_key,
            ranges,
            ..Fixture::default()
        };
        assert_eq!(
            file.record(&header(), &code(7), &USERS, false, &fixture)
                .unwrap_err(),
            reason
        );
        assert!(file.pairs.is_empty());
    }
}

#[test]
fn v1_refuses_wide_entry_before_serialization() {
    let mut file = Catalog::default();
    let mut h = header();
    let at = h.len() - 4;
    h[at..].copy_from_slice(&((1u32 << 19) | 24).to_le_bytes());
    let users: Vec<_> = (8..20).collect();
    let fixture = Fixture {
        wide: true,
        ..Fixture::default()
    };
    assert_eq!(
        file.record(&h, &code(7), &users, false, &fixture)
            .unwrap_err(),
        "FAST v1 catalog refuses entry v3/v4"
    );
    assert!(file.pairs.is_empty());
}

const PLACEMENT: [u8; 12] = [10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 12, 9];

/// The joined body test's conditional load arm, with a hint and unreachable suffix.
fn point_input(wide: bool) -> (Vec<u8>, Vec<u8>) {
    let mut words = vec![0xbf800001u32];
    if wide {
        words.extend([0xbe94030a, 0xbe94030b, 0xbe94030c]);
    }
    let lg = 0xbf8cc07f;
    let vm = 0xbf8c3f70;
    words.extend([
        0xbefe0481,
        0xbf850003,
        0xd8340000,
        0x00000500,
        lg,
        0xbf8a0000,
        0xbefe0400,
        0xd8d80000,
        0x06000000,
        lg,
        0xbf85001b,
        0xbf860010,
        0xbe8c0304,
        0xbe8d0305,
        0xbe8e0306,
        0xbe8f0307,
        0xe8001000 | (22 << 19),
        0x80030e01,
        0xe0301004,
        0x80030f01,
        vm | 1,
        0x7e14030e,
        vm,
        0x7e16030f,
        0xf4000502,
        0xfa000014,
        lg,
        0x7e180214,
        0x887c0802,
        0xbe820380,
        0xbf900009,
        0xbefe0309,
        0xf8000941,
        7,
        0xbf8cff0f,
        0xbefe0400,
        0xf80008cf,
        0x0c060b0a,
        0xbf810000,
        0x12345678,
    ]);
    let code: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
    let mut h = header();
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    let end = h.len();
    h[end - 4..].copy_from_slice(&0x80018u32.to_le_bytes());
    (h, code)
}

#[test]
fn point_compiler_pair() {
    let legacy = catalog(&[7]);
    let before = legacy.bytes();
    let mut fixtures = String::new();
    for version in 1u32..=4 {
        let (h, bytes) = point_input(version > 2);
        let ranges = version.is_multiple_of(2).then_some(3);
        let mut ordinary = super::super::Catalog::default();
        assert!(ordinary.lower(&[(0, &h)], 0, 0, &h, &bytes).is_err());
        assert!(ordinary.entries.is_empty());
        with_point_pair(&h, &bytes, &PLACEMENT, version == 4, None, ranges, |pair| {
            for (i, m) in pair.variants.iter().enumerate() {
                assert_eq!(m.waves, i as u32 + 1);
                assert_eq!(m.entry_layout.version, version);
                assert_eq!(m.original.last(), Some(&0x12345678));
                assert_eq!(m.users, PLACEMENT);
                assert_eq!(m.ranges, ranges);
                assert_eq!(m.math_bank, version == 4);
                if version <= 2 {
                    assert_eq!(m.unsupplied_users, [10, 11, 12]);
                    assert_eq!(m.entry_users, [0, 1, 2, 4, 5, 6, 7, 8, 9]);
                } else {
                    assert!(m.unsupplied_users.is_empty());
                    assert_eq!(m.entry_users, PLACEMENT);
                }
            }
            fixtures.push_str(&point_fixture(pair));
        })
        .unwrap();
    }
    assert!(legacy.bytes() == before);
    if let Some(path) = std::env::var_os("RELIFT_FAST_POINT_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), fixtures.as_bytes()).unwrap();
    }
}

#[test]
fn point_requires_exact_tables_and_unmodified_identity() {
    let (h, mut bytes) = point_input(false);
    let emit = |header: &[u8], data: &[u8]| {
        with_point_pair(header, data, &PLACEMENT, false, None, None, |pair| {
            let m = &pair.variants[0];
            (m.original.to_vec(), m.compute.clone())
        })
    };
    let (original, compute) = emit(&h, &bytes).unwrap();
    for offset in [0, bytes.len() - 1] {
        bytes[offset] ^= 1;
        let (other, module) = emit(&h, &bytes).unwrap();
        assert_ne!(other, original);
        assert!(module == compute);
        bytes[offset] ^= 1;
    }
    for (offset, value) in [(90, 1), (92, 3), (96, 0xc3), (144, 0x81), (152, 0xc8)] {
        let mut bad = h.clone();
        bad[offset] = value;
        assert!(emit(&bad, &bytes).is_err());
    }
    let mut extra = h.clone();
    extra[92] += 1;
    extra.extend([0; 8]);
    assert!(emit(&extra, &bytes).is_err());
}

/// Only the authored program above crosses into the C matcher fixture.
fn point_fixture(pair: &PointPair<'_>) -> String {
    use std::fmt::Write as _;
    let [a, b] = &pair.variants;
    let v = a.entry_layout.version;
    let mut text = String::new();
    for (name, words) in [
        ("code", a.original),
        ("reader", &a.reader),
        ("one", &a.compute),
        ("two", &b.compute),
    ] {
        writeln!(text, "static const uint32_t point_{name}{v}[] = {{").unwrap();
        for chunk in words.chunks(8) {
            for w in chunk {
                write!(text, "{w}u,").unwrap();
            }
            text.push('\n');
        }
        text.push_str("};\n");
    }
    writeln!(text, "static const rl_fast_row point_rows{v}[] = {{").unwrap();
    for (r, mask) in &a.rows {
        writeln!(text, "{{{r},UINT64_C({mask})}},").unwrap();
    }
    text.push_str("};\n");
    writeln!(text, "static const rl_fast_candidate point_pin{v} = {{").unwrap();
    writeln!(
        text,
        ".version={},.stage=2,.wave_size=64,",
        PointPair::VERSION
    )
    .unwrap();
    writeln!(
        text,
        ".original={{point_code{v},{}}},.reader={{point_reader{v},{}}},",
        a.original.len(),
        a.reader.len()
    )
    .unwrap();
    for (field, reg) in [
        ("es_lo", 0xc8),
        ("es_hi", 0xc9),
        ("rsrc1", 0x8a),
        ("rsrc2", 0x8b),
    ] {
        writeln!(text, ".{field}={},", pair.sh[&reg]).unwrap();
    }
    for (field, reg) in [
        ("out_config", 0x1b1),
        ("idx_format", 0x1c2),
        ("pos_format", 0x1c3),
        ("vs_out_cntl", 0x207),
        ("subgroup", 0x2d3),
        ("gs_instance", 0x2e4),
    ] {
        writeln!(text, ".{field}={},", pair.context[&reg]).unwrap();
    }
    for (count, field, list) in [
        ("user_count", "users", &a.users),
        ("entry_count", "entry_users", &a.entry_users),
        ("omitted_count", "omitted_users", &a.unsupplied_users),
    ] {
        if !list.is_empty() {
            write!(text, ".{count}={},.{field}={{", list.len()).unwrap();
            for slot in list {
                write!(text, "{slot},").unwrap();
            }
            text.push_str("},\n");
        }
    }
    writeln!(
        text,
        ".row_count={},.rows=point_rows{v},.ranges={},.images={},.image_capacity={},",
        a.rows.len(),
        a.ranges.unwrap_or_default(),
        a.images,
        a.image_capacity
    )
    .unwrap();
    assert!(a.link_key.is_none() && a.link_extension.is_none());
    writeln!(
        text,
        ".publication_abi=1,.scratch_words={},.publication_words={},",
        a.scratch_words, a.publication_words
    )
    .unwrap();
    if a.math_bank {
        text.push_str(".math_abi=3,.math_set=1,.math_binding=2,\n");
    }
    writeln!(
        text,
        ".math_required={},.nan_stop={},.variants={{",
        a.open.math_table_required, a.open.runtime_nan_stop_required
    )
    .unwrap();
    for (name, m) in [("one", a), ("two", b)] {
        let l = m.entry_layout;
        writeln!(
            text,
            "{{{},{{{v},{},{},{},{},{},{},{}}},{{point_{name}{v},{}}}}},",
            m.waves,
            l.indices,
            l.values,
            l.vectors,
            l.stride,
            l.images,
            l.ranges,
            l.words,
            m.compute.len()
        )
        .unwrap();
    }
    text.push_str("}};\n");
    text
}
