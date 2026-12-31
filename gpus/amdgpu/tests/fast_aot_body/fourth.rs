use super::*;
use relift_gpu_amdgpu::lower::fast_body::emit_with_images;

const PLACEMENT: [u8; 12] = [10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 12, 9];
const VIEW: [u32; 8] = [
    0x100,
    (56 << 20) | (1 << 30),
    0x80004000,
    0x90000fac,
    1,
    0,
    0,
    0,
];

fn body(sample: bool, expand: bool) -> Vec<u32> {
    let mut words = program(false);
    let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
    let mut site = vec![0xf40c0602, 0xfa000020];
    if sample {
        site.extend([
            0xf4080802,
            0xfa000040,
            LG0,
            0xbe922481,
            0x7e2014ff,
            0.75_f32.to_bits(),
        ]);
        if expand {
            site.push(0x7e201710);
        }
        site.extend([0x7e220280, 0xf09c0108, 0x01060610, VM0, 0xbefe0412]);
    } else {
        site.extend([LG0, 0x7e200280, 0x7e220280, 0xf0000108, 0x00060610, VM0]);
    }
    for word in &mut words[10..12] {
        assert!(matches!(*word >> 16, 0xbf85 | 0xbf86));
        *word += site.len() as u32;
    }
    words.splice(at..at, site);
    words
}

#[test]
fn compact_load_and_two_wave_ranges() {
    let words = body(false, false);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    for (waves, ranges) in [(1, None), (2, Some(2))] {
        let m = emit_with_images(&c, waves, &PLACEMENT, false, None, ranges, 4).unwrap();
        assert_eq!((m.images, m.image_capacity, m.ranges), (2, 4, ranges));
        compact(&format!("load{waves}"), &m, false);
    }
    for capacity in [0, 5, 6] {
        let err = emit_with_images(&c, 2, &PLACEMENT, false, None, Some(2), capacity).unwrap_err();
        assert!(err.contains("FAST image capacity"), "{err}");
    }
}

/// Issue a second image load into a disjoint tuple. Only the first,
/// waited result supplies the exported depth.
#[test]
fn outstanding_image_before_publication() {
    let mut words = body(false, false);
    let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
    for word in &mut words[10..12] {
        *word += 2;
    }
    words.splice(at..at, [0xf0000108, 0x00061210]);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    for waves in [1, 2] {
        let m = emit_with_images(&c, waves, &PLACEMENT, false, None, None, 4).unwrap();
        compact(&format!("unread_image{waves}"), &m, false);
    }
    words[at + 1] = 0x00060610;
    assert_eq!(prove(&graph(&words)), Err("vmRead"));
}

#[test]
fn saved_sample_after_half_expansion() {
    let words = body(true, true);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    let m = emit_with_images(&c, 2, &PLACEMENT, false, None, Some(2), 4).unwrap();
    assert_eq!((m.images, m.image_capacity), (4, 4));
    compact("sample2", &m, false);
    let bad = body(true, false);
    let err = Contract::check(graph(&bad), with_users(12)).unwrap_err();
    assert!(err.ends_with("live high half at IMAGE_SAMPLE_LZ"), "{err}");
}

/// Lane zero samples red; the restored lanes retain their LDS depths.
/// The scaled product after VM_CNT(0) must see the pre-sample ballot.
#[test]
fn sample_between_ballot_and_product() {
    let mut words = body(true, true);
    ballot_product(&mut words, true, 6);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    for waves in [1, 2] {
        let m = emit_with_images(&c, waves, &PLACEMENT, false, None, Some(2), 4).unwrap();
        assert_eq!((m.images, m.image_capacity), (4, 4));
        compact(&format!("sampleballot{waves}"), &m, true);
    }
}

fn compact(name: &str, m: &Conditional<'_>, scaled: bool) {
    assert_eq!(m.users, PLACEMENT);
    assert_eq!(m.entry_users, USERS);
    assert_eq!(m.unsupplied_users, [10, 11, 12]);
    save(name, m, scaled);
}

