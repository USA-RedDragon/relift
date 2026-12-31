use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::{Graph, WaveSize};
use relift_gpu_amdgpu::lower::Register::{Scalar, Vector};
use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls};
use relift_gpu_amdgpu::lower::fast_body::{Conditional, emit, requirements};
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use relift_gpu_amdgpu::lower::fast_ready::{Verdict, analyze};
use relift_gpu_amdgpu::lower::fast_wait::prove;
use relift_gpu_nv::spirv::{inst, op};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::collections::{HashMap, HashSet};
use std::path::PathBuf;

#[path = "fast_aot_body/cap.rs"]
mod cap;
#[path = "fast_aot_body/dispatch.rs"]
mod dispatch;
#[path = "fast_aot_body/fourth.rs"]
mod fourth;
#[path = "fast_aot_body/global.rs"]
mod global;

#[path = "fast_aot_body/groupfree.rs"]
mod groupfree;

#[path = "fast_aot_body/last.rs"]
mod last;

#[path = "fast_aot_body/loops.rs"]
mod loops;
#[path = "fast_aot_body/modes.rs"]
mod modes;

#[path = "fast_aot_body/turnguard.rs"]
mod turnguard;

#[path = "fast_aot_body/unit.rs"]
mod unit;

#[path = "fast_aot_body/unit_positions.rs"]
mod unit_positions;

#[path = "fast_aot_body/wide.rs"]
mod wide;

const END: u32 = 0xbf810000;
const VM0: u32 = 0xbf8c3f70;
const LG0: u32 = 0xbf8cc07f;
const ONE: u32 = 0xbefe0481;
const FULL: u32 = 0xbefe04c1;
const BARRIER: u32 = 0xbf8a0000;
const ALLOC: u32 = 0xbf900009;
const PRIM: u32 = 0xf8000941;
const POS: u32 = 0xf80008cf;
const TYPED: u32 = 0xe8001000 | (22 << 19);
const DATA: u32 = 0x80010401;

fn graph(words: &[u32]) -> OrdinaryGraph<'_> {
    let decoded = Graph::decode(Isa::Ps5, words).unwrap();
    OrdinaryGraph::compare(words, &decoded).unwrap()
}

fn controls() -> Controls {
    with_users(9)
}

fn with_users(count: u32) -> Controls {
    configured(count, false)
}

fn controls_for(linked: bool) -> Controls {
    configured(9, linked)
}

fn configured(count: u32, linked: bool) -> Controls {
    output_controls(count, linked, if linked { 4 } else { 128 })
}

fn output_controls(count: u32, linked: bool, config: u32) -> Controls {
    export_controls(count, if linked { 15 } else { 0 }, config)
}

fn clip_controls(count: u32, mask: u32) -> Controls {
    export_controls(count, mask, if mask == 0 { 128 } else { 4 })
}

fn export_controls(count: u32, mask: u32, config: u32) -> Controls {
    let linked = mask != 0;
    let sh = [
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, (1 << 19) | ((count & 31) << 1) | ((count >> 5) << 27)),
    ]
    .into();
    let ctx = [
        (0x1b1, config),
        (0x1c3, if linked { 0x44 } else { 4 }),
        (0x207, if linked { 0x400000 | mask } else { 0 }),
        (0x1c2, 1),
        (0x2d3, 128),
        (0x2e4, 0),
    ]
    .into();
    Controls::from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap()
}

fn contract(words: &[u32]) -> Contract<'_> {
    Contract::check(graph(words), controls()).unwrap()
}

#[test]
fn typed_effects_precede_writes_and_waits() {
    let tfe = [TYPED, DATA | 1 << 23, VM0, END];
    assert_eq!(analyze(&graph(&tfe), 9), Err("effect"));
    assert_eq!(prove(&graph(&tfe)), Err("bufferControls"));
    let use4 = 0x7e140304;
    let words = [ONE, TYPED, DATA, VM0, FULL, use4, END];
    let g = graph(&words);
    let uses = analyze(&g, 9).unwrap();
    for reg in [
        Scalar(4),
        Scalar(5),
        Scalar(6),
        Scalar(7),
        Scalar(126),
        Scalar(127),
        Vector(1),
    ] {
        assert!(uses.iter().any(|a| a.word == 1 && a.register == reg));
    }
    assert!(
        uses.iter()
            .any(|a| a.word == 5 && a.register == Vector(4) && a.verdict == Verdict::Entry(!1))
    );
    prove(&g).unwrap();
    assert_eq!(prove(&graph(&[TYPED, DATA, use4, VM0, END])), Err("vmRead"));
    assert_eq!(
        prove(&graph(&[
            0xf40001c0, 0xfa000000, TYPED, DATA, VM0, LG0, END
        ])),
        Err("scalarRead")
    );
}

/// Only the leader takes the load arm. Its final scalar, typed buffer and
/// LDS results are disjoint from the enabled exports. The scalar address
/// moves from the last granted dword to the first ungranted one.
#[test]
fn unread_at_end_preserves_access() {
    for (extra, name) in [
        (Extra::Unread, "unread"),
        (Extra::UnreadDenied, "unread_oob"),
    ] {
        let words = extended(false, extra);
        let c = contract(&words);
        for waves in [1, 2] {
            let module = emit(&c, waves, &USERS, false).unwrap();
            Case {
                extra,
                ..Case::default()
            }
            .check(&format!("{name}{waves}"), &module);
        }
    }
}

