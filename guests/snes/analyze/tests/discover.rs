//! Each discovery pattern on a synthetic cartridge built here: the code is
//! assembled with the mode every instruction runs in, and the test checks
//! the exact units found, the indirect sites and the misses.

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_w65c816::Mode;
use relift_snes_analyze::{Config, Miss, Report, Stop, analyze as discover, unit};
use relift_snes_formats::synth::{Spec, cart};
use relift_snes_formats::{Cart, Layout, Options, Target, checksum};

const E: Mode = Mode::EMULATION;
const N11: Mode = Mode::native(true, true);
const N01: Mode = Mode::native(false, true);
const N10: Mode = Mode::native(true, false);
const N00: Mode = Mode::native(false, false);

const NMI: usize = 0x2A;
const IRQ: usize = 0x2E;

/// Code at CPU addresses with the units it should give.
struct Asm {
    at: u32,
    code: Vec<(u32, Vec<u8>)>,
    want: BTreeMap<u32, u8>,
}

impl Asm {
    fn new() -> Asm {
        Asm {
            at: 0x8000,
            code: Vec::new(),
            want: BTreeMap::new(),
        }
    }

    fn org(&mut self, a: u32) -> &mut Asm {
        self.at = a;
        self
    }

    fn op(&mut self, m: Mode, b: &[u8]) -> &mut Asm {
        self.code.push((self.at, b.to_vec()));
        self.want.insert(unit(self.at, m), b.len() as u8);
        self.at += b.len() as u32;
        self
    }

    fn data(&mut self, b: &[u8]) -> &mut Asm {
        self.code.push((self.at, b.to_vec()));
        self.at += b.len() as u32;
        self
    }

    fn words(&mut self, w: &[u16]) -> &mut Asm {
        let b: Vec<u8> = w.iter().flat_map(|x| x.to_le_bytes()).collect();
        self.data(&b)
    }

    /// `SEI`, `CLC`, `XCE` from RESET at `$8000`: native mode with 8-bit
    /// registers next.
    fn boot(&mut self) -> &mut Asm {
        self.org(0x8000)
            .op(E, &[0x78])
            .op(E, &[0x18])
            .op(E, &[0xFB])
    }

    fn image(&self, layout: Layout, len: usize, vectors: &[(usize, u16)]) -> Vec<u8> {
        let mut v = cart(Spec::new(layout, len));
        let h = layout.header_offset();
        for off in (0x24..0x40).step_by(2) {
            if off != 0x3C {
                v[h + off..h + off + 2].copy_from_slice(&[0, 0]);
            }
        }
        for (off, x) in vectors {
            v[h + off..h + off + 2].copy_from_slice(&x.to_le_bytes());
        }
        let map = Cart::parse(
            &v,
            Options {
                layout: Some(layout),
            },
        )
        .expect("a cartridge")
        .map();
        for (a, bytes) in &self.code {
            for (k, b) in bytes.iter().enumerate() {
                let Target::Rom(off) = map.resolve(a + k as u32) else {
                    panic!("{a:06x} is not ROM");
                };
                v[off] = *b;
            }
        }
        v[h + 0x1C..h + 0x20].copy_from_slice(&[0xFF, 0xFF, 0, 0]);
        let sum = checksum(&v);
        v[h + 0x1C..h + 0x1E].copy_from_slice(&(!sum).to_le_bytes());
        v[h + 0x1E..h + 0x20].copy_from_slice(&sum.to_le_bytes());
        v
    }
}

fn run(image: &[u8]) -> Report {
    let r = analyze(image, Config::default()).expect("a cartridge");
    assert!(!r.truncated);
    r
}

fn lorom(a: &Asm, vectors: &[(usize, u16)]) -> Report {
    run(&a.image(Layout::LoRom, 0x1_0000, vectors))
}

fn misses(r: &Report) -> BTreeMap<u32, BTreeSet<Miss>> {
    r.misses.clone()
}

fn targets(r: &Report, site: u32) -> BTreeSet<u32> {
    r.indirect
        .get(&site)
        .unwrap_or_else(|| panic!("no site {site:08x}: {:x?}", r.indirect.keys()))
        .targets
        .clone()
}

fn units(v: &[(u32, Mode)]) -> BTreeSet<u32> {
    v.iter().map(|(a, m)| unit(*a, *m)).collect()
}

