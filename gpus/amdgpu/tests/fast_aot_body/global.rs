use super::*;
use relift_gpu_amdgpu::lower::fast_body::emit_keyed;

const LOAD: u32 = 0xdc30_8000;
const PAIR: u32 = 0x0a04_0001;
const VECTOR: u32 = 0x0a7d_0001;
const ROOT: u64 = 1 << 32;
const PACKED: [u32; 2] = [1 << 10 | 2 << 20, 2 | 1 << 10 | 3 << 20];

fn shader(opcode: u32, registers: u32) -> Vec<u32> {
    let mut words = program(false)[..10].to_vec();
    words.extend([0xbefe0406, opcode, registers, VM0, 0xbefe0400]);
    let leader = [
        0x887c0802, ALLOC, 0xbefe0309, PRIM, 7, 0xbf8cff0f, 0xbefe0400, POS, 0x0d0c0b0a,
    ];
    words.push(0xbf850000 | leader.len() as u32);
    words.extend(leader);
    words.push(END);
    words
}

#[test]
fn address_and_all_results_are_dependencies() {
    for registers in [PAIR, VECTOR, 0x0a7f0001] {
        let words = shader(LOAD | 2 << 18, registers);
        let c = Contract::check(graph(&words), controls()).expect("GLOBAL access proof");
        let site = c
            .graph()
            .graph()
            .nodes
            .iter()
            .position(|node| node.word == 11)
            .unwrap();
        let mut reads = vec![Scalar(126), Scalar(127), Vector(1)];
        if registers == PAIR {
            reads.extend([Scalar(4), Scalar(5)]);
        } else {
            reads.push(Vector(2));
        }
        let uses = analyze(c.graph(), 9).unwrap();
        for reg in &reads {
            assert!(uses.iter().any(|a| a.word == 11 && a.register == *reg));
        }
        assert_eq!(c.access()[site].read, reads.into_iter().collect());
        assert_eq!(c.access()[site].write, (10..14).map(Vector).collect());
        prove(c.graph()).unwrap();
        for dst in 10..14 {
            let pending = [LOAD | 2 << 18, registers, 0x7e1c0300 | dst, VM0, END];
            assert_eq!(prove(&graph(&pending)), Err("vmRead"));
        }
    }
    let first = [LOAD, PAIR];
    for (r, reason) in [
        (VECTOR, "vmOverwrite"),
        (0x0e7d0009, "vmRead"),
        (0x0e04000a, "vmRead"),
    ] {
        let code = [first[0], first[1], LOAD, r, VM0, END];
        assert_eq!(prove(&graph(&code)), Err(reason));
    }
    prove(&graph(&[LOAD, PAIR, VM0 | 1, END])).unwrap();
    assert_eq!(
        prove(&graph(&[LOAD, PAIR, VM0 | 1, 0x7e1c030a, END])),
        Err("vmRead")
    );
    assert_eq!(
        prove(&graph(&[0xf4000140, 0xfa000000, LOAD, PAIR, LG0, VM0, END])),
        Err("scalarRead")
    );
    prove(&graph(&[
        LOAD,
        PAIR,
        LOAD,
        0x0e040001,
        VM0 | 1,
        0x7e1e030a,
        VM0,
        END,
    ]))
    .unwrap();
}