#[test]
fn measured_unary_keeps_the_bank_obligation() {
    let modified = [
        ONE,
        0xd8340000,
        0x00000504,
        LG0,
        BARRIER,
        0xd8d80000,
        0x06000004,
        LG0,
        (8 << 25) | (3 << 17) | (2 << 9) | 249,
        0x0606_c602,
        0x887c1110,
        ALLOC,
        PRIM,
        7,
        POS,
        0x03020100,
        END,
    ];
    let measured = contract(&modified);
    assert!(!measured.open().math_table_required);
    assert!(measured.access()[6].read.contains(&Vector(2)));
    assert!(measured.access()[6].write.contains(&Vector(3)));
    prove(measured.graph()).unwrap();
    analyze(measured.graph(), 9).unwrap();
    for op in [46, 51, 53, 54] {
        let words = [
            ONE,
            0xd8340000,
            0x00000504,
            LG0,
            BARRIER,
            0xd8d80000,
            0x06000004,
            LG0,
            0x7e000106 | op << 9,
            0x887c1110,
            ALLOC,
            PRIM,
            7,
            POS,
            0x03020100,
            END,
        ];
        let c = contract(&words);
        assert_eq!(c.open().math_table_required, op != 51);
        if op != 51 {
            let err = emit(&c, 1, &USERS, false).unwrap_err();
            assert!(err.contains("math table required"), "{err}");
        }
        analyze(c.graph(), 9).unwrap();
        prove(c.graph()).unwrap();
    }
}
const USERS: [u8; 9] = [0, 1, 2, 4, 5, 6, 7, 8, 9];
const BASE: [u64; 4] = [0x10000, 0x20000, 0x30000, 0x50000];
const CANARY: u32 = 0xdec0_adde;
const SCRATCH: usize = 7696;
const X: [f32; 4] = [-1.0, 0.0, -1.0, 0.0];
const Y: [f32; 4] = [-1.0, -1.0, 1.0, 1.0];

/// Worker zero broadcasts Z. SCC skips the write and all exports on the
/// other worker. VCCZ skips the whole load arm; otherwise the oldest of
/// two outstanding loads feeds a MOV under VM_CNT(1). Capture both OR
/// inputs before clobbering the vertex count register prior to SENDMSG.
fn program(clobber: bool) -> Vec<u32> {
    extended(clobber, Extra::Plain)
}

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Extra {
    #[default]
    Plain,
    Product,
    Half,
    Nan,
    Compare,
    Image,
    Invalid,
    Linked,
    Ranges,
    DenyTable,
    Hole,
    Unread,
    UnreadDenied,
}

fn extended(clobber: bool, extra: Extra) -> Vec<u32> {
    let mut loads = vec![0xbe8c0304, 0xbe8d0305, 0xbe8e0306, 0xbe8f0307];
    if clobber {
        loads.push(0xbe8f0380);
    }
    loads.extend([
        TYPED,
        0x80030e01,
        0xe0301004,
        0x80030f01,
        VM0 | 1,
        0x7e14030e,
        VM0,
        0x7e16030f,
        0xf4000502,
        0xfa000014,
        LG0,
        0x7e180214,
    ]);
    match extra {
        Extra::Half | Extra::Nan => loads.extend([
            0x7e20_0280,
            0x7e20_14f9,
            0x0006_1406,
            0xcc21_0010,
            272 | 268 << 9 | 262 << 18 | 1 << 27,
            0x7e0c_16f9,
            0x0004_0610,
        ]),
        Extra::Compare => loads.extend([
            0xbeea_0480,
            0x7c00_0000 | 13 << 17 | 106 << 9 | 249,
            0x8686_eaf2,
            0x8a98_806a,
            0x7e0c_0218,
        ]),
        Extra::Image | Extra::Invalid => {
            loads.extend([0xf40c_0602, 0xfa00_0020, LG0, 0xf038_0108, 0x0006_0600, VM0])
        }
        Extra::Ranges | Extra::DenyTable | Extra::Hole => {
            let offset = loads.iter_mut().find(|w| **w == 0xfa00_0014).unwrap();
            *offset = 0xfa00_1014;
        }
        Extra::Unread | Extra::UnreadDenied => {
            let offset = if extra == Extra::Unread { 28 } else { 32 };
            loads.extend([
                0xf4000542,
                0xfa000000 | offset,
                TYPED,
                0x80031001,
                0xd8d80000,
                0x11000000,
            ]);
        }
        Extra::Plain | Extra::Linked | Extra::Product => {}
    }
    let mut leader = vec![0xbf860000 | loads.len() as u32];
    leader.extend(loads);
    leader.extend([
        0x887c0802, 0xbe820380, ALLOC, 0xbefe0309, PRIM, 7, 0xbf8cff0f, 0xbefe0400, POS, 0x0c060b0a,
    ]);
    if extra == Extra::Linked {
        let pos = leader.iter_mut().find(|w| **w == POS).unwrap();
        *pos = 0xf800_00cf;
        leader.extend([
            0xf800_08df,
            0x0c0c_0c0c,
            0xf800_020f,
            0x0c06_0b0a,
            0xf800_021f,
            0x0c06_0b0a,
            0xf800_022f,
            0x0c06_0b0a,
        ]);
    }
    let mut words = vec![
        ONE,
        0xbf850003,
        0xd8340000,
        0x00000500,
        LG0,
        BARRIER,
        0xbefe0400,
        0xd8d80000,
        0x06000000,
        LG0,
        0xbf850000 | leader.len() as u32,
    ];
    words.extend(leader);
    words.push(END);
    words
}

#[derive(Clone, Copy, Default)]
struct Case {
    extra: Extra,
    skip: bool,
    empty: bool,
    late: bool,
    denied: bool,
    clobber: bool,
    bad_index: bool,
    mul_nan: bool,
    clip_x: bool,
    clip_xy: bool,
    modes: bool,
    copied: bool,
    wide: bool,
    offset: Option<(u32, usize)>,
    peer_denied: bool,
    signed: bool,
    turns: Option<u32>,
    split_root: bool,
    stores: Option<unit::stores::Issues>,
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}
fn fixture(name: &str, ext: &str, words: &[u32]) {
    if let Some(root) = std::env::var_os("RELIFT_BODY_FIXTURES") {
        let path = PathBuf::from(root).join(name).with_extension(ext);
        relift_cache::write_if_changed(&path, &bytes(words)).unwrap();
    }
}

/// Instrument an SPVI-only copy. Mirror each binding-1 load back to its
/// source so the store log counts actual reads. Never submit this copy.
fn trace_reads(module: &[u32]) -> Vec<u32> {
    let mut copy = module[..5].to_vec();
    let mut binding = None;
    let mut pointers = HashSet::new();
    let mut words = &module[5..];
    while let Some(&word) = words.first() {
        let (i, rest) = words.split_at((word >> 16) as usize);
        words = rest;
        copy.extend_from_slice(i);
        match word as u16 {
            op::DECORATE if i[2] == 33 && i[3] == 1 => {
                assert!(binding.replace(i[1]).is_none());
            }
            op::ACCESS_CHAIN if Some(i[3]) == binding => {
                pointers.insert(i[2]);
            }
            op::LOAD if pointers.contains(&i[3]) => inst(&mut copy, op::STORE, &[i[3], i[2]]),
            _ => {}
        }
    }
    assert!(!pointers.is_empty());
    copy
}

