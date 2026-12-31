use super::*;
use relift_gpu_amdgpu::lower::fast_aot::{Obligation, groupfree};
use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};

const KEY: u32 = 0x7e14_0305;
const FIRST: u32 = 0x7e14_0505;
const PACK: u32 = 0x887c_0200;
const LOW: u32 = 0x90fe_04c1;

fn program(read: u32, linked: bool) -> Vec<u32> {
    let mut words = vec![
        FULL,
        0x8700_ff03,
        255,
        0x9381_ff03,
        0x80008,
        0x8f02_8c01,
        PACK,
        ALLOC,
        0x8184_01c0,
        LOW,
        PRIM,
        0,
        0xbf8c_ff0f,
        0x8184_00c0,
        LOW,
        read,
        0x7e16_02f2,
        0x7e18_0280,
        POS,
        0x0b0c_0c0a,
    ];
    if linked {
        words.extend([0x7e1a_0308, 0xf800_0203, 0x0000_0d0a]);
    }
    words.push(END);
    words
}

fn checked(words: &[u32], linked: bool) -> Contract<'_> {
    with_count(words, linked, 9)
}

fn with_count(words: &[u32], linked: bool, users: u32) -> Contract<'_> {
    let sh = [(0xc8, 0), (0xc9, 0), (0x8a, 0x002c0007), (0x8b, users << 1)].into();
    let cx = [
        (0x1b1, if linked { 0 } else { 128 }),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 1),
        (0x2e4, 0),
    ]
    .into();
    let c = Controls::unit_from_tables(2, WaveSize::Wave64, &sh, &cx).unwrap();
    let graph = Graph::decode(Isa::Ps5, words).unwrap();
    Contract::check_unit(words, &graph, c).unwrap()
}

#[test]
fn one_lane_instruction() {
    let original = program(KEY, false);
    let lane = program(FIRST, false);
    assert_eq!(
        original.iter().zip(&lane).filter(|(a, b)| a != b).count(),
        1
    );
    let contract = checked(&original, false);
    let proof = groupfree::prove(&contract).unwrap();
    assert!(proof.vertex_key());
    assert!(!proof.instance_key());
    assert!(proof.uniform_words().is_empty());
    assert!(std::ptr::eq(proof.contract(), &contract));
    assert_eq!(
        groupfree::prove(&checked(&lane, false)).unwrap_err(),
        "crossLane"
    );
}

#[test]
fn refuse_physical_inputs() {
    for (op, why) in [
        (0x7e14_0203, "splitScalar"),
        (0x7e14_027e, "explicitExec"),
        (0x7e14_0300, "connectivityAsData"),
        (0x7e14_0309, "unknownVector"),
    ] {
        let words = program(op, false);
        let c = checked(&words, false);
        assert_eq!(
            groupfree::prove(&c).err(),
            Some(why),
            "physical input escaped: {why}"
        );
    }
    let words = program(0x7e14_0208, false);
    let c = checked(&words, false);
    let proof = groupfree::prove(&c).unwrap();
    assert_eq!(proof.uniform_words(), &[8]);
    assert!(!proof.vertex_key());
}

#[test]
fn uniform_obligations_are_not_placement() {
    let mut words = program(0x7e14_0208, false);
    words.insert(16, 0x7e1a_0209);
    let c = with_count(&words, false, 1);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "userCount");
    let c = with_count(&words, false, 2);
    let proof = groupfree::prove(&c).unwrap();
    assert_eq!(proof.uniform_words(), &[8, 9]);
    let req = requirements(&c).unwrap();
    assert!(req.entry_users(&c, &[0, 1]).is_err());
    assert_eq!(req.entry_users(&c, &[9, 8]).unwrap(), [9, 8]);
}

#[test]
fn count_is_not_a_read_address() {
    for extraction in [[0x8700_ff03, 255], [0x9380_ff03, 0x80000]] {
        let mut words = program(KEY, false);
        words[1..3].copy_from_slice(&extraction);
        let c = checked(&words, false);
        assert!(groupfree::prove(&c).is_ok());
        words.splice(15..15, [0xbe81_0380, 0xf400_0500, 0xfa00_0000, LG0]);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "scalarAddress");
    }
}

