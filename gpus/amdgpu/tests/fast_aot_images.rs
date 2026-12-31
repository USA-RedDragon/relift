use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::{Graph, WaveSize};
use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls, access};
use relift_gpu_amdgpu::lower::fast_body::emit_with_images;
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use relift_gpu_amdgpu::lower::fast_ready::analyze;
use relift_gpu_amdgpu::lower::fast_wait::prove;
use relift_gpu_amdgpu::lower::{
    Options,
    Register::{Scalar, Vector},
};
use relift_gpu_nv::spirv::{inst, op};
use std::collections::BTreeSet;
use std::path::PathBuf;

const END: u32 = 0xbf81_0000;
const WAIT: u32 = 0xbf8c_0000;
const X8: u32 = 0xf40c_0400;
const OFFSET: u32 = 0xfa00_0000;
const LOAD: u32 = 0xf000_0f00;
const LINE: [u32; 2] = [LOAD, 0x0004_0000];
const PAIR: [u32; 2] = [0xf000_0308, 0x0004_0000];
const NSA: [u32; 3] = [0xf000_090a, 0x0004_0000, 7];
const QUERY: [u32; 2] = [0xf038_0100, 0x0004_0605];
const ACTIVE: u64 = 0x8000_003f_0000_00ff;
const A: usize = 48 + 32 + 8 * 66;
const WORDS: usize = A + 2 + 4 * 12;
const SCRATCH: usize = 7696;

fn graph(words: &[u32]) -> OrdinaryGraph<'_> {
    let decoded = Graph::decode(Isa::Ps5, words).unwrap();
    OrdinaryGraph::compare(words, &decoded).unwrap()
}

fn fixture(name: &str, ext: &str, words: &[u32]) {
    if let Some(root) = std::env::var_os("RELIFT_AOT_IMAGES") {
        let data: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&PathBuf::from(root).join(name).with_extension(ext), &data)
            .unwrap();
    }
}

#[test]
fn image_access_and_retirement() {
    let body = [NSA[0], NSA[1], NSA[2], WAIT, END];
    let g = graph(&body);
    let rows = access(&g, 9).unwrap();
    let mut reads: BTreeSet<_> = (16..24).map(Scalar).collect();
    reads.extend([Scalar(126), Scalar(127), Vector(0), Vector(7)]);
    assert_eq!(rows[0].read, reads);
    assert_eq!(rows[0].write, [Vector(0), Vector(1)].into());
    let uses = analyze(&g, 9).unwrap();
    for reg in reads {
        assert!(uses.iter().any(|a| a.word == 0 && a.register == reg));
    }
    prove(&g).unwrap();
    assert_eq!(
        prove(&graph(&[X8, OFFSET, LOAD, LINE[1], WAIT, END])),
        Err("scalarRead")
    );
    assert_eq!(
        prove(&graph(&[X8, OFFSET, WAIT, LOAD, LINE[1], WAIT, END])),
        Ok(())
    );
    assert_eq!(
        prove(&graph(&[NSA[0], NSA[1], NSA[2], 0x7e140301, WAIT, END])),
        Err("vmRead")
    );
    assert_eq!(
        prove(&graph(&[LOAD, LINE[1], 0x7e060280, WAIT, END])),
        Err("vmOverwrite")
    );
}

#[test]
fn refuse_neighboring_forms() {
    for (site, reason) in [
        (&[0xf004_0f00, LINE[1]][..], "FAST image opcode"),
        (&[LOAD | 24, LINE[1]], "FAST LOAD dimension"),
        (&[LOAD | 0x1000, LINE[1]], "FAST LOAD controls"),
        (&[LOAD, LINE[1] | 1 << 30], "FAST LOAD controls"),
        (&[LOAD, LINE[1] | 1 << 31], "FAST LOAD controls"),
        (&[LOAD | 1 << 16, LINE[1]], "FAST LOAD controls"),
        (&[LOAD | 1 << 17, LINE[1]], "FAST LOAD controls"),
        (&[LOAD, LINE[1] | 1 << 21], "FAST LOAD controls"),
        (&[0xf000_0000, LINE[1]], "FAST LOAD mask"),
        (&[LOAD, 25 << 16], "FAST LOAD register span"),
        (&[LOAD, LINE[1] | 0xff00], "FAST LOAD register span"),
        (&[PAIR[0], PAIR[1] | 255], "FAST image operands"),
        (&[NSA[0], NSA[1], 0x0107], "FAST image operands"),
    ] {
        let err = Options::fast_image_audit(&[site]).unwrap_err();
        assert!(err.to_string().contains(reason), "{site:x?} {err}");
        let body = [site, &[WAIT, END]].concat();
        let g = graph(&body);
        assert!(access(&g, 9).is_err());
        assert!(analyze(&g, 9).is_err());
        assert!(prove(&g).is_err());
    }
}