fn bank() -> Vec<u8> {
    use relift_gpu_amdgpu::lower::GFX_TRIG_WORDS;
    let log = include_str!("../../../runtime/guests/orbis/logexp_table.inc")
        .split_whitespace()
        .map(|w| w.strip_suffix(',').unwrap().parse::<u32>().unwrap());
    let rsq = include_str!("../../../runtime/guests/orbis/rsq_table.inc")
        .lines()
        .skip(1)
        .flat_map(str::split_whitespace)
        .map(|w| {
            u32::from_str_radix(
                w.strip_prefix("0x").unwrap().strip_suffix("u,").unwrap(),
                16,
            )
            .unwrap()
        });
    let mut data: Vec<u8> = log.chain(rsq).flat_map(u32::to_le_bytes).collect();
    let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../guests/orbis/stage/data");
    for name in ["cos-table.zst", "sin-table.zst"] {
        let file = std::fs::File::open(root.join(name)).unwrap();
        data.extend(zstd::decode_all(file).unwrap());
    }
    assert_eq!(data.len(), GFX_TRIG_WORDS as usize * 4);
    if let Some(root) = std::env::var_os("RELIFT_BODY_FIXTURES") {
        relift_cache::write_if_changed(&PathBuf::from(root).join("bank"), &data).unwrap();
    }
    data
}