#[test]
fn wide_load_and_ranges() {
    for count in [12, 17, 32] {
        let users: Vec<_> = (0..=count).filter(|&reg| reg != 3).collect();
        let mut words: Vec<_> = (10..=count)
            .map(|r: u8| 0xbea8_0300 | u32::from(r))
            .collect();
        words.extend(body(false, false));
        let c = Contract::check(graph(&words), with_users(u32::from(count))).unwrap();
        for (waves, ranges) in [(1, None), (2, Some(2))] {
            let m = emit_with_images(&c, waves, &users, false, None, ranges, 4).unwrap();
            assert_eq!(m.entry_users, users);
            assert!(m.unsupplied_users.is_empty());
            save(&format!("joined{count}w{waves}"), &m, false);
        }
    }
}

fn save(name: &str, m: &Conditional<'_>, scaled: bool) {
    let sample = m.images == 4;
    let mut data: Vec<u32> = X
        .into_iter()
        .zip(Y)
        .flat_map(|(x, y)| [x.to_bits(), y.to_bits()])
        .collect();
    data.extend(VIEW);
    let sampler = [if sample { 1 << 27 } else { 0 }, 0, 0, 0];
    if sample {
        data.extend(sampler);
    }
    let layout = m.entry_layout;
    let stride = layout.stride as usize;
    let start = layout.images as usize;
    let trailer = layout.ranges as usize;
    let count = m.entry_users.len();
    let mut entry = vec![0; trailer];
    entry[34..38].copy_from_slice(&[0x1000, 0, data.len() as u32 * 4, 7]);
    entry[42..48].copy_from_slice(&[
        layout.version,
        layout.words,
        m.waves,
        count as u32,
        0xc0,
        m.rows.len() as u32,
    ]);
    entry[start..start + 2].copy_from_slice(&[1, m.images]);
    entry[start + 2..start + 10].copy_from_slice(&VIEW);
    entry[start + 10..start + 14].copy_from_slice(&sampler);
    if m.ranges.is_some() {
        entry[34..38].copy_from_slice(&[2, 2, trailer as u32, 0]);
        let extra = data.len() as u32 * 4 - 32;
        entry.extend([0x1000, 0, 32, 7, 0, 0x1020, 0, extra, 7, 32]);
    }
    assert_eq!(entry[43] as usize, entry.len());
    let packed = [1 << 10 | 2 << 20, 2 | 1 << 10 | 3 << 20];
    for (worker, record) in entry[48..start].chunks_exact_mut(stride).enumerate() {
        let w = worker as u32;
        let mask = u32::MAX >> (32 - count);
        record[..10].copy_from_slice(&[127, w, w << 24, 0, 1, w, 0, 1, mask, mask]);
        let values = [15, 0, 4, 0x1000, 0, 32, 0x30014fac, 2 << 12, 3];
        for (j, &reg) in m.entry_users.iter().enumerate() {
            record[layout.indices as usize + j] = u32::from(reg);
            record[layout.values as usize + j] = values.get(j).copied().unwrap_or(100 + j as u32);
        }
        let rows = record[layout.vectors as usize..].as_chunks_mut::<66>().0;
        for (&(reg, lanes), row) in m.rows.iter().zip(rows) {
            row[..2].copy_from_slice(&[lanes as u32, (lanes >> 32) as u32]);
            for (lane, value) in row[2..].iter_mut().enumerate() {
                *value = match reg {
                    0 => 0,
                    1 => 8 * lane as u32,
                    5 if worker == 0 && lane == 0 => 0.25_f32.to_bits(),
                    7 if lane < 2 => packed[lane],
                    _ => CANARY,
                };
            }
        }
    }
    let mut input = vec![
        entry.len() as u32,
        data.len() as u32,
        m.publication_words,
        m.scratch_words,
    ];
    input.extend(entry);
    input.extend(data);
    input.resize(input.len() + m.publication_words as usize, CANARY);
    input.resize(input.len() + m.scratch_words as usize, 0);
    let mut pixels = [0xff000000; 16];
    pixels[usize::from(sample)] = 0xff0000ff;
    input.extend(pixels);
    let mut publication = vec![CANARY; m.publication_words as usize];
    let mut scratch = vec![0; m.scratch_words as usize];
    scratch[2] = 1;
    scratch[3] = m.waves - 1;
    scratch[4] = 1;
    scratch[6] = 4;
    scratch[8] = 2;
    scratch[11] = 1;
    for (k, raw) in packed.into_iter().enumerate() {
        let at = 16 + 5 * k;
        scratch[at..at + 2].copy_from_slice(&[1, raw]);
    }
    for (k, pos) in publication[..16]
        .as_chunks_mut::<4>()
        .0
        .iter_mut()
        .enumerate()
    {
        let z = if sample && k != 0 { 0.25 } else { 1.0 };
        let depth = if scaled { z * 0.5 } else { z };
        *pos = [X[k], Y[k], depth, 1.0].map(f32::to_bits);
        let at = 656 + 5 * k;
        scratch[at] = 15;
        scratch[at + 1..at + 5].copy_from_slice(pos);
    }
    publication[512..518].copy_from_slice(&[0, 1, 2, 2, 1, 3]);
    publication[896..901].copy_from_slice(&[6, 1, 0, 0, 0]);
    if let Some(key) = m.link_key {
        let header = [3, 0, 10, u32::MAX, 255, 1, 0, 1, 0];
        assert_eq!(key, header);
        assert_eq!(m.link_extension, Some([0; 4]));
        publication[901..910].copy_from_slice(&header);
        publication[910..914].fill(0);
        for n in 0..10 {
            let plane = 914 + n * 512;
            publication.copy_within(..16, plane);
            scratch.copy_within(656..676, 16 + (3 + n) * 640);
        }
        let mut short = input.clone();
        short[3] -= 1;
        short.remove(short.len() - 17);
        let mut refused = vec![CANARY; publication.len()];
        let mut status = vec![0; scratch.len() - 1];
        status[..m.waves as usize].fill(512);
        status[10..12].copy_from_slice(&[1, 2]);
        refused.extend(status);
        let fault = format!("{name}short");
        fixture(&fault, "spv", &m.compute);
        fixture(&fault, "in", &short);
        fixture(&fault, "want", &refused);
    }
    let mut expected = publication;
    expected.extend(scratch);
    fixture(name, "spv", &m.compute);
    fixture(name, "in", &input);
    fixture(name, "want", &expected);
}

