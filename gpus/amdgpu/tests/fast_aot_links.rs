use relift_gpu_amdgpu::lower::Options;
use relift_gpu_nv::spirv::{Module, inst, op, str_words};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::collections::HashMap;
use std::path::PathBuf;

const BASE: [u64; 4] = [0x10000, 0x20000, 0x30000, 0x40000];
const PRIM: usize = 16;
const POS: usize = 656;
const GUARD: u32 = 0xdec0_adde;
const WORDS: usize = 7696;

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_le_bytes()).collect()
}

fn fixture(name: &str, ext: &str, data: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_LINK_FIXTURES") {
        let path = PathBuf::from(dir).join(name).with_extension(ext);
        relift_cache::write_if_changed(&path, &bytes(data)).unwrap();
    }
}

fn exports(masks: &[u32], clip: bool) -> Vec<[u32; 2]> {
    let mut words = vec![
        [0xf8000941, 0],
        [if clip { 0xf80000cf } else { 0xf80008cf }, 0x03020100],
    ];
    if clip {
        words.push([0xf80008df, 0x07060504]);
    }
    for (n, en) in masks.iter().enumerate() {
        words.push([0xf8000200 | ((n as u32) << 4) | en, 0x0b0a0908]);
    }
    words
}

fn triangle(waves: u32) -> Vec<u32> {
    let len = 48 + 98 * waves as usize;
    let mut abi = vec![0; len];
    abi[42..48].copy_from_slice(&[1, len as u32, waves, 7, 0xc0, 1]);
    for (id, w) in abi[48..].as_chunks_mut::<98>().0.iter_mut().enumerate() {
        let n = id as u32;
        w[..10].copy_from_slice(&[127, n, n << 24, 1, 0, 0, 0, 0, 127, 127]);
        w[10..17].copy_from_slice(&[8, 9, 10, 11, 12, 13, 14]);
        if n == 0 {
            w[21..24].copy_from_slice(&[1, 3, 1]);
        }
        w[32] = 1;
        w[34] = 47 + n;
    }
    abi
}

fn check(
    name: &str,
    reason: u32,
    waves: u32,
    code: Vec<u32>,
    scratch: Vec<u32>,
    mut publication: Vec<u32>,
) {
    let abi = triangle(waves);
    let mut want = scratch.clone();
    want[2] = 1;
    want[3] = waves - 1;
    want[4] = 1;
    want[6] = 3;
    want[8] = 1;
    want[10] = reason;
    want[11] = if reason == 0 { 1 } else { 2 };
    if reason != 0 {
        publication.fill(GUARD);
    }
    for (ext, data) in [
        ("spv", &code),
        ("abi", &abi),
        ("in", &scratch),
        ("want", &want),
        ("pub", &publication),
    ] {
        fixture(name, ext, data);
    }
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([
            ((0, 0), BASE[0]),
            ((0, 1), BASE[1]),
            ((0, 2), BASE[2]),
            ((0, 3), BASE[3]),
        ]),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: true,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let inputs = [abi, vec![GUARD], vec![GUARD; publication.len()], scratch];
    let mem = Memory {
        regions: BASE
            .into_iter()
            .zip(inputs.iter().map(|v| bytes(v)))
            .collect(),
    };
    let done = run_workgroup(
        &code,
        &env,
        &Memory { regions: vec![] },
        mem,
        [waves, 1, 1],
        1,
        1_000_000,
    )
    .unwrap();
    assert!(done.notes.is_empty(), "{name}: {:?}", done.notes);
    let writes: Vec<_> = done
        .stores
        .iter()
        .filter(|s| (BASE[2]..BASE[3]).contains(&s.addr))
        .collect();
    if reason != 0 {
        assert!(writes.is_empty(), "{name}: publication before validation");
    } else {
        assert!(writes.iter().all(|s| s.invocation == 0 && s.bytes == 4));
        assert_eq!(
            writes.last().unwrap().addr,
            BASE[2] + 896 * 4,
            "{name}: count last"
        );
        let leader = done.stores.iter().rfind(|s| s.invocation == 0).unwrap();
        assert_eq!(leader.addr, BASE[3] + 11 * 4, "{name}: status last");
    }
    for (binding, expected) in [&inputs[0], &inputs[1], &publication, &want]
        .into_iter()
        .enumerate()
    {
        let got = &done.mem.regions[binding].1;
        assert_eq!(got.len(), expected.len() * 4);
        for (k, &word) in got.as_chunks::<4>().0.iter().enumerate() {
            assert_eq!(
                u32::from_le_bytes(word),
                expected[k],
                "{name} binding {binding} word {k}"
            );
        }
    }
}