#[test]
fn lorom_mode_changes_select_the_instruction_lengths() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xC2, 0x20])
        .op(N01, &[0xA9, 0x34, 0x12])
        .op(N01, &[0xE2, 0x20])
        .op(N11, &[0xA9, 0x12])
        .op(N11, &[0xC2, 0x10])
        .op(N10, &[0xA2, 0x34, 0x12])
        .op(N10, &[0xDB]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(misses(&r), BTreeMap::new());
    assert_eq!(r.stops.get(&unit(0x8011, N10)), Some(&Stop::Stopped));
    assert_eq!(r.functions[&unit(0x8000, E)], "vector:reset");
    assert_eq!(
        r.handler_modes,
        [N11, N01, N10].iter().map(|m| m.bits()).collect()
    );
    assert_eq!(r.multi_mode, 0);
    assert_eq!(r.banks.keys().copied().collect::<Vec<u8>>(), vec![0]);
}

#[test]
fn calls_return_in_the_mode_the_callee_leaves() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0x20, 0x00, 0x81])
        .op(N01, &[0xA9, 0x34, 0x12])
        .op(N01, &[0xE2, 0x20])
        .op(N11, &[0x22, 0x00, 0x80, 0x81])
        .op(N11, &[0xDB]);
    a.org(0x8100).op(N11, &[0xC2, 0x20]).op(N01, &[0x60]);
    a.org(0x81_8000).op(N11, &[0xEA]).op(N11, &[0x6B]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(misses(&r), BTreeMap::new());
    assert_eq!(r.functions[&unit(0x8100, N11)], "call");
    assert_eq!(r.functions[&unit(0x81_8000, N11)], "call");
    assert!(r.indirect.is_empty(), "{:x?}", r.indirect);
}

#[test]
fn hirom_long_calls_reach_the_upper_banks() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0x22, 0x00, 0x00, 0xC1])
        .op(N11, &[0x4C, 0x10, 0x80])
        .org(0x8010)
        .op(N11, &[0xDB]);
    a.org(0xC1_0000)
        .op(N11, &[0xA9, 0x01])
        .op(N11, &[0x20, 0x10, 0x00])
        .op(N11, &[0x6B]);
    a.org(0xC1_0010).op(N11, &[0x60]);
    let r = run(&a.image(Layout::HiRom, 0x2_0000, &[]));
    assert_eq!(r.instructions, a.want);
    assert_eq!(misses(&r), BTreeMap::new());
    assert_eq!(
        r.banks.keys().copied().collect::<Vec<u8>>(),
        vec![0x00, 0xC1]
    );
}

fn call_then_jump(change_x: bool, vectors: &[(usize, u16)]) -> Report {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xA5, 0x10])
        .op(N11, &[0xC9, 0x03])
        .op(N11, &[0xB0, 0x08])
        .op(N11, &[0x0A])
        .op(N11, &[0xAA])
        .op(N11, &[0xFC, 0x00, 0x82])
        .op(N11, &[0x7C, 0x00, 0x83])
        .op(N11, &[0xDB]);
    a.org(0x8200).words(&[0x8206, 0x8208, 0x820A]);
    for t in [0x8206, 0x8208, 0x820A] {
        let op = if change_x && t == 0x8208 { 0xE8 } else { 0xEA };
        a.org(t).op(N11, &[op]).op(N11, &[0x60]);
    }
    a.org(0x8300).words(&[0x8306, 0x8307, 0x8308]);
    for t in [0x8306, 0x8307, 0x8308] {
        a.org(t).op(N11, &[0xDB]);
    }
    let r = lorom(&a, vectors);
    assert_eq!(r.instructions, a.want);
    r
}

#[test]
fn modifying_one_index_or_installing_an_interrupt_loses_the_proof() {
    for r in [
        call_then_jump(true, &[]),
        call_then_jump(false, &[(0x2A, 0x8206)]),
    ] {
        assert!(r.misses.contains_key(&unit(0x800E, N11)));
        assert_eq!(
            targets(&r, unit(0x800E, N11)),
            units(&[(0x8306, N11), (0x8307, N11), (0x8308, N11)])
        );
    }
}

