use super::*;
use std::path::PathBuf;

const LOAD: u32 = 0xf000_0108;
const STORE: u32 = 0xf020_0108;
const VM: u32 = 0xbf8c_0000;
const VS: u32 = 0xbbfd_0000;
const END: u32 = 0xbf81_0000;
const COPY: [u32; 7] = [LOAD, 0x0200, VM, STORE, 0x0002_0200, VS, END];

fn options(wide: bool) -> Options {
    Options {
        wave64: wide,
        ..Options::compute_wave(16, [17, 4, 1], 0, 1)
    }
}

fn operands(words: &[u32], opcode: u16) -> Vec<&[u32]> {
    let mut rest = &words[5..];
    let mut found = Vec::new();
    while !rest.is_empty() {
        let (instruction, next) = rest.split_at((rest[0] >> 16) as usize);
        if instruction[0] as u16 == opcode {
            found.push(&instruction[1..]);
        }
        rest = next;
    }
    found
}

#[test]
fn publication_needs_injective_xy() {
    for wide in [false, true] {
        let o = options(wide);
        let (program, proof) = lower_for_publication(&COPY, &o).unwrap();
        assert_eq!(proof, StorePosition::LocalXy);
        assert_eq!(program.module, lower(&COPY, &o).unwrap().module);
        let group = Options {
            wave64: wide,
            ..Options::compute_wave(16, [1, 1, 1], 3, 0)
        };
        let mut words = vec![0x7e00_0210, 0x7e02_0211];
        words.extend(COPY);
        let (_, proof) = lower_for_publication(&words, &group).unwrap();
        assert_eq!(proof, StorePosition::GroupXy);
        let reject = |code: &[u32], launch: &Options| {
            lower(code, launch).unwrap();
            assert_eq!(
                lower_for_publication(code, launch).unwrap_err(),
                stop("image_store_position")
            );
        };
        let clobber = if wide { 0x8790_817e } else { 0x8710_817e };
        let mut overwritten = words.clone();
        overwritten.insert(0, clobber);
        assert_eq!(
            lower_for_publication(&overwritten, &group).unwrap_err(),
            stop("image_wave_coupled")
        );
        let (mask, restore) = if wide {
            (0x87fe_807e, 0xbefe_04c1)
        } else {
            (0x877e_807e, 0xbefe_03c1)
        };
        let mut widened = words.clone();
        widened.insert(0, mask);
        widened.insert(3, restore);
        assert_eq!(
            lower_for_publication(&widened, &group).unwrap_err(),
            stop("image_wave_coupled")
        );
        words[1] = 0x7e02_0210;
        reject(&words, &group);
        reject(&COPY, &Options::compute_wave(16, [17, 4, 2], 0, 1));
        reject(&[LOAD, 0, VM, STORE, 0x0002_0000, VS, END], &o);
        for change in [0x7e00_0280, 0x7e02_0300] {
            let mut changed = COPY.to_vec();
            changed.insert(3, change);
            reject(&changed, &o);
        }
        let mut second = COPY[..6].to_vec();
        second.push(0x7e00_0280);
        second.extend(&COPY[3..]);
        reject(&second, &o);
    }
}

#[test]
fn typed_copy() {
    for wide in [false, true] {
        let program = lower(&COPY, &options(wide)).unwrap();
        assert_eq!(program.local_size, 68);
        assert_eq!(program.wave64, wide);
        assert_eq!(program.input_words(), 32);
        assert_eq!(
            program.sites,
            [
                Site {
                    instruction: 0,
                    base: 0,
                    access: Access::Load
                },
                Site {
                    instruction: 2,
                    base: 8,
                    access: Access::Store
                },
            ]
        );
        let module = &program.module;
        let images = operands(module, op::TYPE_IMAGE);
        assert_eq!(images.len(), 2);
        let uint = operands(module, op::TYPE_INT)
            .into_iter()
            .find(|v| v[1..] == [32, 0])
            .unwrap()[0];
        assert!(images.iter().any(|v| v[1..] == [uint, 1, 0, 0, 0, 1, 0]));
        assert!(
            images.iter().any(|v| v[1..] == [uint, 1, 0, 0, 0, 2, 33]),
            "typed R32ui storage required"
        );
        assert_eq!(operands(module, op::IMAGE_FETCH).len(), 1);
        assert_eq!(operands(module, op::IMAGE_WRITE).len(), 1);
        assert_eq!(operands(module, op::U_LESS_THAN).len(), 4);
        assert_eq!(operands(module, op::I_EQUAL).len(), 16);
        assert!(
            operands(module, op::EXECUTION_MODE)
                .iter()
                .any(|v| v[1..] == [17, 68, 1, 1])
        );
        assert!(
            operands(module, op::CAPABILITY)
                .iter()
                .all(|v| matches!(v[0], 1 | 11 | 50))
        );
    }
}