/// Follow the entry binding in the generated compute module, not a second
/// serializer. The range trailer is addressed from the actual array length.
fn check_offsets(m: &Conditional<'_>) {
    let mut constants = HashMap::new();
    let mut lengths = HashSet::new();
    let mut entry = None;
    let mut reads = HashSet::new();
    let mut extent = None;
    let mut tail = None;
    let mut words = &m.compute[5..];
    while let Some(&first) = words.first() {
        let (i, rest) = words.split_at((first >> 16) as usize);
        words = rest;
        match first as u16 {
            op::DECORATE if i[2] == 33 && i[3] == 0 => entry = Some(i[1]),
            op::CONSTANT if i.len() == 4 => {
                constants.insert(i[2], i[3]);
            }
            op::ARRAY_LENGTH if Some(i[3]) == entry => {
                lengths.insert(i[2]);
            }
            op::ACCESS_CHAIN if Some(i[3]) == entry => {
                if let Some(&offset) = constants.get(&i[5]) {
                    reads.insert(offset);
                }
            }
            op::I_NOT_EQUAL if lengths.contains(&i[3]) => extent = constants.get(&i[4]).copied(),
            op::I_SUB if lengths.contains(&i[3]) => tail = constants.get(&i[4]).copied(),
            _ => {}
        }
    }
    let wide = m.entry_users.len() > 11;
    let vectors = if wide { 74 } else { 32 };
    let stride = vectors + 66 * m.rows.len() as u32;
    let start = 48 + stride * m.waves;
    let end = if m.images == 0 { start } else { start + 50 };
    let layout = m.entry_layout;
    let version = if wide { 3 } else { 1 } + u32::from(m.ranges.is_some());
    assert_eq!(layout.version, version);
    assert_eq!(layout.indices, 10);
    assert_eq!(layout.values, if wide { 42 } else { 21 });
    assert_eq!((layout.vectors, layout.stride), (vectors, stride));
    assert_eq!((layout.images, layout.ranges), (start, end));
    assert_eq!(layout.words, end + m.ranges.unwrap_or_default() * 5);
    assert_eq!(extent, Some(layout.words));
    assert_eq!(tail, m.ranges.map(|n| n * 5));
    assert!((start..end).all(|word| reads.contains(&word)));
    assert!(!reads.contains(&end));
}