#[test]
fn refuse_nearby_memory_forms() {
    let refusal = |x: u32, y: u32| {
        let words = shader(x, y);
        Contract::check(graph(&words), controls()).unwrap_err()
    };
    assert_eq!(refusal(0xdc300000, VECTOR), "FAST GLOBAL encoding");
    for bit in [12, 13, 16, 17, 25] {
        assert_eq!(refusal(LOAD | 1 << bit, PAIR), "FAST GLOBAL controls");
    }
    for bit in [8, 23] {
        assert_eq!(refusal(LOAD, PAIR | 1 << bit), "FAST GLOBAL controls");
    }
    assert_eq!(refusal(0xdc208000, PAIR), "FAST GLOBAL opcode");
    assert_eq!(refusal(LOAD, PAIR | 1 << 16), "FAST GLOBAL scalar pair");
    assert_eq!(refusal(LOAD, 0x0a6a0001), "FAST GLOBAL scalar pair");
    assert_eq!(refusal(LOAD, VECTOR | 255), "FAST GLOBAL address span");
    assert_eq!(
        refusal(LOAD | 2 << 18, 0xfd040001),
        "FAST GLOBAL result span"
    );
    assert_eq!(refusal(LOAD | 2 << 18, 0x1d040001), "FAST VGPR allocation");
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Demand {
    Valid,
    Empty,
    Past,
    Unaligned,
    Wrap,
    Split,
}

fn position(lane: usize) -> [u32; 4] {
    [
        X[lane].to_bits(),
        Y[lane].to_bits(),
        0.25_f32.to_bits(),
        1_f32.to_bits(),
    ]
}

fn inputs(m: &Conditional<'_>, width: usize, pair: bool, demand: Demand) -> [Vec<u32>; 4] {
    let stride = 32 + 66 * m.rows.len();
    let start = 48 + stride * m.waves as usize;
    let mut abi = vec![0; start];
    let mut data = Vec::new();
    let capacity = m.ranges.unwrap_or(1) as usize;
    let split = demand == Demand::Split;
    let contiguous = capacity == 1;
    let step = if contiguous { width * 4 } else { 32 };
    for lane in 0..4 {
        let bytes = (width * 4) as u32;
        let packed = data.len() as u32 * 4;
        let offset = (step * lane) as u32;
        data.extend_from_slice(&position(lane)[..width]);
        if split && lane == 3 {
            abi.extend([
                offset,
                1,
                bytes - 4,
                7,
                packed,
                offset + bytes - 4,
                1,
                4,
                7,
                packed + bytes - 4,
            ]);
        } else if !contiguous {
            abi.extend([offset, 1, bytes, 7, packed]);
        }
    }
    let length = data.len() as u32 * 4;
    if m.ranges.is_some() {
        if contiguous {
            abi.extend([0, 1, length, 7, 0]);
        }
        let count = (abi.len() - start) / 5;
        abi.resize(start + capacity * 5, 0);
        abi[34..38].copy_from_slice(&[count as u32, capacity as u32, start as u32, 0]);
        abi[42] = 2;
    } else {
        abi[34..38].copy_from_slice(&[0, 1, length, 7]);
        abi[42] = 1;
    }
    let len = abi.len() as u32;
    abi[43..48].copy_from_slice(&[len, m.waves, 9, 0xc0, m.rows.len() as u32]);
    let empty = demand == Demand::Empty;
    for (worker, row) in abi[48..start].chunks_exact_mut(stride).enumerate() {
        let w = worker as u32;
        row[..10].copy_from_slice(&[127, w, w << 24, 0, 1, w, 0, 0, 511, 511]);
        let mask = if empty { [0, 0] } else { [11, 1 << 31] };
        for (slot, &reg) in USERS.iter().enumerate() {
            row[10 + slot] = u32::from(reg);
            row[21 + slot] = [15, 0, 4, 0x7fff_fffc, 0, mask[0], mask[1], 2 << 12, 3][slot];
        }
        for (&(reg, lanes), v) in m
            .rows
            .iter()
            .zip(row[32..].as_chunks_mut::<66>().0.iter_mut())
        {
            v[0] = lanes as u32;
            v[1] = (lanes >> 32) as u32;
            for (lane, value) in v[2..].iter_mut().enumerate() {
                let active = !empty && matches!(lane, 0 | 1 | 3 | 63);
                let offset = (lane.min(3) * step) as u64;
                let mut address = if pair {
                    0x8000_0000 + offset
                } else {
                    ROOT + 4 + offset
                };
                if lane == 63 {
                    match demand {
                        Demand::Past => address += 4,
                        Demand::Unaligned => address += 1,
                        Demand::Wrap => address = 0,
                        _ => {}
                    }
                }
                *value = match reg {
                    0 => 0,
                    1 if active => address as u32,
                    2 if active => (address >> 32) as u32,
                    5 => 0,
                    7 if lane < 2 => PACKED[lane],
                    10..=13 if lane < 4 && (!active || usize::from(reg - 10) >= width) => {
                        position(lane)[usize::from(reg - 10)]
                    }
                    _ => CANARY,
                };
            }
        }
    }
    [abi, data, vec![CANARY; 901], vec![0; SCRATCH]]
}

fn check(name: &str, m: &Conditional<'_>, width: usize, pair: bool, demand: Demand) {
    let input = inputs(m, width, pair, demand);
    let mut scratch = vec![0; SCRATCH];
    let mut output = input[2].clone();
    let fault = match demand {
        Demand::Empty | Demand::Valid => 0,
        Demand::Past | Demand::Split => 1 << 19,
        Demand::Unaligned => 1 << 17,
        Demand::Wrap => 1 << 18,
    };
    if fault == 0 {
        scratch[2..2 + m.waves as usize].fill(1);
        scratch[4] = 1;
        scratch[6] = 4;
        scratch[8] = 2;
        scratch[11] = 1;
        for (k, packed) in PACKED.into_iter().enumerate() {
            let at = 16 + 5 * k;
            scratch[at..at + 2].copy_from_slice(&[1, packed]);
        }
        for (k, vertex) in output[..16].as_chunks_mut::<4>().0.iter_mut().enumerate() {
            let at = 656 + 5 * k;
            *vertex = position(k);
            scratch[at] = 15;
            scratch[at + 1..at + 5].copy_from_slice(vertex);
        }
        output[512..518].copy_from_slice(&[0, 1, 2, 2, 1, 3]);
        output[896..].copy_from_slice(&[6, 1, 0, 0, 0]);
    } else {
        scratch[..m.waves as usize].fill(fault);
        scratch[10] = 2 | 4 | 8;
        scratch[11] = 2;
    }
    let done = run(&m.compute, &input, m.waves, None);
    for (binding, expected) in [&input[0], &input[1], &output, &scratch]
        .into_iter()
        .enumerate()
    {
        let got = &done.mem.regions[binding].1;
        assert_eq!(got.len(), expected.len() * 4);
        for (word, value) in got.as_chunks::<4>().0.iter().enumerate() {
            assert_eq!(
                u32::from_le_bytes(*value),
                expected[word],
                "{name} binding {binding} word {word}"
            );
        }
    }
    let traced = run(&trace_reads(&m.compute), &input, m.waves, None);
    let mut reads = traced
        .stores
        .iter()
        .filter(|s| (BASE[1]..BASE[2]).contains(&s.addr))
        .map(|s| s.addr)
        .collect::<Vec<_>>();
    let mut wanted = Vec::new();
    if demand == Demand::Valid {
        for _ in 0..m.waves {
            for lane in [0, 1, 3, 3] {
                for component in 0..width {
                    wanted.push(BASE[1] + 4 * (lane * width + component) as u64);
                }
            }
        }
    }
    reads.sort_unstable();
    wanted.sort_unstable();
    assert_eq!(reads, wanted, "{name} payload addresses");
    for (ext, words) in [
        ("spv", &m.compute),
        ("abi", &input[0]),
        ("mem", &input[1]),
        ("in", &input[3]),
        ("pub", &output),
        ("want", &scratch),
    ] {
        fixture(name, ext, words);
    }
}

/// A large unsigned lane offset and positive displacement carry into the
/// high word. Full pointers instead subtract four. Inactive lane two has
/// a poisoned address and must retain its entry position. Lane 63 issues
/// last and can invalidate the whole wave, including lane zero's read.
#[test]
fn publication_and_preflight() {
    for (width, op) in [(1, 0), (2, 1), (3, 3), (4, 2)] {
        for pair in [false, true] {
            let (imm, registers, kind) = if pair {
                (4, PAIR, "pair")
            } else {
                (0xffc, VECTOR, "vector")
            };
            let words = shader(LOAD | op << 18 | imm, registers);
            let c = contract(&words);
            for waves in [1, 2] {
                let capacity = if width == 1 && waves == 1 {
                    1
                } else if width == 4 && waves == 2 {
                    64
                } else {
                    4
                };
                let module = emit_keyed(&c, waves, &USERS, false, None, Some(capacity)).unwrap();
                check(
                    &format!("global-{kind}{width}w{waves}"),
                    &module,
                    width,
                    pair,
                    Demand::Valid,
                );
                if !pair && width == 1 && waves == 1 {
                    check("past", &module, width, pair, Demand::Past);
                    check("unaligned", &module, width, pair, Demand::Unaligned);
                    check("underflow", &module, width, pair, Demand::Wrap);
                }
                if pair && width == 4 && waves == 2 {
                    check("split", &module, width, pair, Demand::Split);
                    check("empty-global", &module, width, pair, Demand::Empty);
                    check("cross-end", &module, width, pair, Demand::Past);
                    let legacy = emit(&c, waves, &USERS, false).unwrap();
                    check("single-window", &legacy, width, pair, Demand::Valid);
                }
            }
        }
    }
}

/// A full GLOBAL result kills the old half sibling before EXP. The loaded
/// depth then round-trips in place while the load's EXEC mask is intact.
#[test]
fn global_reuses_half_destination() {
    let mut words = shader(LOAD | 2 << 18 | 4, PAIR);
    words.insert(11, 0x7e141480);
    words.splice(15..15, [0x7e18150c, 0x7e18170c]);
    let c = contract(&words);
    for waves in [1, 2] {
        let m = emit_keyed(&c, waves, &USERS, false, None, Some(4)).unwrap();
        check(&format!("globalhalf{waves}"), &m, 4, true, Demand::Valid);
    }
    words[13] = 0x0a04000a;
    let err = Contract::check(graph(&words), controls()).unwrap_err();
    assert!(
        err.ends_with("live high half at GLOBAL_LOAD_DWORDX4"),
        "{err}"
    );
}