fn run(
    code: &[u32],
    inputs: &[Vec<u32>; 4],
    waves: u32,
    table: Option<&[u8]>,
) -> relift_gpu_spvi::group::Done {
    let mut env = Env {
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
    let mut memory = Memory {
        regions: BASE
            .into_iter()
            .zip(inputs.iter().map(|v| bytes(v)))
            .collect(),
    };
    if let Some(data) = table {
        env.uniforms.insert((1, 2), 0x70000);
        memory.regions.push((0x70000, data.to_vec()));
    }
    let done = run_workgroup(
        code,
        &env,
        &Memory { regions: vec![] },
        memory,
        [waves, 1, 1],
        1,
        2_000_000,
    )
    .unwrap();
    assert!(done.notes.is_empty(), "{:?}", done.notes);
    done
}

impl Case {
    fn check(self, name: &str, module: &Conditional<'_>) {
        let waves = module.waves;
        let stride = 32 + 66 * module.rows.len();
        let len = 48 + stride * waves as usize;
        let mut abi = vec![0; len];
        let mut data: Vec<u32> = X
            .into_iter()
            .zip(Y)
            .flat_map(|(x, y)| [x.to_bits(), y.to_bits()])
            .collect();
        if let Some(turns) = self.turns {
            data.extend([0x1030, 0, 8, 0x3001_4fac, turns, 0.5_f32.to_bits()]);
        }
        if self.stores.is_some() {
            data.extend(unit::stores::DESCRIPTOR);
        }
        if self.offset.is_some() && module.ranges.is_none() {
            data.push(12);
        }
        if self.denied {
            data.truncate(6);
        }
        if self.skip {
            data.fill(CANARY);
        }
        if matches!(self.extra, Extra::Image | Extra::Invalid) {
            data.extend([
                u32::MAX,
                0x84d0_00ff,
                0x8001_000a,
                if self.extra == Extra::Image {
                    0x9004_1fac
                } else {
                    0x8004_1fac
                },
                0,
                64,
                0,
                0,
            ]);
        }
        abi[34..38].copy_from_slice(&[
            0x1000,
            0,
            data.len() as u32 * 4,
            if self.skip { 0 } else { 7 },
        ]);
        let count = module.entry_users.len() as u32;
        abi[42..48].copy_from_slice(&[1, len as u32, waves, count, 0xc0, module.rows.len() as u32]);
        if let Some(capacity) = module.ranges {
            assert_eq!(capacity, 2);
            data.push(1_f32.to_bits());
            abi[34..38].copy_from_slice(&[2, capacity, len as u32, 0]);
            abi[42] = 2;
            abi[43] += 10;
            abi.extend([
                0x1000,
                0,
                32,
                7,
                0,
                if self.extra == Extra::Hole {
                    0x2018
                } else {
                    0x2014
                },
                0,
                4,
                if self.extra == Extra::DenyTable { 3 } else { 7 },
                32,
            ]);
        }
        let (vertices, triangles, mask, prim_mask) = if self.empty {
            (0, 0, 0, 0)
        } else {
            (4, 2, 15, 3)
        };
        let table = module.math_bank.then(bank);
        let payload = if self.extra == Extra::Nan {
            f32::from_bits(0x7fc0_1234)
        } else if module.math_bank {
            2.0_f32
        } else if self.skip {
            0.5_f32
        } else {
            0.25_f32
        }
        .to_bits();
        let z = match self.extra {
            Extra::Half => 0.5_f32.to_bits(),
            Extra::Product => 0.125_f32.to_bits(),
            Extra::Compare => 15,
            Extra::Image => 21,
            _ if module.math_bank => 0x3f3504f3,
            _ => payload,
        };
        let packed = [
            1 << 10 | 2 << 20,
            2 | 1 << 10 | if self.bad_index { 4 << 20 } else { 3 << 20 },
        ];
        for (worker, row) in abi[48..].chunks_exact_mut(stride).enumerate() {
            let w = worker as u32;
            row[..10].copy_from_slice(&[
                127,
                w,
                w << 24,
                0,
                1,
                w,
                0,
                u32::from(!self.skip),
                (1 << count) - 1,
                (1 << count) - 1,
            ]);
            for (slot, &reg) in module.entry_users.iter().enumerate() {
                row[10 + slot] = u32::from(reg);
                row[21 + slot] = match reg {
                    0 => mask,
                    10 if self.split_root && worker == 1 => 0x1004,
                    10 if self.turns.is_some() => 0x1000,
                    11 if self.turns.is_some() => 0,
                    10 if self.extra == Extra::Product => mask,
                    11 if self.extra == Extra::Product => 0,
                    5 if self.modes => 8 << 16,
                    6 if self.modes => 4,
                    7 if self.modes => 0x0001_4fac,
                    1 | 5 => 0,
                    2 => vertices,
                    4 => 0x1000,
                    6 => 32,
                    7 => 0x3001_4fac,
                    8 => triangles << 12,
                    9 => prim_mask,
                    _ => CANARY,
                };
            }
            for (&(reg, lanes), v) in module
                .rows
                .iter()
                .zip(row[32..].as_chunks_mut::<66>().0.iter_mut())
            {
                v[0] = lanes as u32;
                v[1] = (lanes >> 32) as u32;
                for (lane, value) in v[2..].iter_mut().enumerate() {
                    *value = match reg {
                        0 => u32::from(self.late && worker == 1) * 4,
                        18 if self.signed => {
                            let n = self.turns.unwrap();
                            if lane == 3 { n } else { n.min(8 * lane as u32) }
                        }
                        1 if self.modes => lane as u32,
                        1 => 8 * lane as u32,
                        5 if self.stores.is_some() => u32::from(
                            self.stores
                                .is_some_and(|s| s.active[worker] & (1_u64 << lane) == 0),
                        ),
                        5 if worker == 0 && lane == 0 => payload,
                        7 if lane < 2 => packed[lane],
                        8 if self.mul_nan && worker == 1 && lane == 2 => 0x7f800001,
                        8 if worker == 1 && lane == 2 => 0x80800000,
                        8 => 0x80800001,
                        9 => 0x3f7fffff,
                        10 if self.skip && lane < 4 => X[lane].to_bits(),
                        11 if self.skip && lane < 4 => Y[lane].to_bits(),
                        12 if self.skip => 1_f32.to_bits(),
                        _ => CANARY,
                    };
                }
            }
        }
        let scratch = if self.wide { 16 + 35 * 640 } else { SCRATCH };
        let scratch = if self.stores.is_some() {
            scratch + 9 * 64 * waves as usize
        } else {
            scratch
        };
        assert_eq!(module.scratch_words as usize, scratch);
        let mut want = vec![0; scratch];
        let capacity = module.publication_words as usize;
        let mut publication = vec![CANARY; capacity];
        let mut reason = 0;
        let stop = match self.extra {
            _ if self.split_root => 10 << 12,
            _ if self.turns.is_some_and(|n| n > 64) => 9 << 12,
            Extra::Nan => 1 << 11,
            Extra::Invalid => 1 << 10,
            Extra::DenyTable | Extra::Hole | Extra::UnreadDenied => 1 << 19,
            _ if self.denied => 1 << 23,
            _ if self.clobber => 1 << 20,
            _ => self.offset.map_or(0, |(fault, _)| fault),
        };
        if stop != 0 {
            want[0] = stop;
            reason = 2 | 4 | 8;
        } else {
            want[2] = 1;
            want[4] = 1;
            want[6] = vertices;
            want[8] = triangles;
            for (k, &raw) in packed.iter().take(triangles as usize).enumerate() {
                let at = 16 + k * 5;
                want[at] = 1;
                want[at + 1] = raw;
            }
            for k in 0..vertices as usize {
                let at = 656 + k * 5;
                let lane_z = match self.turns {
                    Some(n) if self.signed && k == 3 && n > 0 => 0.5_f32.to_bits() + (n - 1),
                    Some(n) if n > 0 && k > 0 => 0.5_f32.to_bits() + (n.min(8 * k as u32) - 1),
                    _ => z,
                };
                let pos = [X[k].to_bits(), Y[k].to_bits(), lane_z, 1_f32.to_bits()];
                want[at] = 15;
                want[at + 1..at + 5].copy_from_slice(&pos);
                publication[k * 4..k * 4 + 4].copy_from_slice(&pos);
            }
            if !self.empty {
                publication[512..518].copy_from_slice(&[0, 1, 2, 2, 1, 3]);
            }
            if self.wide {
                wide::expected(module, &mut want, &mut publication);
            }
            if self.extra == Extra::Linked || self.clip_x {
                let clip = match (self.clip_x, self.clip_xy) {
                    (true, _) => 1,
                    (_, true) => 3,
                    _ => 15,
                };
                let key = [2, clip, 3, 0xfff, 0, 3, 4, 0xfff, 0];
                assert_eq!(module.link_key, Some(key));
                assert_eq!(capacity, 910 + 512 * 4);
                publication[901..910].copy_from_slice(&key);
                for plane in 0..4 {
                    for k in 0..4 {
                        if plane == 0 && self.clip_xy {
                            let at = 16 + 2 * 640 + k * 5;
                            let pair = [1_f32.to_bits(), Y[k].to_bits()];
                            want[at] = 3;
                            want[at + 1..at + 3].copy_from_slice(&pair);
                            publication[910 + k * 4..912 + k * 4].copy_from_slice(&pair);
                            continue;
                        }
                        if plane == 0 && self.clip_x {
                            let at = 16 + 2 * 640 + k * 5;
                            want[at] = 1;
                            want[at + 1] = Y[k].to_bits();
                            publication[910 + k * 4] = Y[k].to_bits();
                            continue;
                        }
                        let value = if plane == 0 {
                            [1_f32.to_bits(); 4]
                        } else {
                            [X[k].to_bits(), Y[k].to_bits(), z, 1_f32.to_bits()]
                        };
                        let at = 16 + (plane + 2) * 640 + k * 5;
                        want[at] = 15;
                        want[at + 1..at + 5].copy_from_slice(&value);
                        let dest = 910 + plane * 512 + k * 4;
                        publication[dest..dest + 4].copy_from_slice(&value);
                    }
                }
            }
            publication[896..901].copy_from_slice(&[triangles * 3, 1, 0, 0, 0]);
        }
        if waves == 2 {
            want[3] = 1;
        }
        if self.split_root {
            want[1] = stop;
            want[3] = 0;
        }
        if self.late || self.mul_nan {
            want[1] = if self.mul_nan { 1 << 11 } else { 1 << 12 };
            want[3] = 0;
            reason = 2 | 4;
        }
        if self.peer_denied {
            want[1] = 1 << 23;
            want[3] = 0;
            reason = 2 | 4;
        }
        if let Some(stores) = self.stores {
            reason |= stores.expected(waves, &mut want, &mut publication);
        }
        if self.bad_index {
            reason = 128;
        }
        if reason != 0 {
            publication.fill(CANARY);
        }
        want[10] = reason;
        want[11] = if reason == 0 { 1 } else { 2 };
        let (compute, abi, data) = if self.copied {
            modes::copied(name, module, abi, data)
        } else {
            (module.compute.as_slice(), abi, data)
        };
        let inputs = [abi, data, vec![CANARY; capacity], vec![0; scratch]];
        if self.wide {
            wide::short_buffers(module, &inputs);
        }
        let done = run(compute, &inputs, waves, table.as_deref());
        if reason != 0 {
            assert!(
                !done
                    .stores
                    .iter()
                    .any(|s| (BASE[2]..BASE[3]).contains(&s.addr)),
                "{name}: premature publication"
            );
        }
        let expected = [&inputs[0], &inputs[1], &publication, &want];
        for (binding, words) in expected.into_iter().enumerate() {
            let got = &done.mem.regions[binding].1;
            assert_eq!(got.len(), 4 * words.len());
            for (k, word) in got.as_chunks::<4>().0.iter().enumerate() {
                assert_eq!(
                    u32::from_le_bytes(*word),
                    words[k],
                    "{name} binding {binding} word {k}"
                );
            }
        }
        let traced = run(&trace_reads(compute), &inputs, waves, table.as_deref());
        let reads = traced
            .stores
            .iter()
            .filter(|s| (BASE[1]..BASE[2]).contains(&s.addr))
            .count();
        let expected_reads = match self.extra {
            _ if self.stores.is_some() && self.turns.is_some() => {
                unit::stores::storeloops::check_trace(&traced, waves, &want);
                14 + 4 * waves as usize + self.turns.filter(|&n| n <= 64).unwrap_or(0) as usize
            }
            _ if self.stores.is_some() => 9 + 4 * waves as usize,
            _ if self.signed => 14 + self.turns.unwrap().min(64) as usize,
            _ if self.split_root => 0,
            _ if self.turns.is_some() => 14 + self.turns.filter(|&n| n <= 64).unwrap_or(0) as usize,
            Extra::DenyTable => 0,
            Extra::Hole => 8,
            Extra::Unread => 14,
            Extra::Image | Extra::Invalid => 17,
            _ if self.denied || self.clobber || self.skip => 0,
            _ if self.modes => 16,
            _ => self.offset.map_or(9, |(_, reads)| reads),
        };
        assert_eq!(reads, expected_reads, "{name}: window reads");
        for (ext, words) in [
            ("spv", compute),
            ("abi", &inputs[0]),
            ("mem", &inputs[1]),
            ("in", &inputs[3]),
            ("pub", &publication),
            ("want", &want),
        ] {
            fixture(name, ext, words);
        }
    }
}

/// The leader broadcasts 1/4. Save the supplied mask, double its squared
/// depth into v16, widen EXEC, then restore before reading the product.
#[test]
fn compact_users_and_saved_product() {
    let mut words = program(false);
    assert_eq!(words[6], 0xbefe0400);
    words[6] = 0xbefe040a;
    let product = (8 << 25) | (16 << 17) | (6 << 9) | 249;
    words.splice(
        10..10,
        [
            0xbe90047e, product, 0x06064606, FULL, 0xbefe0410, 0x7e0c0310,
        ],
    );
    let users = [10, 0, 1, 2, 4, 5, 6, 12, 7, 11, 8, 9];
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    let required = requirements(&c).unwrap();
    assert_eq!(required.scalars, [0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11]);
    assert!(required.rows.iter().all(|&(r, _)| r != 16));
    for waves in [1, 2] {
        let module = emit(&c, waves, &users, false).unwrap();
        assert_eq!(module.users, users);
        assert_eq!(module.entry_users, [10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 9]);
        assert_eq!(module.unsupplied_users, [12]);
        assert!(module.open.runtime_nan_stop_required);
        Case {
            extra: Extra::Product,
            ..Case::default()
        }
        .check(&format!("saved{waves}"), &module);
    }
    words[12] |= 1 << 13;
    let clamped = Contract::check(graph(&words), with_users(12)).unwrap();
    for waves in [1, 2] {
        let module = emit(&clamped, waves, &users, false).unwrap();
        assert!(!module.open.runtime_nan_stop_required);
    }
    words.insert(14, 0xbe9003c1);
    let widened = Contract::check(graph(&words), with_users(12)).unwrap();
    let required = requirements(&widened).unwrap();
    assert!(required.rows.iter().any(|&(r, _)| r == 16));
}

/// A VCC uniform of 1.0 halves the LDS value before exporting depth.
#[test]
fn mulsrc_publication() {
    let mut words = program(false);
    assert_eq!(words[9], LG0);
    let mul = (8 << 25) | (6 << 17) | (6 << 9) | 249;
    words.splice(10..10, [0xbeea03f2, mul, 0x0686c66a]);
    let c = contract(&words);
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS, false).unwrap();
        assert!(module.open.runtime_nan_stop_required);
        Case {
            extra: Extra::Product,
            ..Case::default()
        }
        .check(&format!("mulsrc-depth{waves}"), &module);
    }
}

