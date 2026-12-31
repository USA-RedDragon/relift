//! Independent native word spans for the C test, not a second wire decoder.

use super::super::*;
use loop_pos1::ClipRecord;
use std::io::Write;

pub(in super::super::super) fn save(
    name: &str,
    bytes: &[u8],
    r: &LoopRecord,
    c: Option<&ClipRecord>,
    reason: impl Fn(&[u8]) -> Option<&'static str>,
) {
    let Some(dir) = std::env::var_os("RELIFT_AUTHORED_LOOP_WIRE") else {
        return;
    };
    let dir = std::path::PathBuf::from(dir);
    relift_cache::write_if_changed(&dir.join(format!("{name}.wire")), bytes).unwrap();
    let mut file = Vec::new();
    let profile: u32 = if c.is_some() { 2 } else { 1 };
    file.write_all(&profile.to_ne_bytes()).unwrap();
    let mut field = |v: &[u32]| {
        file.write_all(&u32::try_from(v.len()).unwrap().to_ne_bytes())
            .unwrap();
        for word in v {
            file.write_all(&word.to_ne_bytes()).unwrap();
        }
    };
    let g = &r.geometry;
    field(&[
        g.version,
        g.stage.into(),
        g.wave_size,
        g.groups,
        g.start_valid,
    ]);
    field(&g.header);
    field(&g.payload);
    field(&g.reachable);
    for m in [&g.sh, &g.context] {
        let mut words = vec![];
        for (&key, &value) in m {
            words.extend([key, value]);
        }
        field(&words);
    }
    for u in [&g.users, &g.entry_users, &g.omitted_users] {
        field(&u.iter().map(|x| *x as u32).collect::<Vec<_>>());
    }
    let mut rows = vec![];
    for &(reg, mask) in &g.rows {
        rows.extend([reg.into(), mask as u32, (mask >> 32) as u32]);
    }
    field(&rows);
    field(g.ranges.as_slice());
    field(g.math.as_slice().as_flattened());
    field(g.link_key.as_slice().as_flattened());
    field(g.link_extension.as_slice().as_flattened());
    field(&[
        g.images,
        g.image_capacity,
        g.publication_abi,
        g.scratch_words,
        g.publication_words,
        g.math_required.into(),
        g.nan_stop.into(),
    ]);
    let ids = [
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
    ];
    assert_eq!(
        g.required.len(),
        18 + usize::from(g.context.contains_key(&0x2ab))
    );
    field(&ids[..g.required.len()]);
    field(&g.reader);
    for v in &g.variants {
        let a = v.entry;
        let mut words = vec![
            v.waves, a.version, a.indices, a.values, a.vectors, a.stride, a.images, a.ranges,
            a.words,
        ];
        words.extend_from_slice(&v.compute);
        field(&words);
    }
    let f = &r.fault;
    let mut body = vec![r.version];
    body.extend(r.slots.declared);
    body.extend(r.slots.reserved);
    body.extend([
        r.sgprs,
        r.vgprs,
        r.lds_words,
        r.barrier as u32,
        r.allocation as u32,
    ]);
    body.extend([
        f.root,
        f.limit,
        f.worker_base,
        f.end_base,
        f.group,
        f.status,
        f.success,
    ]);
    field(&body);
    let mut reads = vec![];
    for b in &r.reads {
        reads.push(b.node as u32);
        reads.extend(b.pair.map(u32::from));
        reads.extend([b.descriptor, b.offset, b.destination]);
    }
    field(&reads);
    let mut guards = vec![];
    for a in &r.guards {
        let w = &a.worker;
        guards.extend([
            w.header as u32,
            w.exit as u32,
            w.latch as u32,
            w.root.into(),
            w.bound,
            w.start,
            w.turns,
            a.read as u32,
        ]);
    }
    field(&guards);
    field(
        &r.waits
            .iter()
            .flat_map(|&(n, w)| [n as u32, w])
            .collect::<Vec<_>>(),
    );
    if let Some(c) = c {
        let d = c.required;
        let a = c.layout;
        field(&[
            a.target,
            a.mask,
            a.done.into(),
            a.format,
            a.output,
            a.clip_word,
            a.param_word,
            a.params,
            d.shader_clip_distance.into(),
            d.distances,
            d.vertex_outputs,
            d.fragment_inputs,
        ]);
    } else {
        field(&[]);
    }
    let mut case = |data: &[u8], expected: &'static str| {
        let actual = reason(data).unwrap_or("accepted");
        assert_eq!(actual, expected);
        for span in [actual.as_bytes(), data] {
            file.write_all(&u32::try_from(span.len()).unwrap().to_ne_bytes())
                .unwrap();
            file.write_all(span).unwrap();
        }
    };
    case(bytes, "accepted");
    case(&bytes[..bytes.len() - 1], "FAST loop wire field");
    for (at, x, name) in [
        (4, 2u32, "FAST loop wire version"),
        (8, 3, "FAST loop wire plain profile unavailable"),
        (8, 99, "FAST loop wire profile"),
        (12, u32::MAX, "FAST loop wire extent"),
    ] {
        let mut b = bytes.to_vec();
        b[at..at + 4].copy_from_slice(&x.to_le_bytes());
        case(&b, name);
    }
    let mut b = bytes.to_vec();
    let mut at = 12;
    for _ in 0..4 {
        let words = u32::from_le_bytes(b[at..at + 4].try_into().unwrap());
        at += 4 + 4 * words as usize;
    }
    at += 4;
    b[at..at + 16].rotate_left(8);
    case(&b, "FAST loop wire field");
    b.copy_within(at..at + 8, at + 8);
    case(&b, "FAST loop wire field");
    case(&bytes.repeat(2), "FAST loop wire trailing data");
    relift_cache::write_if_changed(&dir.join(format!("{name}.pin")), &file).unwrap();
}