#[test]
fn keyed_body_with_ranges() {
    let sh = [
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, (1 << 19) | 18),
    ]
    .into();
    let ctx = [
        (0x1b1, 128),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 128),
        (0x2e4, 0),
    ]
    .into();
    let controls = Controls::from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap();
    let words = [
        0xbefe0481, 0xd8340000, 0x00000504, WAIT, 0xbf8a0000, 0xd8d80000, 0x06000004, WAIT, X8,
        OFFSET, WAIT, LOAD, LINE[1], WAIT, PAIR[0], PAIR[1], WAIT, 0x887c0802, 0xbf900009,
        0xf8000941, 7, 0xf80008cf, 0x03020100, END,
    ];
    let c = Contract::check(graph(&words), controls).unwrap();
    let users = [0, 1, 2, 4, 5, 6, 7, 8, 9];
    let build = |k| emit_with_images(&c, 1, &users, false, None, Some(2), k);
    for k in [0, 5] {
        assert!(build(k).unwrap_err().contains("FAST image capacity"));
    }
    let one = build(1).unwrap();
    let two = build(2).unwrap();
    assert_eq!(
        (one.images, one.image_capacity, one.ranges),
        (3, 1, Some(2))
    );
    assert_eq!(two.image_capacity, 2);
    assert_ne!(one.compute, two.compute);
    assert_eq!(one.reader, two.reader);
    fixture("joined1", "spv", &one.compute);
    fixture("joined2", "spv", &two.compute);
    let mut invalid = words;
    invalid[14] = LOAD | 24;
    assert_eq!(
        Contract::check(graph(&invalid), controls).unwrap_err(),
        "FAST LOAD dimension"
    );
    let mut skipped = words;
    skipped[13] = 0xbf82_0002;
    let c = Contract::check(graph(&skipped), controls).unwrap();
    let dead = emit_with_images(&c, 1, &users, false, None, None, 1).unwrap();
    assert_eq!(dead.images, 1);
    fixture("dead", "spv", &dead.compute);
}

/// Add an audit-only dynamic counter to each actual OpImageFetch block.
/// Both original and instrumented modules run on the same immutable entry.
fn instrument(code: &[u32]) -> Vec<u32> {
    let mut out = code[..5].to_vec();
    let mut words = &code[5..];
    let mut zero = 0;
    let mut one = 0;
    let mut index = 0;
    let mut ptr = 0;
    let mut uint = 0;
    let mut set = BTreeSet::new();
    let mut bindings = BTreeSet::new();
    while let Some(&word) = words.first() {
        let (i, rest) = words.split_at((word >> 16) as usize);
        words = rest;
        out.extend_from_slice(i);
        match word as u16 {
            op::DECORATE if i[2] == 34 && i[3] == 0 => {
                set.insert(i[1]);
            }
            op::DECORATE if i[2] == 33 && i[3] == 3 => {
                bindings.insert(i[1]);
            }
            op::TYPE_INT if i[2..] == [32, 0] => uint = i[1],
            op::TYPE_POINTER if i[2..] == [12, uint] => ptr = i[1],
            op::CONSTANT if i[1] == uint => match i[3] {
                0 => zero = i[2],
                1 => one = i[2],
                8 => index = i[2],
                _ => (),
            },
            op::IMAGE_FETCH => {
                let scratch = *set.intersection(&bindings).next().unwrap();
                assert!(![ptr, uint, zero, one, index].contains(&0));
                let id = out[3];
                out[3] += 3;
                inst(&mut out, op::ACCESS_CHAIN, &[ptr, id, scratch, zero, index]);
                inst(&mut out, op::LOAD, &[uint, id + 1, id]);
                inst(&mut out, op::I_ADD, &[uint, id + 2, id + 1, one]);
                inst(&mut out, op::STORE, &[id, id + 2]);
            }
            _ => (),
        }
    }
    assert!(out.len() > code.len());
    out
}

#[derive(Clone, Copy, PartialEq)]
enum Mode {
    One,
    Two,
    Pair,
    Nsa,
    Rgb,
    Query,
    Miss(usize),
    Null,
    Duplicate,
    WrongClass,
    Empty,
    SecondMiss,
    WrongTail,
    Oob,
}

fn descriptor(dim: u32, id: u32) -> [u32; 12] {
    [
        id,
        (1 << 30) | (56 << 20),
        0x8000_0000 | (dim << 14),
        ((8 + dim) << 28) | 0xfac,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
    ]
}