#[test]
fn table_offsets_for_every_declaration() {
    let placement: Vec<u8> = (0..33).filter(|&r| r != 3).collect();
    for images in [false, true] {
        let mut words = vec![
            0xbe820384, 0xbe840380, 0xbe850380, 0xbe880380, ONE, 0xd8340000, 0x00000504, LG0,
            BARRIER, 0xd8d80000, 0x06000004, LG0,
        ];
        if images {
            words.extend([0xf40c0402, 0xfa000000, LG0, 0xf0000f00, 0x00040000, VM0]);
        }
        words.extend([0x887c0802, ALLOC, PRIM, 7, POS, 0x03020100, END]);
        for count in 0..=32 {
            let users = &placement[..count as usize];
            let mut live: Vec<_> = users
                .iter()
                .map(|&r: &u8| 0xbea8_0300 | u32::from(r))
                .collect();
            live.extend_from_slice(&words);
            for (program, supplied) in [
                (&words, if count <= 11 { users } else { &[] }),
                (&live, users),
            ] {
                let c = Contract::check(graph(program), with_users(count)).unwrap();
                for waves in [1, 2] {
                    for ranges in [None, Some(2)] {
                        let m = emit_with_images(&c, waves, users, false, None, ranges, 4).unwrap();
                        assert_eq!(m.users, users);
                        assert_eq!(m.entry_users, supplied);
                        assert_eq!(m.images, u32::from(images));
                        assert_eq!(m.ranges, ranges);
                        check_offsets(&m);
                    }
                }
            }
        }
    }
}

#[test]
fn compact_sibling_between_nsa_coordinates() {
    let sample = |x: u32, y: u32| {
        let mut words = body(true, false);
        let at = words.iter().position(|&w| w == 0x7e220280).unwrap();
        let replacement = [
            0x7e1e_1710,
            0x7e22_0280,
            0xf09c_030a,
            0x0106_0e00 | x,
            y,
            VM0,
            0x7e0c_030e,
        ];
        for branch in &mut words[10..12] {
            *branch += replacement.len() as u32 - 4;
        }
        words.splice(at..at + 4, replacement);
        words
    };
    let words = sample(15, 17);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    for waves in [1, 2] {
        let m = emit_with_images(&c, waves, &PLACEMENT, false, None, Some(2), 4).unwrap();
        compact(&format!("halfuse{waves}"), &m, false);
    }
    for (x, y) in [(16, 17), (15, 16), (16, 16)] {
        let bad = sample(x, y);
        let err = Contract::check(graph(&bad), with_users(12)).unwrap_err();
        assert!(err.ends_with("live high half at IMAGE_SAMPLE_LZ"), "{err}");
    }
}

