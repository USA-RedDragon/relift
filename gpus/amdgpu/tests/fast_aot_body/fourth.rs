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
        save(&format!("load{waves}"), &m, false);
    }
    for capacity in [0, 5, 6] {
        let err = emit_with_images(&c, 2, &PLACEMENT, false, None, Some(2), capacity).unwrap_err();
        assert!(err.contains("FAST image capacity"), "{err}");
    }
}

#[test]
fn saved_sample_after_half_expansion() {
    let words = body(true, true);
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    let m = emit_with_images(&c, 2, &PLACEMENT, false, None, Some(2), 4).unwrap();
    assert_eq!((m.images, m.image_capacity), (4, 4));
    save("sample2", &m, false);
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
        save(&format!("sampleballot{waves}"), &m, true);
    }
}

fn save(name: &str, m: &Conditional<'_>, scaled: bool) {
    assert_eq!(m.users, PLACEMENT);
    assert_eq!(m.entry_users, USERS);
    assert_eq!(m.unsupplied_users, [10, 11, 12]);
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
    let stride = 32 + 66 * m.rows.len();
    let start = 48 + stride * m.waves as usize;
    let trailer = start + 2 + 4 * 12;
    let mut entry = vec![0; trailer];
    entry[34..38].copy_from_slice(&[0x1000, 0, data.len() as u32 * 4, 7]);
    entry[42..48].copy_from_slice(&[1, trailer as u32, m.waves, 9, 0xc0, m.rows.len() as u32]);
    entry[start..start + 2].copy_from_slice(&[1, m.images]);
    entry[start + 2..start + 10].copy_from_slice(&VIEW);
    entry[start + 10..start + 14].copy_from_slice(&sampler);
    if m.ranges.is_some() {
        entry[34..38].copy_from_slice(&[2, 2, trailer as u32, 0]);
        entry[42] = 2;
        entry[43] += 10;
        let extra = data.len() as u32 * 4 - 32;
        entry.extend([0x1000, 0, 32, 7, 0, 0x1020, 0, extra, 7, 32]);
    }
    assert_eq!(entry[43] as usize, entry.len());
    let packed = [1 << 10 | 2 << 20, 2 | 1 << 10 | 3 << 20];
    for (worker, record) in entry[48..start].chunks_exact_mut(stride).enumerate() {
        let w = worker as u32;
        record[..10].copy_from_slice(&[127, w, w << 24, 0, 1, w, 0, 1, 511, 511]);
        record[10..19].copy_from_slice(&USERS.map(u32::from));
        record[21..30].copy_from_slice(&[15, 0, 4, 0x1000, 0, 32, 0x30014fac, 2 << 12, 3]);
        for (&(reg, lanes), row) in m.rows.iter().zip(record[32..].as_chunks_mut::<66>().0) {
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
    let mut input = vec![entry.len() as u32, data.len() as u32, 901, SCRATCH as u32];
    input.extend(entry);
    input.extend(data);
    input.extend([CANARY; 901]);
    input.resize(input.len() + SCRATCH, 0);
    let mut pixels = [0xff000000; 16];
    pixels[usize::from(sample)] = 0xff0000ff;
    input.extend(pixels);
    let mut publication = [CANARY; 901];
    let mut scratch = vec![0; SCRATCH];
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
    let mut expected = publication.to_vec();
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
    let start = 48 + (32 + 66 * m.rows.len() as u32) * m.waves;
    let end = if m.images == 0 { start } else { start + 50 };
    assert_eq!(extent, Some(end + m.ranges.unwrap_or_default() * 5));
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
            let c = Contract::check(graph(&words), with_users(count)).unwrap();
            let users = &placement[..count as usize];
            for waves in [1, 2] {
                for ranges in [None, Some(2)] {
                    let m = emit_with_images(&c, waves, users, false, None, ranges, 4).unwrap();
                    assert_eq!(m.users, users);
                    assert_eq!(
                        m.entry_users.len(),
                        if count <= 11 { users.len() } else { 0 }
                    );
                    assert_eq!(m.images, u32::from(images));
                    assert_eq!(m.ranges, ranges);
                    check_offsets(&m);
                }
            }
        }
    }
}