fn refuses(words: &[u32], o: &Options, why: &str) {
    assert_eq!(
        lower(words, o).unwrap_err(),
        LowerError::Unsupported(why.into()),
        "{words:x?}"
    );
}

#[test]
fn launch_and_program_limits() {
    let o = options(false);
    refuses(&[LOAD], &o, "image_decode");
    refuses(&COPY[..6], &o, "image_end");
    refuses(&[END, END], &o, "image_end");
    refuses(&[END], &o, "image_missing");
    refuses(&COPY, &Options::compute_one(16), "image_launch");
    for threads in [[0, 1, 1], [1025, 1, 1], [u32::MAX, 2, 1]] {
        refuses(
            &COPY,
            &Options::compute_wave(16, threads, 0, 1),
            "image_limits",
        );
    }
    for (users, ids, components, reason) in [
        (17, 0, 1, "image_limits"),
        (15, 1, 1, "image_source_unenumerated"),
        (16, 8, 1, "image_launch"),
        (16, 0, 3, "image_launch"),
        (16, 0, 0, "image_undefined_vgpr"),
    ] {
        refuses(
            &COPY,
            &Options::compute_wave(users, [1; 3], ids, components),
            reason,
        );
    }
    let mut invalid = o.clone();
    invalid.workgroup.as_mut().unwrap().lds_blocks = 1;
    refuses(&COPY, &invalid, "image_lds");
    invalid = o.clone();
    invalid.known_answer = true;
    refuses(&COPY, &invalid, "image_launch");
    invalid = o.clone();
    invalid.stage = Stage::Pixel;
    refuses(&COPY, &invalid, "image_launch");
    refuses(
        &[END; MAX_STRUCTURED_WORDS as usize + 1],
        &o,
        "image_limits",
    );
    let mut sites = [LOAD, 0x200, VM].repeat(MAX_STRUCTURED_SITES + 1);
    sites.push(END);
    refuses(&sites, &o, "image_limits");
}

#[test]
fn refusals_at_issue() {
    let o = options(false);
    for (at, word, reason) in [
        (0, 0xf038_0108, "image_opcode"),
        (0, 0xf004_0108, "image_mip_unbound"),
        (3, 0xf024_0108, "image_mip_unbound"),
        (0, LOAD ^ 8, "image_dimension"),
        (3, STORE ^ 8, "image_dimension"),
        (0, LOAD | 0x200, "image_load_mask"),
        (3, STORE | 0x200, "image_partial_store"),
        (0, LOAD | 0x2000, "image_controls"),
        (0, LOAD | 0x10000, "image_controls"),
        (3, STORE | 0x1000, "image_controls"),
        (1, COPY[1] | (1 << 30), "image_controls"),
        (4, COPY[4] | (1 << 31), "image_controls"),
        (4, COPY[4] | (1 << 21), "image_controls"),
        (1, 0x02ff, "image_address"),
        (1, 0x0201, "image_undefined_vgpr"),
        (4, 0x0002_0300, "image_undefined_vgpr"),
        (4, 0x0200, "image_feedback"),
        (4, 0x0003_0200, "image_source_unenumerated"),
        (2, VM | 1, "image_vm_wait"),
        (2, VS, "image_vm_wait"),
        (5, VM, "image_vs_wait"),
        (5, VS | 1, "image_vs_wait"),
    ] {
        let mut words = COPY;
        words[at] = word;
        refuses(&words, &o, reason);
    }
    refuses(&[LOAD | 2, 0x0200, 0x101, VM, END], &o, "image_address");
    refuses(
        &[LOAD, 0x0200, VM, LOAD, 0x0002_0200, VM, END],
        &o,
        "image_limits",
    );
    refuses(
        &[LOAD, 0x200, STORE, 0x0002_0200, VS, END],
        &o,
        "image_vm_wait",
    );
}