#[derive(Clone, Copy)]
enum Change {
    None,
    Missing,
    Mask,
    Extra,
    Short,
    Clip,
}

fn scene(name: &str, count: usize, clip: bool, change: Change, reason: u32) {
    let waves = if count == 1 { 1 } else { 2 };
    let mut masks = vec![15; count];
    masks[0] = 5;
    let mut controls: Vec<_> = (0..count as u32).collect();
    let mut flat = 0;
    if count > 1 {
        masks[count - 1] = 8;
        flat = 1 << (count - 1);
        controls[count - 1] |= 1024;
    }
    let (writes, reads) = match count {
        1 => ([5, 0], [5, 0]),
        3 => ([0x8f5, 0], [0x825, 0]),
        9 => ([0xfffffff5, 8], [0x22222225, 8]),
        _ => panic!("fixture count"),
    };
    let exp = exports(&masks, clip);
    let slots = Options::fast_slots(waves, [3, 1], [3, 1], [0x887c6a10, 0xbf900009], &exp).unwrap();
    assert_eq!(slots.words() as usize, WORDS);
    let mut geometry = [1, 4, 0, 2 * (count as u32 - 1)];
    if clip {
        geometry[1..3].copy_from_slice(&[0x44, 0x0040000f]);
    }
    let links = Options::fast_links(
        2,
        geometry,
        &exp,
        [reads[0], reads[1], 0, 0],
        flat,
        &controls,
        false,
    )
    .unwrap();
    let key = [
        2,
        if clip { 15 } else { 0 },
        count as u32,
        writes[0],
        writes[1],
        count as u32,
        flat,
        reads[0],
        reads[1],
    ];
    assert_eq!(links.key(), key);
    let planes = count + usize::from(clip);
    let mut publication = vec![GUARD; 910 + 512 * planes];
    assert_eq!(links.words() as usize, publication.len());
    publication[901..910].copy_from_slice(&key);
    publication[896..901].copy_from_slice(&[3, 1, 0, 0, 0]);
    publication[512..515].copy_from_slice(&[0, 1, 2]);
    let mut scratch = vec![0; WORDS];
    scratch[PRIM] = 1;
    scratch[PRIM + 1] = (1 << 10) | (2 << 20);
    for (k, [x, y]) in [[-1.0_f32, -1.0], [3.0, -1.0], [-1.0, 3.0]]
        .into_iter()
        .enumerate()
    {
        let pos = [x, y, 0.5, 1.0].map(f32::to_bits);
        let at = POS + 5 * k;
        scratch[at] = 15;
        scratch[at + 1..at + 5].copy_from_slice(&pos);
        publication[4 * k..4 * k + 4].copy_from_slice(&pos);
        if clip {
            let dist = [1.0, 1.0, 1.0, -x].map(f32::to_bits);
            let source = 1296 + 5 * k;
            scratch[source] = 15;
            scratch[source + 1..source + 5].copy_from_slice(&dist);
            let dest = 910 + 4 * k;
            publication[dest..dest + 4].copy_from_slice(&dist);
        }
        for (n, &en) in masks.iter().enumerate() {
            let source = 1936 + 640 * n + 5 * k;
            let dest = 910 + 512 * (n + usize::from(clip)) + 4 * k;
            scratch[source] = en;
            let values = [(x + 1.0) / 2.0, n as f32 / 64.0, 0.25, (k + 1) as f32 / 4.0];
            for (c, value) in values.into_iter().enumerate() {
                if en & (1 << c) != 0 {
                    scratch[source + 1 + c] = value.to_bits();
                    publication[dest + c] = value.to_bits();
                } else {
                    scratch[source + 1 + c] = 0x7fc01234;
                }
            }
        }
    }
    let last = 1936 + 640 * (count - 1) + 10;
    match change {
        Change::None => {
            fixture(name, "vert", &links.reader());
            fixture(name, "frag", &fragment(count));
        }
        Change::Missing => scratch[last] = 0,
        Change::Mask => scratch[last] |= 2,
        Change::Extra => scratch[1936 + 127 * 5] = 5,
        Change::Short => publication.truncate(publication.len() - 1),
        Change::Clip => scratch[1296 + 5] = 1,
    }
    check(
        name,
        reason,
        waves,
        links.audit(waves).unwrap(),
        scratch,
        publication,
    );
}