#[test]
fn merged_pair_preserves_distinct_words() {
    let mut words = program(0x7e14_0206, false);
    words.insert(1, 0xbe86_0402);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap().uniform_words(), &[2]);
    words[16] = 0x7e14_0207;
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "splitScalar");
}

fn active_choice() -> Vec<u32> {
    let mut words = program(0x0214_0a80, false);
    words.splice(15..15, [0x90ea_04c1, 0xbf06_8008, 0x85ea_806a]);
    words
}

#[test]
fn choose_only_on_active_vertices() {
    for select in [0x85ea_806a, 0x85ea_6a80, 0x85ea_c16a, 0x85ea_807e] {
        let mut words = active_choice();
        words[17] = select;
        words.insert(19, 0x0214_0a80);
        let c = checked(&words, false);
        let proof = groupfree::prove(&c).unwrap();
        assert_eq!(proof.uniform_words(), &[8]);
        assert!(proof.vertex_key());
    }
    for (at, op, why) in [
        (16, 0xbf06_8003, "choiceScc"),
        (15, 0x90ea_81c1, "choiceMask"),
        (17, 0x85ea_086a, "choiceMask"),
    ] {
        let mut words = active_choice();
        words[at] = op;
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), why);
    }
    let mut words = active_choice();
    words.insert(15, 0x8184_01c0);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "choiceMask");
    let mut words = program(0x0214_0a80, false);
    words.splice(15..15, [0xbe86_047d, 0xbeea_0307, 0xbeeb_037f]);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    for (at, op) in [(18, 0xbeeb_0380), (19, 0xbe8d_036a)] {
        let mut words = active_choice();
        words.insert(at, op);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    }
}

fn general_choice(linked: bool) -> Vec<u32> {
    let mut words = program(0xd501_000a, linked);
    words.splice(
        15..16,
        [
            0x90ea_04c1,
            0xbf06_8008,
            0x8586_6a80,
            0xd501_000a,
            0x001a_0a80,
        ],
    );
    words
}