#[test]
fn mulmod_publication() {
    let mut words = program(false);
    assert_eq!(words[9], LG0);
    words.splice(10..10, [(8 << 25) | (8 << 17) | (9 << 9) | 249, 0x0606c608]);
    let c = contract(&words);
    let module = emit(&c, 2, &USERS, false).unwrap();
    Case::default().check("mulmod-commit", &module);
    Case {
        mul_nan: true,
        ..Case::default()
    }
    .check("mulmod-abort", &module);
}

#[test]
fn conditional_group_transactions() {
    let words = program(false);
    let c = contract(&words);
    let key = requirements(&c).unwrap();
    assert!(key.rows.iter().any(|&(reg, mask)| reg == 5 && mask == 1));
    let one = emit(&c, 1, &USERS, false).unwrap();
    assert_eq!(one.rows, key.rows);
    assert_eq!(one.original, words);
    assert!(!one.open.required.is_empty());
    fixture("reader", "spv", &one.reader);
    Case::default().check("one", &one);
    Case {
        skip: true,
        ..Case::default()
    }
    .check("skip", &one);
    Case {
        skip: true,
        empty: true,
        ..Case::default()
    }
    .check("empty", &one);
    Case {
        denied: true,
        ..Case::default()
    }
    .check("denied", &one);
    Case {
        bad_index: true,
        ..Case::default()
    }
    .check("bad_index", &one);
    let two = emit(&c, 2, &USERS, false).unwrap();
    assert_ne!(one.compute, two.compute);
    Case::default().check("two", &two);
    Case {
        late: true,
        ..Case::default()
    }
    .check("late", &two);
    let words = program(true);
    let c = contract(&words);
    let changed = emit(&c, 1, &USERS, false).unwrap();
    Case {
        clobber: true,
        ..Case::default()
    }
    .check("clobber", &changed);
}
/// Native gfx1036 RSQ(2) from the measured unary fixture. The source is
/// broadcast through LDS; each of the four exported positions must carry
/// the measured value rather than the original input or a fixed depth.
#[test]
fn measured_depth_transaction() {
    let mut words = program(false);
    let read = words.iter().position(|&w| w == 0xd8d80000).unwrap();
    words.insert(read + 3, 0x7e000000 | 6 << 17 | 46 << 9 | 0x106);
    let c = contract(&words);
    assert!(c.open().math_table_required);
    let err = emit(&c, 1, &USERS, false).unwrap_err();
    assert!(err.contains("math table required"), "{err}");
    let module = emit(&c, 1, &USERS, true).unwrap();
    Case::default().check("measured", &module);
}

