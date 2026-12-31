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