#[test]
fn ordinary_mask_pair_is_only_a_predicate() {
    let words = general_choice(false);
    let c = checked(&words, false);
    assert_eq!(
        groupfree::prove(&c)
            .expect("ordinary mask pair")
            .uniform_words(),
        &[8]
    );
    for (at, op, why) in [
        (16, 0xbf06_8003, "choiceScc"),
        (19, 0x001a_0a06, "vote"),
        (19, 0x001a_0a07, "vote"),
        (19, 0x0022_0a80, "vote"),
    ] {
        let mut bad = words.clone();
        bad[at] = op;
        let c = checked(&bad, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), why);
    }
    for op in [0xbe86_0380, 0xbe87_0380, 0xbe89_0306, 0xbe89_0307] {
        let mut bad = words.clone();
        bad.insert(18, op);
        let c = checked(&bad, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    }
    let mut load = words;
    load.splice(18..18, [0xf400_0303, 0xfa00_0000, LG0]);
    let c = checked(&load, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    load[18] = 0xf400_0305;
    let c = checked(&load, false);
    assert_eq!(groupfree::prove(&c).unwrap().uniform_words(), &[8, 10, 11]);
}

#[test]
fn uniform_data_in_a_vcc_word_is_not_a_vote() {
    let mut sample = program(0xd569_000a, false);
    sample.splice(15..16, [0x876a_8108, 0xd569_000a, 0x0002_0a6a]);
    let c = checked(&sample, false);
    assert_eq!(
        groupfree::prove(&c)
            .expect("written uniform data")
            .uniform_words(),
        &[8]
    );
    let mut wide = program(0xd6ff_000a, false);
    wide.splice(15..16, [0xbeea_0408, 0xd6ff_000a, 0x0000_d505]);
    let c = checked(&wide, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    for (load, src) in [(0xbeea_0308, 0x0000_d505), (0xbeeb_0308, 0x0000_d705)] {
        let mut words = program(0xd569_000a, false);
        words.splice(15..16, [load, 0xd569_000a, src]);
        let c = checked(&words, false);
        let proof = groupfree::prove(&c).expect("written uniform data");
        assert_eq!(proof.uniform_words(), &[8]);
        let mut overwritten = words.clone();
        overwritten.insert(16, (load & !255) | 3);
        let c = checked(&overwritten, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
        words[15] = (load & !255) | 3;
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
        words[15] = 0x90ea_04c1;
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
        words[15] = load;
        words[17] = 0x0001_f705;
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    }
}

#[test]
fn reject_changed_protocol() {
    for (index, word, why) in [
        (2, 254, "allocation"),
        (6, 0x887c_0100, "allocation"),
        (8, 0x8184_00c0, "primitiveMask"),
        (11, 5, "connectivity"),
        (13, 0x8184_01c0, "vertexMask"),
    ] {
        let mut words = program(KEY, false);
        words[index] = word;
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), why);
    }
}

fn record(key: u32) -> [u32; 6] {
    [key, 0, 0, 1.0f32.to_bits(), key, 17]
}

type Triangle = [[u32; 6]; 3];

fn piece(m: &Conditional<'_>, keys: &[u32], indices: &[[u32; 3]]) -> Vec<Triangle> {
    let layout = m.entry_layout;
    let mut abi = vec![0; layout.words as usize];
    abi[34..38].copy_from_slice(&[0x1000, 0, 4, 7]);
    abi[42..48].copy_from_slice(&[
        layout.version,
        layout.words,
        1,
        9,
        0xc0,
        m.rows.len() as u32,
    ]);
    let row = &mut abi[48..];
    let merged = keys.len() as u32 | ((indices.len() as u32) << 8);
    row[..10].copy_from_slice(&[127, 0, merged, 7, 3, 1, 5, 6, 511, 511]);
    row[10..19].copy_from_slice(&USERS.map(u32::from));
    row[21..30].fill(91);
    for (&(r, lanes), v) in m
        .rows
        .iter()
        .zip(row[layout.vectors as usize..].as_chunks_mut::<66>().0)
    {
        v[..2].copy_from_slice(&[lanes as u32, (lanes >> 32) as u32]);
        for (slot, word) in v[2..].iter_mut().enumerate() {
            *word = match r {
                0 => indices
                    .get(slot)
                    .map_or(CANARY, |&[a, b, c]| a | (b << 10) | (c << 20)),
                5 => keys.get(slot).copied().unwrap_or(CANARY),
                8 => 17,
                _ => panic!("unexpected entry role"),
            };
        }
    }
    let input = [
        abi,
        vec![CANARY],
        vec![CANARY; m.publication_words as usize],
        vec![0; m.scratch_words as usize],
    ];
    let done = run(&m.compute, &input, 1, None);
    let words = |n: usize| {
        done.mem.regions[n]
            .1
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect::<Vec<_>>()
    };
    let out = words(2);
    let scratch = words(3);
    assert_eq!(
        [scratch[0], scratch[1], scratch[10], scratch[11]],
        [0, 0, 0, 1]
    );
    assert_eq!(out[896..901], [3 * indices.len() as u32, 1, 0, 0, 0]);
    let mut result = Vec::new();
    for (j, &triple) in indices.iter().enumerate() {
        let at = 512 + 3 * j;
        assert_eq!(out[at..at + 3], triple);
        let actual: [u32; 3] = out[at..at + 3].try_into().unwrap();
        result.push(actual.map(|index| {
            let slot = index as usize;
            let p = 4 * slot;
            let got = [
                out[p],
                out[p + 1],
                out[p + 2],
                out[p + 3],
                out[910 + p],
                out[911 + p],
            ];
            assert_eq!(got, record(keys[slot]));
            got
        }));
    }
    result
}

#[test]
fn two_splits_keep_order_and_attributes() {
    let words = general_choice(true);
    let c = checked(&words, true);
    let proof = groupfree::prove(&c).unwrap();
    assert!(proof.vertex_key() && proof.instance_key());
    assert!(
        proof
            .contract()
            .open()
            .required
            .contains(&Obligation::WaveMembership)
    );
    let ps = Pixel {
        channels: [3, 0, 0, 0],
        flat: 1,
        controls: &[0x400],
        provoking_last: false,
    };
    let m = emit_keyed(&c, 1, &USERS, false, Some(ps), None).unwrap();
    let [a, b, c, d] = [0.25f32, 0.5, 0.75, 1.0].map(f32::to_bits);
    let packed = piece(&m, &[d, b, c, a], &[[3, 1, 2], [2, 1, 0]]);
    let mut split = piece(&m, &[b, c, a], &[[2, 0, 1]]);
    split.extend(piece(&m, &[d, c, b], &[[1, 2, 0]]));
    assert_eq!(packed, [[a, b, c].map(record), [c, b, d].map(record)]);
    assert_eq!(packed, split);
    split.swap(0, 1);
    assert_ne!(packed, split);
    let keys: [u32; 33] = std::array::from_fn(|i| ((i + 1) as f32).to_bits());
    let triples: [[u32; 3]; 11] = std::array::from_fn(|i| {
        let a = 3 * i as u32;
        [a, a + 1, a + 2]
    });
    let wide = piece(&m, &keys, &triples);
    let mut narrow = piece(&m, &keys[..30], &triples[..10]);
    narrow.extend(piece(&m, &keys[30..], &[[0, 1, 2]]));
    assert_eq!(wide, narrow);
}

#[test]
fn scalar_snapshot() {
    use groupfree::ScalarReadObligation::DrawWideScalarSnapshot;

    let plain = program(KEY, false);
    let c = checked(&plain, false);
    assert_eq!(groupfree::prove(&c).unwrap().scalar_read_obligation(), None);
    for (read, loads) in [
        (0x7e14_0214, vec![0xf400_0504, 0xfa00_0000, LG0]),
        (KEY, vec![0xf400_0504, 0xfa00_0000, LG0]),
        (
            0x7e14_0214,
            vec![0xf404_0304, 0xfa00_0000, LG0, 0xf400_0506, 0xfa00_0000, LG0],
        ),
    ] {
        let mut words = program(read, false);
        words.splice(15..15, loads);
        let c = with_count(&words, false, 2);
        let proof = groupfree::prove(&c).unwrap();
        assert_eq!(proof.uniform_words(), &[8, 9]);
        assert_eq!(proof.scalar_read_obligation(), Some(DrawWideScalarSnapshot));
        assert!(
            c.open()
                .required
                .contains(&Obligation::ImmutableReadAuthority)
        );
    }
}

const DRAW_CMP: u32 = 0xbf07_8008;
const KEY_CMP: u32 = 0x7d84_0a80;
const SELECT_KEY: u32 = 0x0214_0a80;
const SKIP_ONE: u32 = 0xbf84_0001;
const NOP: u32 = 0xbf80_0000;

fn arm(read: u32, body: &[u32]) -> Vec<u32> {
    let mut words = program(read, false);
    words.splice(15..15, body.iter().copied());
    words
}

#[test]
fn loaded_diamond() {
    let mut body = vec![
        0xf400_0504,
        0xfa00_0000,
        LG0,
        0xbf07_8014,
        0xbf84_0002,
        0xbe86_0380,
        0xbf82_0001,
        0xbe86_0384,
    ];
    let data = arm(0x7e14_0206, &body);
    let c = checked(&data, false);
    let proof = groupfree::prove(&c).expect("loaded uniform diamond");
    assert_eq!(proof.uniform_words(), &[8, 9]);
    assert!(proof.scalar_read_obligation().is_some());
    body.extend([0xf400_0503, 0xfa00_0000, LG0]);
    let address = arm(0x7e14_0214, &body);
    let c = checked(&address, false);
    assert_eq!(groupfree::prove(&c).unwrap().uniform_words(), &[7, 8, 9]);
    for side in [5, 7] {
        let mut mixed = body.clone();
        mixed[side] = 0xbe86_0303;
        let words = arm(0x7e14_0214, &mixed);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "scalarAddress");
    }
}