#[test]
fn half_observer_has_no_publication_authority() {
    let src = 258 | 259 << 9 | 260 << 18;
    for (op, flags, required) in [
        (33, 0, true),
        (34, 0, true),
        (33, 0x8000, false),
        (32, 0, false),
    ] {
        let mix = 0xcc00_0004 | op << 16 | flags;
        let words = [
            ONE, 0xd8340000, 0x00000504, LG0, BARRIER, 0xd8d80000, 0x06000004, LG0, mix, src,
            0x887c1110, ALLOC, PRIM, 7, POS, 0x03020100, END,
        ];
        let c = contract(&words);
        assert_eq!(c.open().runtime_nan_stop_required, required);
        assert!(!c.open().math_table_required);
        let accesses = analyze(c.graph(), 9).unwrap();
        assert!(
            accesses
                .iter()
                .any(|a| a.word == 8 && a.register == Vector(4))
        );
        prove(c.graph()).unwrap();
    }
    for [op, src] in [
        [0xcc21_0004, 258 | 259 << 9 | 128 << 18],
        [0xcc22_0004, 258 | 259 << 9 | 128 << 18],
        [0x7e08_14f9, 0x00061402],
    ] {
        let words = [ONE, op, src, END];
        let uses = analyze(&graph(&words), 9).unwrap();
        assert!(
            uses.iter()
                .any(|a| a.word == 1 && a.register == Vector(4) && a.verdict == Verdict::Entry(1))
        );
        assert_eq!(
            prove(&graph(&[TYPED, DATA, op, src, VM0, END])),
            Err("vmRead")
        );
    }
}

fn joined(extra: Extra, name: &str) {
    use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};
    let linked = extra == Extra::Linked;
    let words = extended(false, extra);
    let c = Contract::check(graph(&words), controls_for(linked)).unwrap();
    let pixel = linked.then_some(Pixel {
        channels: [0xfff, 0, 0, 0],
        flat: 4,
        controls: &[0, 1, 0x402],
        provoking_last: false,
    });
    let ranges = matches!(extra, Extra::Ranges | Extra::DenyTable | Extra::Hole).then_some(2);
    let module = emit_keyed(&c, 1, &USERS, false, pixel, ranges).unwrap();
    assert_eq!(
        module.open.runtime_nan_stop_required,
        matches!(extra, Extra::Half | Extra::Nan)
    );
    assert_eq!(module.ranges, ranges);
    if let Some(link) = pixel {
        fixture("linked_reader", "spv", &module.reader);
        let err = emit(&c, 1, &USERS, false).unwrap_err();
        assert!(err.contains("POS1 reader"), "{err}");
        let mismatch = Pixel { flat: 0, ..link };
        let err = emit_keyed(&c, 1, &USERS, false, Some(mismatch), None).unwrap_err();
        assert!(err.contains("PARAM2 FLAT_SHADE"), "{err}");
    }
    Case {
        extra,
        ..Case::default()
    }
    .check(name, &module);
}

#[test]
fn joined_half_and_publication() {
    joined(Extra::Half, "narrow_mix");
    joined(Extra::Nan, "mix_nan");
}

#[test]
fn joined_overlapping_mask() {
    joined(Extra::Compare, "alias");
}

/// The GE ballot overwrites 0.5 with the bit pattern of 1.0. Restore
/// the vertex mask before consuming that word as data, not a predicate.
fn ballot_product(words: &mut Vec<u32>, sample: bool, predicate: u32) {
    let mul = (8 << 25) | (6 << 17) | (6 << 9) | 249;
    let at = if sample {
        for branch in &mut words[10..12] {
            *branch += 2;
        }
        words.iter().position(|&w| w == 0x887c0802).unwrap()
    } else {
        assert_eq!(words[9], LG0);
        10
    };
    words.splice(at..at, [mul, 0x0686_c66a]);
    assert_eq!(words[6], 0xbefe0400);
    let cmp = 0x7c00_0000 | predicate << 17 | 128 << 9 | 249;
    words.splice(6..6, [0xbeea_03f0, 0xbefe_03f2, cmp, 0x8686_006a]);
}

#[test]
fn fresh_ballot_product() {
    let mut words = program(false);
    ballot_product(&mut words, false, 6);
    let c = contract(&words);
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS, false).unwrap();
        Case {
            extra: Extra::Product,
            ..Case::default()
        }
        .check(&format!("ballot{waves}"), &module);
    }
}