#[test]
fn wave_dependencies() {
    for (prefix, reason) in [
        (&[0x7e14_0502][..], "image_wave_coupled"),
        (&[0xd760_000a, 0x0902], "image_wave_coupled"),
        (&[0xbefe_0306], "image_wave_coupled"),
        (&[0x87fe_857e], "image_wave_coupled"),
        (&[0x877e_6a7e], "image_wave_coupled"),
        (&[0xd8d8_0000, 0x0100_0000], "image_lds"),
        (&[0xbf8a_0000], "image_barrier"),
        (&[0xf400_0100, 0xfa00_0000], "image_source_unenumerated"),
        (&[0x8800_8100], "image_edit_unbound"),
        (&[0x7e04_0211], "image_move_source"),
        (&[0x7e04_0302], "image_undefined_vgpr"),
        (&[0xbf82_0001], "image_unsupported S_BRANCH"),
    ] {
        refuses(&[prefix, &COPY].concat(), &options(false), reason);
    }
}

const STORE_ONLY: [u32; 6] = [0x7e04_02ff, 0xdead_beef, STORE, 0x0002_0200, VS, END];
const ORDERED: [u32; 10] = [
    0x7e04_0283,
    STORE,
    0x0002_0200,
    VS,
    0x7e04_02ff,
    0xdead_beef,
    STORE,
    0x0002_0200,
    VS,
    END,
];
const LOAD_ONLY: [u32; 4] = [LOAD, 0x200, VM, END];
const NSA: [u32; 10] = [
    0x7e06_0301,
    LOAD | 2,
    0x0200,
    3,
    VM,
    STORE | 2,
    0x0002_0200,
    3,
    VS,
    END,
];
const NEGATIVE: [u32; 10] = [
    0x7e06_02ff,
    u32::MAX,
    LOAD | 2,
    0x0203,
    1,
    VM,
    STORE,
    0x0002_0200,
    VS,
    END,
];
const NEGATIVE_STORE: [u32; 8] = [
    0x7e06_02ff,
    u32::MAX,
    0x7e04_0283,
    STORE | 2,
    0x0002_0200,
    3,
    VS,
    END,
];

fn save(name: &str, extension: &str, words: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_COMPUTE_IMAGE_FIXTURES") {
        let file = PathBuf::from(dir).join(format!("{name}.{extension}"));
        let bytes: Vec<_> = words.iter().flat_map(|word| word.to_le_bytes()).collect();
        relift_cache::write_if_changed(&file, &bytes).unwrap();
    }
}

/// Test-only epilogue after the guest's VM wait. Observe v2 without adding a
/// second guest operation or changing the production module or descriptor set.
fn observed_load(words: &[u32], o: &Options) -> Program {
    let mut kernel = compile(words, o).unwrap();
    let t = &mut kernel.tx;
    let zero = t.cu(0);
    let x = t.vreg(0, zero);
    let y = t.vreg(1, zero);
    let value = t.vreg(2, zero);
    let row = t.opk(op::I_MUL, y, 17);
    let linear = t.op(op::I_ADD, row, x);
    let index = t.opk(op::I_ADD, linear, 1);
    t.store_at(index, value);
    kernel.finish()
}