#[test]
fn path_wait_and_scc() {
    let body = [
        DRAW_CMP,
        0xbf84_0004,
        0xf400_0504,
        0xfa00_0000,
        LG0,
        0xbf82_0001,
        0xbe94_0380,
    ];
    let words = arm(0x7e14_0214, &body);
    let c = checked(&words, false);
    assert!(
        groupfree::prove(&c)
            .unwrap()
            .scalar_read_obligation()
            .is_some()
    );
    let mut stale = body;
    stale[4] = NOP;
    let words = arm(0x7e14_0214, &stale);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "scalarRead");
    let body = [
        DRAW_CMP,
        0xbf84_0002,
        DRAW_CMP,
        0xbf82_0001,
        0xbf06_8008,
        0xbf85_0001,
        KEY,
    ];
    let words = arm(KEY, &body);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap().scalar_read_obligation(), None);
    for side in [2, 4] {
        let mut varying = body;
        varying[side] = 0xbf07_8003;
        let words = arm(KEY, &varying);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "branchScc");
    }
}

#[test]
fn mandatory_effect_frontier() {
    let mut words = program(KEY, false);
    words.splice(18..18, [DRAW_CMP, SKIP_ONE, NOP]);
    let c = checked(&words, false);
    assert!(groupfree::prove(&c).is_ok());
    words[19] = 0xbf84_0003;
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "armExport");
    let mut words = program(KEY, false);
    words.splice(7..7, [DRAW_CMP, SKIP_ONE]);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "armMessage");
    let words = arm(KEY, &[DRAW_CMP, SKIP_ONE, FULL]);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "vertexMask");
}