#[test]
fn unmeasured_ballot_product() {
    let mut words = program(false);
    ballot_product(&mut words, false, 14);
    words[8] += 1 << 9;
    let err = Contract::check(graph(&words), controls()).unwrap_err();
    assert!(err.contains("V_CMP_NLT_F32"), "{err}");
    assert!(err.contains("wave64 overlap"), "{err}");
}

#[test]
fn single_clip_ballot_product() {
    use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};
    let mut words = extended(false, Extra::Linked);
    ballot_product(&mut words, false, 6);
    let site = words.iter().position(|&w| w == 0xf80008df).unwrap();
    words[site..site + 2].copy_from_slice(&[0xf80008d1, 0xffffff0b]);
    let pixel = Pixel {
        channels: [0xfff, 0, 0, 0],
        flat: 4,
        controls: &[0, 1, 0x402],
        provoking_last: false,
    };
    let c = Contract::check(graph(&words), clip_controls(9, 1)).unwrap();
    for waves in [1, 2] {
        let module = emit_keyed(&c, waves, &USERS, false, Some(pixel), None).unwrap();
        let name = format!("clipballot{waves}");
        fixture(&name, "reader", &module.reader);
        Case {
            extra: Extra::Product,
            clip_x: true,
            ..Case::default()
        }
        .check(&name, &module);
    }
}

#[test]
fn joined_sdwa_low_aliases() {
    for (name, op, rhs, control) in [
        ("nlt", 14_u32, 128_u32, 0x8686_006a),
        ("byte3", 197, 12, 0x0386_006a),
    ] {
        let mut words = extended(false, Extra::Compare);
        let k = words.iter().position(|&w| w == 0x8686_eaf2).unwrap();
        words[k - 1] = 0x7c00_0000 | op << 17 | rhs << 9 | 249;
        words[k] = control;
        let c = contract(&words);
        for waves in [1, 2] {
            let module = emit(&c, waves, &USERS, false).unwrap();
            Case {
                extra: Extra::Compare,
                ..Case::default()
            }
            .check(&format!("alias-{name}-{waves}"), &module);
        }
    }
}

#[test]
fn joined_measured_ge_alias() {
    let mut words = extended(false, Extra::Compare);
    let k = words.iter().position(|&w| w == 0x8686_eaf2).unwrap();
    words[k - 1] = 0x7c00_0000 | 6 << 17 | 128 << 9 | 249;
    words[k] = 0x8686_006a;
    let c = contract(&words);
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS, false).unwrap();
        Case {
            extra: Extra::Compare,
            ..Case::default()
        }
        .check(&format!("cmpalias{waves}"), &module);
    }
}

#[test]
fn joined_image_and_rejection() {
    joined(Extra::Image, "resinfo");
    joined(Extra::Invalid, "image_fault");
}

/// POS1.x carries Y, clipping the negative-Y half of the quad. The other
/// selectors name unallocated VGPRs and must not be read or published.
#[test]
fn single_clip_distance() {
    use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};
    let mut words = extended(false, Extra::Linked);
    let site = words.iter().position(|&w| w == 0xf80008df).unwrap();
    assert_eq!(
        Contract::check(graph(&words), clip_controls(9, 1)).unwrap_err(),
        "FAST output control"
    );
    words[site..site + 2].copy_from_slice(&[0xf80008d1, 0xffffff0b]);
    let pixel = Pixel {
        channels: [0xfff, 0, 0, 0],
        flat: 4,
        controls: &[0, 1, 0x402],
        provoking_last: false,
    };
    let c = Contract::check(graph(&words), clip_controls(9, 1)).unwrap();
    for waves in [1, 2] {
        let module = emit_keyed(&c, waves, &USERS, false, Some(pixel), None).unwrap();
        assert!(!module.rows.iter().any(|&(reg, _)| reg == 255));
        assert!(
            emit(&c, waves, &USERS, false)
                .unwrap_err()
                .contains("POS1 reader")
        );
        let mut constants = HashMap::new();
        let mut lengths = Vec::new();
        let mut reader = &module.reader[5..];
        while let Some(&head) = reader.first() {
            let (inst, rest) = reader.split_at((head >> 16) as usize);
            reader = rest;
            match head as u16 {
                op::CONSTANT => {
                    constants.insert(inst[2], inst[3]);
                }
                op::TYPE_ARRAY => lengths.push(constants[&inst[3]]),
                _ => {}
            }
        }
        assert_eq!(lengths, [1]);
        fixture(&format!("clipx{waves}"), "reader", &module.reader);
        Case {
            extra: Extra::Linked,
            clip_x: true,
            ..Case::default()
        }
        .check(&format!("clipx{waves}"), &module);
    }
    assert_eq!(
        Contract::check(graph(&words), controls_for(true)).unwrap_err(),
        "FAST output control"
    );
    words[site] &= !0x800;
    assert_eq!(
        Contract::check(graph(&words), clip_controls(9, 1)).unwrap_err(),
        "FAST POS1"
    );
}

#[test]
fn joined_parameters_and_clip() {
    joined(Extra::Linked, "linked");
}

#[test]
fn joined_range_transactions() {
    joined(Extra::Ranges, "ranges");
    joined(Extra::DenyTable, "deny_table");
    joined(Extra::Hole, "range_hole");
}

#[test]
fn observer_effects_require_retirement() {
    for opcode in [17, 18, 19, 20, 42] {
        let read = 0x7e00_0000 | 6 << 17 | opcode << 9 | 0x104;
        assert_eq!(prove(&graph(&[TYPED, DATA, read, VM0, END])), Err("vmRead"));
        let words = [ONE, TYPED, DATA, VM0, read, END];
        let g = graph(&words);
        prove(&g).unwrap();
        analyze(&g, 9).unwrap();
    }
    let [op, args] = [0xf038_0108, 0x0006_0600];
    assert_eq!(
        prove(&graph(&[0xf40c_0602, 0xfa00_0020, op, args, LG0, VM0, END])),
        Err("scalarRead")
    );
    assert_eq!(
        prove(&graph(&[op, args, 0x7e0e_0306, VM0, END])),
        Err("vmRead")
    );
}