#[test]
fn jump_and_call_tables_after_a_bounds_check() {
    let r = call_then_jump(false, &[]);
    assert_eq!(misses(&r), BTreeMap::new());
    assert!(r.indirect[&unit(0x800E, N11)].how.contains("bounded"));
    assert!(r.indirect[&unit(0x800B, N11)].how.contains("bounded"));
    assert_eq!(
        targets(&r, unit(0x800B, N11)),
        units(&[(0x8206, N11), (0x8208, N11), (0x820A, N11)])
    );
    assert_eq!(
        targets(&r, unit(0x800E, N11)),
        units(&[(0x8306, N11), (0x8307, N11), (0x8308, N11)])
    );
    assert_eq!(r.indirect.len(), 2, "{:x?}", r.indirect);
}

#[test]
fn a_bounds_check_ends_a_table_that_plausible_entries_continue() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xA5, 0x10])
        .op(N11, &[0xC9, 0x03])
        .op(N11, &[0xB0, 0x05])
        .op(N11, &[0x0A])
        .op(N11, &[0xAA])
        .op(N11, &[0x7C, 0x00, 0x82])
        .op(N11, &[0xDB]);
    a.org(0x8200).words(&[0x8210, 0x8212, 0x8214, 0x8216]);
    for t in [0x8210, 0x8212, 0x8214] {
        a.org(t).op(N11, &[0xDB]);
    }
    a.org(0x8216).data(&[0xDB]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(
        targets(&r, unit(0x800B, N11)),
        units(&[(0x8210, N11), (0x8212, N11), (0x8214, N11)])
    );
    assert!(r.indirect[&unit(0x800B, N11)].how.contains("bounded"));
}

#[test]
fn an_nmi_can_change_a_checked_cell_but_not_the_saved_index() {
    for reload in [false, true] {
        let mut a = Asm::new();
        a.boot()
            .op(N11, &[0xA9, 0x80])
            .op(N11, &[0x8D, 0x00, 0x42])
            .op(N11, &[0xA5, 0x10])
            .op(N11, &[0xC9, 0x03])
            .op(N11, &[0xB0, 0x07]);
        if reload {
            a.op(N11, &[0xA5, 0x10]);
        } else {
            a.op(N11, &[0xEA]).op(N11, &[0xEA]);
        }
        a.op(N11, &[0x0A]).op(N11, &[0xAA]);
        let site = unit(a.at, N11);
        a.op(N11, &[0x7C, 0x00, 0x82]).op(N11, &[0xDB]);
        a.org(0x8200).words(&[0x8210, 0x8212, 0x8214, 0x8216]);
        for t in [0x8210, 0x8212, 0x8214, 0x8216] {
            a.org(t).op(N11, &[0xDB]);
        }
        a.org(0x8300).op(N11, &[0xE6, 0x10]).op(N11, &[0x40]);
        let r = lorom(&a, &[(NMI, 0x8300)]);
        assert!(r.instructions.contains_key(&unit(0x8300, N11)));
        let jump = &r.indirect[&site];
        assert_eq!(jump.unresolved(), reload, "{jump:?}");
        assert_eq!(jump.proven.is_empty(), reload);
        let expected = units(&[(0x8210, N11), (0x8212, N11), (0x8214, N11)]);
        assert_eq!(targets(&r, site), expected);
    }
}

#[test]
fn returns_to_pushed_addresses() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xF4, 0x0F, 0x80])
        .op(N11, &[0x60])
        .org(0x8010)
        .op(N11, &[0xC2, 0x20])
        .op(N01, &[0xA5, 0x10])
        .op(N01, &[0x0A])
        .op(N01, &[0xAA])
        .op(N01, &[0xBD, 0x00, 0x84])
        .op(N01, &[0x48])
        .op(N01, &[0x60]);
    a.org(0x8400).words(&[0x8403, 0x8405]);
    a.org(0x8404).op(N01, &[0xDB]);
    a.org(0x8406).op(N01, &[0xDB]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(
        misses(&r).into_keys().collect::<Vec<_>>(),
        [unit(0x801A, N01), unit(0x8006, N11)]
    );
    assert!(
        r.indirect[&unit(0x801A, N01)]
            .how
            .contains("unproven-table")
    );
    assert_eq!(targets(&r, unit(0x8006, N11)), units(&[(0x8010, N11)]));
    assert_eq!(
        targets(&r, unit(0x801A, N01)),
        units(&[(0x8404, N01), (0x8406, N01)])
    );
}