#[test]
fn joined_predicates() {
    let words = arm(
        SELECT_KEY,
        &[DRAW_CMP, 0xbf84_0002, KEY_CMP, 0xbf82_0001, KEY_CMP],
    );
    let c = checked(&words, false);
    assert!(groupfree::prove(&c).is_ok());
    for (body, why) in [
        (vec![DRAW_CMP, SKIP_ONE, KEY_CMP], "maskJoin"),
        (vec![KEY_CMP, DRAW_CMP, SKIP_ONE, 0xbeea_0380], "maskJoin"),
        (vec![KEY_CMP, DRAW_CMP, SKIP_ONE, 0xbeeb_0380], "maskJoin"),
        (vec![KEY_CMP, DRAW_CMP, SKIP_ONE, 0xbe86_036a], "vote"),
        (vec![KEY_CMP, DRAW_CMP, SKIP_ONE, 0x8586_6a80], "vote"),
        (vec![KEY_CMP, DRAW_CMP, SKIP_ONE, 0xbe90_246a], "vote"),
        (vec![KEY_CMP, 0xbf86_0001, NOP], "foreignBranch"),
        (vec![DRAW_CMP, SKIP_ONE, 0x7da4_0a80], "crossLane"),
        (vec![KEY_CMP, DRAW_CMP, SKIP_ONE, 0xbe86_036b], "vote"),
    ] {
        let words = arm(SELECT_KEY, &body);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), why);
    }
}

const COMPARE_PAIR: [u32; 2] = [0xd4c5_0006, 0x0002_0a80];
const PICK_PAIR: [u32; 2] = [0xd501_000a, 0x001a_0a80];

fn pair_program(compare: [u32; 2], between: &[u32], linked: bool) -> Vec<u32> {
    let mut words = program(KEY, linked);
    words.splice(
        15..16,
        compare
            .into_iter()
            .chain(between.iter().copied())
            .chain(PICK_PAIR),
    );
    words
}