/// Define the descriptor before either arm, leaving five scalar inputs.
fn short_program() -> Vec<u32> {
    let mut words = vec![0xbe840380, 0xbe850380, 0xbe860380, 0xbe870380];
    words.extend(program(false));
    words
}

#[test]
fn original_user_roster() {
    let words = short_program();
    let placement = [0, 1, 2, 8, 9, 10, 11, 12, 13, 14, 15];
    for count in 7..=11 {
        let c = Contract::check(graph(&words), with_users(count)).unwrap();
        if let Some(root) = std::env::var_os("RELIFT_BODY_FIXTURES") {
            let path = PathBuf::from(root).join(format!("legacy{count}.rows"));
            relift_cache::write_if_changed(&path, format!("{:?}", c.access()).as_bytes()).unwrap();
        }
        for waves in [1, 2] {
            let module = emit(&c, waves, &placement[..count as usize], false).unwrap();
            let name = format!("legacy{count}w{waves}");
            Case {
                skip: true,
                ..Case::default()
            }
            .check(&name, &module);
            fixture(&name, "reader", &module.reader);
        }
    }
}

#[test]
fn user_boundaries() {
    let mut words = vec![0xbe80038f, 0xbe810380, 0xbe820384, 0xbe8803ff, 8192];
    words.extend(short_program());
    let one = Contract::check(graph(&words), with_users(1)).unwrap();
    let single = emit(&one, 1, &[9], false).unwrap();
    assert_eq!(single.entry_users, [9]);
    Case {
        skip: true,
        ..Case::default()
    }
    .check("users1", &single);

    words.insert(0, 0xbe890383);
    let zero = Contract::check(graph(&words), with_users(0)).unwrap();
    let empty = emit(&zero, 1, &[], false).unwrap();
    assert!(empty.entry_users.is_empty());
    Case {
        skip: true,
        ..Case::default()
    }
    .check("users0", &empty);

    let words = program(false);
    let mut users = USERS.to_vec();
    users.extend(10..33);
    users.swap(8, 31);
    let full = Contract::check(graph(&words), with_users(32)).unwrap();
    assert_eq!(full.controls().users(), 32);
    let wide = emit(&full, 1, &users, false).unwrap();
    assert_eq!(wide.users, users);
    assert_eq!(wide.entry_users, USERS);
    assert_eq!(wide.unsupplied_users, users[8..31]);
    Case::default().check("users32", &wide);
    users.swap(9, 10);
    let other = emit(&full, 1, &users, false).unwrap();
    assert_eq!(other.entry_users, wide.entry_users);
    assert_ne!(other.users, wide.users);
    users[9] = users[10];
    assert_eq!(
        emit(&full, 1, &users, false).unwrap_err(),
        "FAST user placement"
    );
}

#[test]
fn six_and_twelve_users() {
    let words = short_program();
    let six = Contract::check(graph(&words), with_users(6)).unwrap();
    let users = [0, 1, 2, 8, 9, 10];
    let module = emit(&six, 1, &users, false).unwrap();
    assert_eq!(module.entry_users, users);
    assert!(module.unsupplied_users.is_empty());
    Case {
        skip: true,
        ..Case::default()
    }
    .check("users6", &module);

    let words = program(false);
    let twelve = Contract::check(graph(&words), with_users(12)).unwrap();
    let users = [10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 12, 9];
    let module = emit(&twelve, 2, &users, false).unwrap();
    assert_eq!(module.users, users);
    assert_eq!(module.entry_users, USERS);
    assert_eq!(module.unsupplied_users, [10, 11, 12]);
    Case::default().check("users12", &module);
}

#[test]
fn user_read_guards() {
    let words = program(false);
    let none = Contract::check(graph(&words), with_users(0)).unwrap();
    assert_eq!(requirements(&none).unwrap_err(), "FAST user capacity");
    let short = Contract::check(graph(&words), with_users(8)).unwrap();
    assert_eq!(requirements(&short).unwrap_err(), "FAST user capacity");
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    let mut users = USERS.to_vec();
    users.extend(10..13);
    let mut key = requirements(&c).unwrap();
    assert_eq!(key.scalars.pop(), Some(9));
    assert_eq!(
        key.entry_users(&c, &users).unwrap_err(),
        "FAST unsupplied user read"
    );
    users[8] = 13;
    assert_eq!(
        emit(&c, 1, &users, false).unwrap_err(),
        "FAST user placement"
    );
    let mut many = vec![0xbe94030a, 0xbe94030b, 0xbe94030c];
    many.extend(words);
    let c = Contract::check(graph(&many), with_users(12)).unwrap();
    assert_eq!(requirements(&c).unwrap().scalars.len(), 12);
    users[8] = 9;
    assert_eq!(emit(&c, 1, &users, false).unwrap().entry_users, users);
    users[11] = 106;
    assert_eq!(
        emit(&c, 1, &users, false).unwrap_err(),
        "FAST user placement"
    );
    users[11] = 11;
    assert_eq!(
        emit(&c, 1, &users, false).unwrap_err(),
        "FAST user placement"
    );
}

/// Both EXEC halves contribute to the exported depth. The upper half
/// supplies lane 32 through READFIRSTLANE; the lower supplies lanes 0..3.
#[test]
fn compact_siblings_in_both_exec_halves() {
    let mut words = program(false);
    let read = words.iter().position(|&w| w == 0xd8d80000).unwrap();
    words.splice(
        read + 3..read + 3,
        [
            FULL,
            0x7e20_14f1,
            0x7e22_14ff,
            0.0625_f32.to_bits(),
            0xbefe_0380,
            0x7e22_14ff,
            0.1875_f32.to_bits(),
            FULL,
            0x7220_2111,
            0x7e20_1710,
            0xbefe_0380,
            0x7e14_0510,
            0xbefe_0400,
            0x060c_200a,
        ],
    );
    let c = contract(&words);
    for (waves, name) in [(1, "narrow1"), (2, "narrow2")] {
        let module = emit(&c, waves, &USERS, false).unwrap();
        Case::default().check(name, &module);
    }
}