#[test]
fn nsa_replacement_and_mix_aliases() {
    let use_word = 0x7e24_1510;
    let check_site = |site: &[u32], expected: Option<&str>| {
        let mut words = body(true, false);
        let at = words.iter().position(|&w| w == 0x7e220280).unwrap();
        let len = site.len() as u32 + 2;
        for branch in &mut words[10..12] {
            *branch += len;
        }
        words.splice(at..at, site.iter().copied().chain([use_word, 0x7e20_0280]));
        let result = Contract::check(graph(&words), with_users(12));
        if let Some(name) = expected {
            let err = result.unwrap_err();
            assert!(err.ends_with(&format!("live high half at {name}")), "{err}");
        } else {
            result.unwrap();
        }
    };
    let zero = 0x7e22_0280;
    let load = 0xf000_010a;
    check_site(&[zero, load, 0x0006_1011, 17, VM0], None);
    check_site(&[zero, load, 0x0006_1011, 16, VM0], Some("IMAGE_LOAD"));
    check_site(&[zero, load, 0x0006_0e11, 17, VM0], Some("V_CVT_F16_F32"));
    let mix = 272 | 273 << 9 | 273 << 18;
    for (word, source, name) in [
        (0xcc21_0010, mix, "V_FMA_MIXLO_F16"),
        (0xcc21_0810, mix | 1 << 27, "V_FMA_MIXLO_F16"),
        (0xcc21_0010, mix | 1 << 27, "V_CVT_F16_F32"),
    ] {
        check_site(&[zero, word, source], Some(name));
    }
}

/// Binding zero changes version with the range trailer. Binding two stays
/// on publication v3 and both workers need a thirteenth scratch plane.
#[test]
fn wide_entry_and_publication() {
    use relift_gpu_amdgpu::lower::fast_body::Pixel;
    let mut words = body(false, false);
    assert_eq!(words.pop(), Some(END));
    words[10] += 20;
    for n in 0_u32..10 {
        words.extend([0xf800020f | (n << 4), 0x0c060b0a]);
    }
    words.push(END);
    words.splice(0..0, [0xbea8030a, 0xbea8030b, 0xbea8030c]);
    let users: Vec<u8> = (0..=12).filter(|&r| r != 3).collect();
    let c = Contract::check(graph(&words), output_controls(12, false, 18)).unwrap();
    let pixel = Pixel {
        channels: [1, 0, 0, 0],
        flat: 0,
        controls: &[0],
        provoking_last: false,
    };
    for waves in [1, 2] {
        for (entry_version, ranges) in [(3, None), (4, Some(2))] {
            let m = emit_with_images(&c, waves, &users, false, Some(pixel), ranges, 4).unwrap();
            assert_eq!(m.entry_users, users);
            assert_eq!(m.entry_layout.version, entry_version);
            assert_eq!((m.images, m.image_capacity), (2, 4));
            assert_eq!(m.publication_words, 914 + 10 * 512);
            assert_eq!(m.scratch_words, 16 + 13 * 640, "joined scratch planes");
            check_offsets(&m);
            save(&format!("entry{entry_version}pub3w{waves}"), &m, false);
        }
    }
}

/// Saturate the first image's red channel plus its square. The later
/// outstanding load into v18 must neither supply nor stall the export.
#[test]
fn clamped_export_with_pending_load() {
    let mut words = body(false, false);
    let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
    let fma = 262 | (262 << 9) | (262 << 18);
    for branch in &mut words[10..12] {
        *branch += 4;
    }
    words.splice(at..at, [0xf0000108, 0x00061210, 0xd54b8006, fma]);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    for waves in [1, 2] {
        let m = emit_with_images(&c, waves, &PLACEMENT, false, None, Some(2), 4).unwrap();
        compact(&format!("pendingclamp{waves}"), &m, false);
    }
    words[at + 3] = 274 | (262 << 9) | (262 << 18);
    assert_eq!(prove(&graph(&words)), Err("vmRead"));
}