fn descriptor(base: u32, width: u32, height: u32) -> [u32; 8] {
    let w = width - 1;
    [
        base,
        (20 << 20) | (w << 30),
        (w >> 2) | ((height - 1) << 14),
        0x9000_0204,
        w,
        0,
        0,
        0,
    ]
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Case {
    Copy,
    Load,
    Trace,
    Store,
    Ordered,
    Negative,
    Drop,
    Partial,
    Empty,
}

fn fixture(name: &str, wide: bool, case: Case, words: &[u32], changed: Option<usize>) {
    let o = options(wide);
    let program = if case == Case::Trace {
        observed_load(words, &o)
    } else {
        lower(words, &o).unwrap()
    };
    let read = !matches!(case, Case::Store | Case::Ordered | Case::Drop);
    let write = !matches!(case, Case::Load | Case::Trace);
    assert_eq!(
        operands(&program.module, op::IMAGE_FETCH).len(),
        usize::from(read) + usize::from(case == Case::Trace && changed.is_some())
    );
    assert_eq!(
        operands(&program.module, op::IMAGE_WRITE).len(),
        usize::from(write) + usize::from(case == Case::Ordered)
    );
    assert_eq!(
        operands(&program.module, op::MEMORY_BARRIER).len(),
        usize::from(case == Case::Ordered)
    );
    assert!(operands(&program.module, op::CONTROL_BARRIER).is_empty());
    let mut input: Vec<u32> = (0..640).map(|n: u32| 0xcafe_0000 + n).collect();
    input[0] = 0;
    input[96] = u32::from(read) + 2 * u32::from(write);
    input[97] = if case == Case::Trace { 69 } else { 1 };
    input[98] = program.input_words();
    input[128..136].copy_from_slice(&descriptor(0x100, 15, 3));
    input[136..144].copy_from_slice(&descriptor(0x200, 16, 4));
    for (slot, site) in program.sites.iter().enumerate() {
        let base = if site.access == Access::Load {
            128
        } else {
            136
        };
        input.copy_within(base..base + 8, 144 + slot * 8);
    }
    if let Some(word) = changed {
        assert!(word < program.sites.len() * 8);
        input[144 + word] ^= 1;
    }
    for (n, value) in input[256..301].iter_mut().enumerate() {
        *value = 0xff80_0001 + n as u32;
    }
    let mut want = input.clone();
    if write {
        want.copy_within(384..448, 512);
    }
    if changed.is_some() && case != Case::Empty {
        want[0] = 1;
    }
    for y in 0..4 {
        for x in 0..17 {
            let index = y * 17 + x;
            let lane = index % if wide { 64 } else { 32 };
            if case == Case::Empty || (case == Case::Partial && lane != 0 && lane != 2) {
                continue;
            }
            let texel = if x < 15 && y < 3 && case != Case::Negative {
                input[256 + 15 * y + x]
            } else {
                0
            };
            if case == Case::Trace {
                want[1 + index] = if changed.is_some() { 3 } else { texel };
            }
            if !write || x >= 16 || case == Case::Drop {
                continue;
            }
            let out = 512 + 16 * y + x;
            if let Some(word) = changed {
                if case == Case::Ordered && word >= 8 {
                    want[out] = 3;
                }
            } else {
                want[out] = if read { texel } else { 0xdead_beef };
            }
        }
    }
    save(name, "spv", &program.module);
    save(name, "in", &input);
    save(name, "want", &want);
}

#[test]
fn reversed_launch_sources() {
    use crate::cfg::compute::{Word, image_sources};
    use crate::cfg::{Graph, WaveSize};

    let mut code = COPY;
    code.swap(1, 4);
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    let program = lower(&code, &options(false)).unwrap();
    assert_eq!(program.input_words(), 32);
    let mut recipe = Vec::new();
    for site in &program.sites {
        let plan = image_sources::prove(&graph, 16, WaveSize::Wave32, site.instruction).unwrap();
        for (n, word) in plan.words.into_iter().enumerate() {
            let Word::User(index) = word else {
                panic!("expected direct launch source");
            };
            assert_eq!(u32::from(index), site.base + n as u32);
            recipe.push(u32::from(index));
        }
    }
    assert!(recipe.iter().copied().eq((8..16).chain(0..8)));
    save("join", "plan", &recipe);
    save("join", "spv", &program.module);
}

#[test]
fn exact_images() {
    for wide in [false, true] {
        let width = if wide { 64 } else { 32 };
        let mask = if wide { 0x87fe_857e } else { 0x877e_857e };
        let partial = [&[mask][..], &COPY].concat();
        let empty = [&[mask ^ 0x500][..], &COPY].concat();
        for (name, case, code) in [
            ("copy", Case::Copy, COPY.as_slice()),
            ("load", Case::Load, &LOAD_ONLY),
            ("trace", Case::Trace, &LOAD_ONLY),
            ("store", Case::Store, &STORE_ONLY),
            ("ordered", Case::Ordered, &ORDERED),
            ("nsa", Case::Copy, &NSA),
            ("negative", Case::Negative, &NEGATIVE),
            ("drop", Case::Drop, &NEGATIVE_STORE),
            ("partial", Case::Partial, &partial),
        ] {
            fixture(&format!("{name}{width}"), wide, case, code, None);
        }
        fixture(&format!("empty{width}"), wide, Case::Empty, &empty, Some(0));
        fixture(
            &format!("late{width}"),
            wide,
            Case::Ordered,
            &ORDERED,
            Some(15),
        );
        fixture(
            &format!("sticky{width}"),
            wide,
            Case::Ordered,
            &ORDERED,
            Some(7),
        );
        fixture(
            &format!("readstop{width}"),
            wide,
            Case::Trace,
            &[0x7e04_0283, LOAD, 0x0200, VM, LOAD, 0x0200, VM, END],
            Some(6),
        );
        for word in 0..16 {
            fixture(
                &format!("miss{width}-{word}"),
                wide,
                Case::Copy,
                &COPY,
                Some(word),
            );
        }
    }
}