#[test]
fn linked_triangles() {
    scene("one", 1, false, Change::None, 0);
    scene("three", 3, false, Change::None, 0);
    scene("nine", 9, false, Change::None, 0);
    scene("clip", 3, true, Change::None, 0);
}

#[test]
fn missing_last_slot() {
    scene("missing", 9, false, Change::Missing, 1 << 17);
}

#[test]
fn invalid_planes_are_transactional() {
    scene("mask", 3, false, Change::Mask, 1 << 11);
    scene("extra", 1, false, Change::Extra, 1 << 9);
    scene("short", 9, true, Change::Short, 1);
    scene("distance", 3, true, Change::Clip, 1 << 8);
}

#[test]
fn reject_stage_mismatch() {
    let plain = [1, 4, 0, 0];
    let clipped = [1, 0x44, 0x0040000f, 0];
    let exp = exports(&[5], false);
    for (read, flat, ctrl, why) in [
        (3, 0, 0, "PARAM0 channel proof"),
        (0, 0, 0, "PARAM0 channel proof"),
        (1, 1, 0, "PARAM0 FLAT_SHADE"),
        (1, 0, 1024, "PARAM0 FLAT_SHADE"),
        (1, 0, 1, "PARAM0 OFFSET"),
        (1, 0, 32, "PARAM0 DEFAULT_VAL"),
        (1, 0, 256, "PARAM0 DEFAULT_VAL"),
        (1, 0, 1 << 19, "PARAM0 input mode"),
        (17, 0, 0, "PARAM1 undeclared input"),
    ] {
        let err =
            Options::fast_links(2, plain, &exp, [read, 0, 0, 0], flat, &[ctrl], false).unwrap_err();
        assert!(err.to_string().contains(why), "{err}");
    }
    let clip = exports(&[5], true);
    let read = [1, 0, 0, 0];
    for (version, geometry, stream, last, why) in [
        (1, plain, &exp, false, "version"),
        (2, plain, &exp, true, "provoking"),
        (2, clipped, &exp, false, "POS0 controls"),
        (2, plain, &clip, false, "POS1 clip controls"),
        (
            2,
            [1, 0x44, 0x0060000f, 0],
            &clip,
            false,
            "POS1 clip controls",
        ),
        (
            2,
            [1, 0x44, 0x00400f0f, 0],
            &clip,
            false,
            "POS1 clip controls",
        ),
        (
            2,
            [1, 0x44, 0x00400001, 0],
            &clip,
            false,
            "POS1 clip controls",
        ),
        (2, [1, 4, 0, 2], &exp, false, "SPI_VS_OUT_CONFIG"),
    ] {
        let err = Options::fast_links(version, geometry, stream, read, 0, &[0], last).unwrap_err();
        assert!(err.to_string().contains(why), "{err}");
    }
    let err = Options::fast_links(2, plain, &exp, read, 0, &[], false).unwrap_err();
    assert!(err.to_string().contains("missing PARAM link"));
    let mut gap = exports(&[5, 1], false);
    gap[3][0] += 16;
    let err = Options::fast_links(2, [1, 4, 0, 2], &gap, read, 0, &[0], false).unwrap_err();
    assert!(err.to_string().contains("PARAM1 export"));
}

#[test]
fn single_clip_key_requires_matching_controls() {
    let mut stream = exports(&[5], true);
    stream[2][0] = 0xf80008d1;
    let link =
        |out| Options::fast_links(2, [1, 0x44, out, 0], &stream, [1, 0, 0, 0], 0, &[0], false);
    assert_eq!(link(0x400001).unwrap().key()[1], 1);
    for out in [0x40000f, 0x400101, 0x600001, 1] {
        let err = link(out).unwrap_err();
        assert!(err.to_string().contains("POS1 clip controls"), "{err}");
    }
}