#[test]
fn the_data_bank_is_frame_context() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xA9, 0x81])
        .op(N11, &[0x48])
        .op(N11, &[0xAB])
        .op(N11, &[0x22, 0x00, 0x90, 0x00])
        .op(N01, &[0xDB]);
    a.org(0x9000)
        .op(N11, &[0xC2, 0x20])
        .op(N01, &[0xA5, 0x10])
        .op(N01, &[0x29, 0x02, 0x00])
        .op(N01, &[0xAA])
        .op(N01, &[0xBD, 0x00, 0x80])
        .op(N01, &[0x48])
        .op(N01, &[0x60]);
    a.org(0x81_8000).words(&[0x9100, 0x9200]);
    a.org(0x9101).op(N01, &[0x6B]);
    a.org(0x9201).op(N01, &[0x6B]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(
        misses(&r).into_keys().collect::<Vec<_>>(),
        [unit(0x900C, N01)]
    );
    assert!(
        r.indirect[&unit(0x900C, N01)]
            .how
            .contains("volatile-stack")
    );
    assert_eq!(
        targets(&r, unit(0x900C, N01)),
        units(&[(0x9101, N01), (0x9201, N01)])
    );
}

#[test]
fn plp_restores_the_mode_php_saved() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0x08])
        .op(N11, &[0xC2, 0x30])
        .op(N00, &[0xA9, 0x34, 0x12])
        .op(N00, &[0x28])
        .op(N11, &[0xA9, 0x12])
        .op(N11, &[0xDB]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(
        misses(&r).into_keys().collect::<Vec<_>>(),
        [unit(0x8009, N00)]
    );
    assert!(
        r.indirect[&unit(0x8009, N00)]
            .how
            .contains("volatile-stack")
    );
}

#[test]
fn interrupt_handlers_run_in_every_mode_of_the_main_code() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xC2, 0x30])
        .op(N00, &[0xCB])
        .op(N00, &[0x80, 0xFD]);
    a.org(0x8100)
        .op(N11, &[0xE2, 0x20])
        .op(N11, &[0x40])
        .org(0x8100)
        .op(N00, &[0xE2, 0x20])
        .op(N10, &[0x40]);
    a.org(0x8200).op(N11, &[0x40]).org(0x8200).op(N00, &[0x40]);
    let r = lorom(&a, &[(NMI, 0x8100), (IRQ, 0x8200)]);
    assert_eq!(r.instructions, a.want);
    assert_eq!(misses(&r), BTreeMap::new());
    assert_eq!(
        r.handler_modes,
        [N11, N00].iter().map(|m| m.bits()).collect()
    );
    assert_eq!(r.multi_mode, 3);
    for m in [N11, N00] {
        assert_eq!(r.functions[&unit(0x8100, m)], "vector:nmi");
        assert_eq!(r.functions[&unit(0x8200, m)], "vector:irq");
    }
}

#[test]
fn code_copied_to_work_ram_is_reported() {
    let mut a = Asm::new();
    a.boot()
        .op(N11, &[0xC2, 0x30])
        .op(N00, &[0xA2, 0x00, 0x90])
        .op(N00, &[0xA0, 0x00, 0x20])
        .op(N00, &[0xA9, 0x0F, 0x00])
        .op(N00, &[0x54, 0x7E, 0x00])
        .op(N00, &[0x5C, 0x00, 0x20, 0x7E]);
    a.org(0x9000).data(&[0xEA; 16]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    let ram = unit(0x7E_2000, N00);
    assert_eq!(r.ram_code, [ram].into_iter().collect());
    assert_eq!(
        misses(&r),
        [(ram, [Miss::Ram].into_iter().collect())]
            .into_iter()
            .collect()
    );
}

#[test]
fn a_jump_through_a_ram_vector_is_a_miss() {
    let mut a = Asm::new();
    a.boot().op(N11, &[0x6C, 0x00, 0x02]);
    let r = lorom(&a, &[]);
    assert_eq!(r.instructions, a.want);
    let site = unit(0x8003, N11);
    assert_eq!(
        misses(&r),
        [(
            site,
            [Miss::Indirect("unknown".into())].into_iter().collect()
        )]
        .into_iter()
        .collect()
    );
    assert!(targets(&r, site).is_empty());
}

fn analyze(rom: &[u8], config: Config) -> relift_snes_formats::Result<Report> {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            let (Ok(a), Ok(b)) = (a, b) else {
                assert_eq!(a.is_ok(), b.is_ok());
                return;
            };
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.misses, b.misses);
        },
    )
}