fn run(name: &str, mode: Mode) {
    use Mode::*;
    let dim = u32::from(matches!(mode, Pair | Nsa));
    let sites: &[&[u32]] = match mode {
        Two | SecondMiss => &[&LINE, &[LOAD, 0x0004_0404]],
        Query => &[&QUERY, &LINE],
        Pair => &[&PAIR],
        Nsa => &[&NSA],
        Rgb => &[&[0xf000_0700, LINE[1]]],
        _ => &[&LINE],
    };
    let code = Options::fast_image_audit(sites).unwrap();
    let counted = instrument(&code);
    let mut entry = vec![0; WORDS];
    entry[34..38].copy_from_slice(&[0x1000, 0, 96, 7]);
    entry[42..48].copy_from_slice(&[1, WORDS as u32, 1, 7, 0xc0, 8]);
    let mask = if mode == Empty { 0 } else { ACTIVE };
    entry[48..58].copy_from_slice(&[
        127,
        0,
        0,
        mask as u32,
        (mask >> 32) as u32,
        0,
        0,
        0,
        127,
        127,
    ]);
    entry[58..65].copy_from_slice(&[0, 1, 2, 4, 5, 6, 7]);
    entry[69] = 0x1000;
    entry[A..A + 2].copy_from_slice(&[1, 1 << dim]);
    let mut d = descriptor(dim, 0x100);
    let other = descriptor(dim, 0x200);
    let slot = A + 2 + 12;
    entry[slot..slot + 12].copy_from_slice(&d);
    entry[slot + 24..slot + 36].copy_from_slice(&other);
    let mut memory = [d, other].concat();
    match mode {
        Miss(k) => entry[slot + k] ^= 1,
        Null => {
            memory[..8].fill(0);
            entry[A + 2..slot].copy_from_slice(&descriptor(dim, 0x300));
            entry[slot + 12..slot + 24].copy_from_slice(&descriptor(dim, 0x400));
        }
        Duplicate => entry[A + 2..slot].copy_from_slice(&d),
        WrongClass => {
            d[3] = 0x9000_0fac;
            memory[..12].copy_from_slice(&d);
            entry[slot..slot + 12].copy_from_slice(&d);
        }
        Empty => memory.fill(0),
        SecondMiss => memory[19] ^= 1,
        WrongTail => entry[slot + 11] = 1,
        _ => (),
    }
    let mut texels = Vec::<u32>::new();
    for pixels in [
        [0xffff_ffff; 4],
        [0xff00_00ff, 0x0000_ff00, 0xffff_0000, 0xff00_ffff],
        [0; 4],
        [0x00ff_ffff, 0xffff_00ff, 0x0000_ffff, 0xff00_0000],
    ] {
        texels.extend_from_slice(&pixels[..2 + 2 * dim as usize]);
    }
    let fail = matches!(
        mode,
        Miss(_) | Null | Duplicate | WrongClass | SecondMiss | WrongTail
    );
    let mut expected = vec![0u32; SCRATCH];
    expected[0] = u32::from(fail) << 10;
    expected[2] = u32::from(!fail);
    let mut fetches = 0;
    for lane in 0..64 {
        let x = if mode == Oob {
            2
        } else {
            [0, 1, 2, u32::MAX, 0, 1, 0, 1][lane % 8]
        };
        let y = [0, 0, 1, 1, 1, 1, 2, u32::MAX][lane % 8];
        let mut regs = [
            x,
            if mode == Pair { y } else { 7 },
            0xdead_beef,
            0xdead_cafe,
            1 - (lane as u32 & 1),
            0,
            0xaaaa_aaaa,
            y,
        ];
        for (row, &v) in entry[80..A].as_chunks_mut::<66>().0.iter_mut().zip(&regs) {
            row[..2].fill(u32::MAX);
            row[2 + lane] = v;
        }
        if mask & (1 << lane) != 0 && (!fail || mode == SecondMiss) {
            if mode == Query {
                regs[6] = 2;
            }
            let axes = if dim == 1 { y } else { 0 };
            let (channels, repeat): (&[usize], bool) = match mode {
                Pair => (&[0, 1], false),
                Nsa => (&[0, 3], false),
                Rgb => (&[0, 1, 2], false),
                _ => (&[0, 1, 2, 3], mode == Two),
            };
            for pass in 0..=usize::from(repeat) {
                let u = regs[pass * 4];
                let pixel = if u < 2 && axes < 2 {
                    fetches += 1;
                    texels[(1 + 2 * pass) * (2 + 2 * dim as usize) + (u + 2 * axes) as usize]
                } else {
                    0
                };
                for (out, &c) in channels.iter().enumerate() {
                    regs[pass * 4 + out] = if pixel >> (8 * c) & 255 == 0 {
                        0
                    } else {
                        1.0_f32.to_bits()
                    };
                }
            }
        }
        for (reg, value) in regs.into_iter().enumerate() {
            expected[16 + 64 * reg + lane] = value;
        }
    }
    let mut input = vec![WORDS as u32, 24, 901, SCRATCH as u32];
    input.extend(entry);
    input.extend(memory);
    input.resize(input.len() + 901 + SCRATCH, 0);
    input.extend(texels);
    fixture(name, "in", &input);
    fixture(name, "spv", &code);
    fixture(name, "want", &expected);
    expected[8] = fetches;
    fixture(name, "trace", &counted);
    fixture(name, "counted", &expected);
}

#[test]
fn exact_image_fixtures() {
    use Mode::*;
    for (name, mode) in [
        ("one", One),
        ("two", Two),
        ("pair", Pair),
        ("nsa", Nsa),
        ("rgb", Rgb),
        ("query", Query),
        ("null", Null),
        ("duplicate", Duplicate),
        ("class", WrongClass),
        ("empty", Empty),
        ("late", SecondMiss),
        ("tail", WrongTail),
        ("oob", Oob),
    ] {
        run(name, mode);
    }
    for k in 0..8 {
        run(&format!("miss{k}"), Miss(k));
    }
}