#[test]
fn wide_masks_require_the_extended_record() {
    let mut exp = exports(&[15; 32], true);
    let geometry = [1, 0x44, 0x0040000f, 62];
    let controls: Vec<u32> = (0..32).collect();
    let link = |version: u32, stream: &[[u32; 2]], high: u32| {
        Options::fast_links(
            version,
            geometry,
            stream,
            [u32::MAX, u32::MAX, u32::MAX, high],
            0,
            &controls,
            false,
        )
    };
    let old = link(2, &exp, u32::MAX).unwrap_err();
    assert!(old.to_string().contains("publication version"));
    let full = link(3, &exp, u32::MAX).unwrap();
    let narrow = link(3, &exp, 0x7fffffff).unwrap();
    assert_eq!(full.words(), 914 + 33 * 512);
    assert_eq!(full.scratch_words(), 16 + 35 * 640);
    assert_ne!(full.extension(), narrow.extension());
    assert_ne!(full.reader(), narrow.reader());
    let slots = Options::fast_slots(2, [128; 2], [128; 2], [0x887c6a10, 0xbf900009], &exp).unwrap();
    assert_eq!(slots.words(), full.scratch_words());
    exp.push([0xf80003ff, 0]);
    assert!(
        link(3, &exp, u32::MAX)
            .unwrap_err()
            .to_string()
            .contains("PARAM count")
    );
    assert!(Options::fast_slots(2, [128; 2], [128; 2], [0x887c6a10, 0xbf900009], &exp).is_err());
}

#[test]
fn distinct_link_keys() {
    let exp = exports(&[5], false);
    let make = |read, flat| {
        Options::fast_links(
            2,
            [1, 4, 0, 0],
            &exp,
            [read, 0, 0, 0],
            flat,
            &[flat << 10],
            false,
        )
        .unwrap()
    };
    let smooth = make(1, 0);
    for other in [make(1, 1), make(5, 0)] {
        assert_ne!(smooth.key(), other.key());
        assert_ne!(smooth.audit(1).unwrap(), other.audit(1).unwrap());
        assert_ne!(smooth.reader(), other.reader());
    }
}

fn fragment(count: usize) -> Vec<u32> {
    let mut m = Module::new();
    let f = m.t_f32();
    let vec4 = m.t_vec(f, 4);
    let input = m.t_ptr(1, vec4);
    let output = m.t_ptr(3, vec4);
    let color = m.global(output, 3);
    m.deco(color, 30, &[0]);
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![4, main];
    entry.extend(str_words("main"));
    entry.push(color);
    let mut inputs = Vec::new();
    for n in 0..count {
        let var = m.global(input, 1);
        m.deco(var, 30, &[n as u32]);
        if count > 1 && n + 1 == count {
            m.deco(var, 14, &[]);
        }
        inputs.push(var);
        entry.push(var);
    }
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    inst(&mut m.modes, op::EXECUTION_MODE, &[main, 7]);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    let p = m.emit(op::LOAD, vec4, &[inputs[0]]);
    let r = m.emit(op::COMPOSITE_EXTRACT, f, &[p, 0]);
    let mut g = m.emit(op::COMPOSITE_EXTRACT, f, &[p, 2]);
    let mut b = m.c_f32(0);
    for (n, &var) in inputs.iter().enumerate().skip(1) {
        let value = m.emit(op::LOAD, vec4, &[var]);
        if n + 1 == count {
            let flat = m.emit(op::COMPOSITE_EXTRACT, f, &[value, 3]);
            g = m.emit(op::F_ADD, f, &[g, flat]);
        } else {
            let y = m.emit(op::COMPOSITE_EXTRACT, f, &[value, 1]);
            b = m.emit(op::F_ADD, f, &[b, y]);
        }
    }
    let one = m.c_f32(1.0_f32.to_bits());
    let rgba = m.emit(op::COMPOSITE_CONSTRUCT, vec4, &[r, g, b, one]);
    m.emit_void(op::STORE, &[color, rgba]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}