#[test]
fn compare_pair_selects_only_its_lane() {
    for compare in [
        COMPARE_PAIR,
        [0x7d84_0af9, 0x0606_8608],
        [0xd488_0006, 0x0002_0b05],
    ] {
        let words = pair_program(compare, &[], false);
        let c = checked(&words, false);
        let proof = groupfree::prove(&c).expect("ordinary compare result");
        assert!(proof.vertex_key());
        assert!(proof.uniform_words().is_empty());
    }
    let words = pair_program(COMPARE_PAIR, &[], true);
    let c = checked(&words, true);
    let ps = Pixel {
        channels: [3, 0, 0, 0],
        flat: 1,
        controls: &[0x400],
        provoking_last: false,
    };
    let m = emit_keyed(&c, 1, &USERS, false, Some(ps), None).unwrap();
    let keys: [u32; 33] = std::array::from_fn(|k| (k as f32).to_bits());
    let triples: [[u32; 3]; 11] = std::array::from_fn(|i| {
        let a = 3 * i as u32;
        [a, a + 1, a + 2]
    });
    let wide = piece(&m, &keys, &triples);
    assert_eq!(wide[10], piece(&m, &keys[30..], &[[0, 1, 2]])[0]);
}

#[test]
fn compare_words_cannot_escape() {
    for (op, reason) in [
        (0xbe8c_0306, "vote"),
        (0xbe8c_0307, "vote"),
        (0x870c_8106, "vote"),
        (0x858c_0680, "vote"),
        (0xbe90_2406, "vote"),
        (0xbe86_0380, "vote"),
        (0xbe87_0380, "vote"),
        (0x7e1a_0207, "splitScalar"),
        (FULL, "vertexMask"),
    ] {
        let words = pair_program(COMPARE_PAIR, &[op], false);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), reason);
    }
    let words = pair_program(COMPARE_PAIR, &[0xbf07_8006, SKIP_ONE, NOP], false);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
    let words = pair_program([0xd4c5_0002, 0x0002_0a80], &[], false);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "maskDestination");
    let mut words = pair_program(COMPARE_PAIR, &[], false);
    words[18] = 0x001a_0a07;
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "vote");
}

#[test]
fn compare_must_reach_both_halves() {
    let mut words = pair_program(COMPARE_PAIR, &[], false);
    words.splice(15..15, [DRAW_CMP, 0xbf84_0002]);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "maskJoin");
    words.splice(15..15, COMPARE_PAIR);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "maskJoin");
    for op in [0xbe86_0380, 0xbe87_0380] {
        let words = pair_program(COMPARE_PAIR, &[DRAW_CMP, SKIP_ONE, op], false);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), "maskJoin");
    }
    let words = pair_program(COMPARE_PAIR, &[DRAW_CMP, SKIP_ONE, NOP], false);
    let c = checked(&words, false);
    assert!(groupfree::prove(&c).is_ok());
}

#[test]
fn compare_destination_is_not_any_mask_output() {
    for (op, why) in [
        ([0xd4d2_007e, 0x0002_0a80], "crossLane"),
        ([0x7da4_0af9, 0x0606_0008], "crossLane"),
        ([0xd70f_060d, 0x0002_0a80], "carry"),
        ([0xd710_060d, 0x0002_0a80], "carry"),
        ([0xd4c5_0006, 0x0002_0a06], "maskOverlap"),
    ] {
        let words = arm(KEY, &op);
        let c = checked(&words, false);
        assert_eq!(groupfree::prove(&c).unwrap_err(), why);
    }
    let words = arm(SELECT_KEY, &[0x7d10_0b05]);
    let c = checked(&words, false);
    assert!(groupfree::prove(&c).is_ok());
    let words = pair_program(COMPARE_PAIR, &[DRAW_CMP, SKIP_ONE, 0xbe86_0480], false);
    let c = checked(&words, false);
    assert_eq!(groupfree::prove(&c).unwrap_err(), "maskJoin");
}
