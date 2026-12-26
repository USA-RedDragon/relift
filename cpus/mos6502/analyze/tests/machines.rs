//! Discovery on synthetic machines.
//!
//! - A language card: soft switches that flip on reads, write enable after
//!   two odd reads in a row, a write breaking the latch.
//! - A plain machine with a timed NMI for the build-time run: routines a
//!   loader copies into RAM (two versions at one address), a routine that
//!   patches its own operand (one version), a program that parks in
//!   `JMP *` and does its work in NMI, an `RTS` table, a `JMP (vector)` a
//!   copy loop fills, and a 65C02 opcode lifted only under its variant.
//! - A banked board: two windows selected by data writes (one window not
//!   known while the other is), a window selected by a read, a serial
//!   register that ignores the second write of a read-modify-write, a
//!   bus-conflict register, a banked vector window not known at an
//!   interrupt entry, and several power-on states.

use std::collections::BTreeSet;

use relift_cpu_mos6502::Variant;
use relift_cpu_mos6502_analyze::concrete::{self, Plan};
use relift_cpu_mos6502_analyze::{
    Access, BusCycle, ConcreteMachine, Config, Entry, Input, Load, Loc, Machine, Miss, PageMap,
    RamView, Report, Root, SourceId, SourceKind, analyze, options,
};
use relift_ir::{AddrClass, IoMap, IoRange};

fn io_map(ranges: &[(u16, u16, AddrClass, AddrClass)]) -> IoMap {
    IoMap {
        ranges: ranges
            .iter()
            .map(|(first, last, read, write)| IoRange {
                first: u64::from(*first),
                last: u64::from(*last),
                read: *read,
                write: *write,
            })
            .collect(),
        default: AddrClass::Memory,
    }
}

fn input<M: Machine>(m: &M, loads: Vec<Load>) -> Input<'_, M> {
    Input {
        machine: m,
        roots: Vec::new(),
        loads,
        ram_images: Vec::new(),
        vectors: Default::default(),
        seed: None,
    }
}

fn found(r: &Report, addr: u16, src: SourceId, off: u32) -> bool {
    r.code.contains_key(&Loc { addr, src, off })
}

fn misses(r: &Report) -> BTreeSet<Miss> {
    r.unresolved.values().flatten().copied().collect()
}

const RAM: SourceId = SourceId(0);

mod lc {
    use super::*;

    pub const ROM: SourceId = SourceId(1);
    pub const BANK1: SourceId = SourceId(2);
    pub const BANK2: SourceId = SourceId(3);
    pub const HIGH: SourceId = SourceId(4);
    pub const IO: SourceId = SourceId(5);

    /// The language card's switches.
    #[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
    pub struct Lc {
        pub bank2: bool,
        pub read_ram: bool,
        pub write: bool,
        pub prewrite: bool,
    }

    pub struct Apple {
        pub rom: Vec<u8>,
    }

    impl Apple {
        /// ROM at `$D000`-`$FFFF` with `code` and RESET at `$F100`.
        pub fn new(code: &[u8]) -> Apple {
            let mut rom = vec![0xEAu8; 0x3000];
            rom[0x2100..0x2100 + code.len()].copy_from_slice(code);
            rom[0x2FFA..].copy_from_slice(&[0x00, 0xF0, 0x00, 0xF1, 0x00, 0xF0]);
            rom[0x2000] = 0x40;
            Apple { rom }
        }
    }

    impl Machine for Apple {
        type Ctl = Lc;

        fn variant(&self) -> Variant {
            Variant::Nmos
        }

        fn power_on(&self) -> Vec<Lc> {
            vec![Lc {
                bank2: true,
                read_ram: false,
                write: false,
                prewrite: false,
            }]
        }

        fn join_ctl(&self, a: &Lc, b: &Lc) -> Lc {
            if a == b { *a } else { self.power_on()[0] }
        }

        fn read_page(&self, ctl: &Lc, page: u8) -> PageMap {
            let off = u32::from(page) << 8;
            match page {
                0x00..=0xBF => PageMap { src: RAM, off },
                0xC0..=0xCF => PageMap { src: IO, off },
                0xD0..=0xDF if ctl.read_ram => PageMap {
                    src: if ctl.bank2 { BANK2 } else { BANK1 },
                    off: off - 0xD000,
                },
                0xE0..=0xFF if ctl.read_ram => PageMap {
                    src: HIGH,
                    off: off - 0xE000,
                },
                _ => PageMap {
                    src: ROM,
                    off: off - 0xD000,
                },
            }
        }

        fn write_page(&self, ctl: &Lc, page: u8) -> Option<PageMap> {
            let off = u32::from(page) << 8;
            match page {
                0x00..=0xBF => Some(PageMap { src: RAM, off }),
                0xD0..=0xDF if ctl.write => Some(PageMap {
                    src: if ctl.bank2 { BANK2 } else { BANK1 },
                    off: off - 0xD000,
                }),
                0xE0..=0xFF if ctl.write => Some(PageMap {
                    src: HIGH,
                    off: off - 0xE000,
                }),
                _ => None,
            }
        }

        fn source_kind(&self, src: SourceId) -> SourceKind {
            match src {
                ROM => SourceKind::Rom,
                IO => SourceKind::Io,
                _ => SourceKind::Ram,
            }
        }

        fn source_name(&self, src: SourceId) -> String {
            ["main", "rom", "lc_bank1", "lc_bank2", "lc_high", "io"][usize::from(src.0)].into()
        }

        fn rom(&self, src: SourceId) -> Option<&[u8]> {
            (src == ROM).then_some(&self.rom[..])
        }

        fn access(&self, ctl: &Lc, c: BusCycle) -> Access<Lc> {
            let mut n = *ctl;
            if c.addr & 0xFFF0 == 0xC080 {
                n.bank2 = c.addr & 8 == 0;
                n.read_ram = matches!(c.addr & 3, 0 | 3);
                if c.addr & 1 == 0 {
                    n.write = false;
                    n.prewrite = false;
                } else if c.write {
                    n.prewrite = false;
                } else {
                    if n.prewrite {
                        n.write = true;
                    }
                    n.prewrite = true;
                }
            }
            Access {
                ctl: n,
                lost: false,
            }
        }

        fn io_map(&self) -> IoMap {
            io_map(&[
                (0xC000, 0xC0FF, AddrClass::Device, AddrClass::Device),
                (0xD000, 0xFFFF, AddrClass::Memory, AddrClass::Device),
            ])
        }

        fn ctl_io_map(&self) -> IoMap {
            io_map(&[(0xC080, 0xC08F, AddrClass::Device, AddrClass::Device)])
        }
    }
}

/// The language card's `$E000`-`$FFFF` RAM holding a copy of the ROM there
/// (as the firmware leaves it), so code keeps running once reads switch to
/// the card.
fn high_copy(m: &lc::Apple) -> Load {
    Load {
        src: lc::HIGH,
        off: 0,
        bytes: m.rom[0x1000..].to_vec(),
    }
}

#[test]
fn one_odd_read_selects_a_bank_without_enabling_writes() {
    use lc::*;
    let m = Apple::new(&[
        0xAD, 0x8B, 0xC0, 0x20, 0x00, 0xD0, 0xAD, 0x83, 0xC0, 0x4C, 0x00, 0xD0,
    ]);
    let r = analyze(
        &input(
            &m,
            vec![
                high_copy(&m),
                Load {
                    src: BANK1,
                    off: 0,
                    bytes: vec![0x60],
                },
                Load {
                    src: BANK2,
                    off: 0,
                    bytes: vec![0x4C, 0x03, 0xD0, 0x4C, 0x03, 0xD0],
                },
            ],
        ),
        Config::default(),
    );
    assert!(found(&r, 0xD000, BANK1, 0), "{:?}", r.unresolved);
    assert!(found(&r, 0xD000, BANK2, 0));
    assert!(found(&r, 0xD003, BANK2, 3));
    assert!(!found(&r, 0xD003, BANK1, 3));
}

#[test]
fn two_lda_c083_enable_writes_and_a_sta_c083_between_breaks_the_latch() {
    use lc::*;
    let good = Apple::new(&[
        0xAD, 0x83, 0xC0, 0xAD, 0x83, 0xC0, 0xA9, 0x60, 0x8D, 0x00, 0xD0, 0x20, 0x00, 0xD0, 0x4C,
        0x0E, 0xF1,
    ]);
    let r = analyze(&input(&good, vec![high_copy(&good)]), Config::default());
    assert!(found(&r, 0xD000, BANK2, 0), "{:?}", r.unresolved);
    let broken = Apple::new(&[
        0xAD, 0x83, 0xC0, 0x8D, 0x83, 0xC0, 0xAD, 0x83, 0xC0, 0xA9, 0x60, 0x8D, 0x00, 0xD0, 0x20,
        0x00, 0xD0, 0x4C, 0x11, 0xF1,
    ]);
    let r = analyze(&input(&broken, vec![high_copy(&broken)]), Config::default());
    assert!(!found(&r, 0xD000, BANK2, 0));
    assert!(
        misses(&r).contains(&Miss::NoCode(0xD000)),
        "{:?}",
        r.unresolved
    );
}

mod plain {
    use super::*;

    pub const ROM: SourceId = SourceId(1);
    pub const IO: SourceId = SourceId(2);

    /// RAM below `$C000`, I/O at `$C000`-`$CFFF`, ROM above, and an NMI
    /// every `period` cycles in the build-time run.
    pub struct Plain {
        pub rom: Vec<u8>,
        pub variant: Variant,
        pub period: Option<u64>,
        pub next_nmi: u64,
    }

    impl Plain {
        /// ROM with `code` at each address, RESET at `$F000`, NMI at
        /// `$F100`, IRQ at `$F0FF` (an `RTI`).
        pub fn new(code: &[(u16, &[u8])]) -> Plain {
            let mut rom = vec![0xEAu8; 0x3000];
            rom[0x20FF] = 0x40;
            for (at, b) in code {
                let o = usize::from(at - 0xD000);
                rom[o..o + b.len()].copy_from_slice(b);
            }
            rom[0x2FFA..].copy_from_slice(&[0x00, 0xF1, 0x00, 0xF0, 0xFF, 0xF0]);
            Plain {
                rom,
                variant: Variant::Nmos,
                period: None,
                next_nmi: 0,
            }
        }
    }

    impl Machine for Plain {
        type Ctl = ();

        fn variant(&self) -> Variant {
            self.variant
        }

        fn power_on(&self) -> Vec<()> {
            vec![()]
        }

        fn join_ctl(&self, _a: &(), _b: &()) {}

        fn read_page(&self, _ctl: &(), page: u8) -> PageMap {
            let off = u32::from(page) << 8;
            match page {
                0x00..=0xBF => PageMap { src: RAM, off },
                0xC0..=0xCF => PageMap { src: IO, off },
                _ => PageMap {
                    src: ROM,
                    off: off - 0xD000,
                },
            }
        }

        fn source_kind(&self, src: SourceId) -> SourceKind {
            match src {
                ROM => SourceKind::Rom,
                IO => SourceKind::Io,
                _ => SourceKind::Ram,
            }
        }

        fn source_name(&self, src: SourceId) -> String {
            ["main", "rom", "io"][usize::from(src.0)].into()
        }

        fn rom(&self, src: SourceId) -> Option<&[u8]> {
            (src == ROM).then_some(&self.rom[..])
        }

        fn access(&self, _ctl: &(), _c: BusCycle) -> Access<()> {
            Access {
                ctl: (),
                lost: false,
            }
        }

        fn io_map(&self) -> IoMap {
            io_map(&[(0xC000, 0xCFFF, AddrClass::Device, AddrClass::Device)])
        }

        fn ctl_io_map(&self) -> IoMap {
            io_map(&[])
        }
    }

    impl ConcreteMachine for Plain {
        type Action = ();

        fn io_read(
            &mut self,
            _ctl: &mut (),
            _addr: u16,
            _cycle: u64,
            _ram: &mut dyn RamView,
        ) -> u8 {
            0
        }

        fn io_write(
            &mut self,
            _ctl: &mut (),
            _addr: u16,
            _d: u8,
            _cycle: u64,
            _ram: &mut dyn RamView,
        ) {
        }

        fn interrupt(&mut self, _ctl: &(), cycle: u64) -> Option<Entry> {
            let p = self.period?;
            (cycle >= self.next_nmi.max(p)).then_some(Entry::Nmi)
        }

        fn ack(&mut self, e: Entry) {
            if let (Entry::Nmi, Some(p)) = (e, self.period) {
                self.next_nmi = self.next_nmi.max(p) + p;
            }
        }
    }

    /// The build-time run of `m` for `budget` instructions, then discovery
    /// seeded with it.
    pub fn run_and_analyze(m: &mut Plain, budget: u64) -> (Report, concrete::Ran) {
        let opts = options(m);
        let (seed, ran) = concrete::run(
            m,
            &[],
            &opts,
            &Plan {
                budget,
                script: Vec::new(),
                snapshots: 32,
            },
        );
        let mut i = input(&*m, Vec::new());
        i.seed = Some(seed);
        (analyze(&i, Config::default()), ran)
    }

    /// `LDX #0; LDA src,X; STA dst,X; INX; CPX #n; BNE`: a copy loop.
    pub fn copy(src: u16, dst: u16, n: u8) -> Vec<u8> {
        let s = src.to_le_bytes();
        let d = dst.to_le_bytes();
        vec![
            0xA2, 0x00, 0xBD, s[0], s[1], 0x9D, d[0], d[1], 0xE8, 0xE0, n, 0xD0, 0xF5,
        ]
    }
}

const AT_0300: Loc = Loc {
    addr: 0x0300,
    src: RAM,
    off: 0x0300,
};

#[test]
fn two_routines_copied_to_one_address_are_two_ram_versions() {
    use plain::*;
    let mut prog = copy(0xF200, 0x0300, 5);
    prog.extend_from_slice(&[0x20, 0x00, 0x03]);
    prog.extend(copy(0xF210, 0x0300, 5));
    prog.extend_from_slice(&[0x20, 0x00, 0x03]);
    let end = 0xF000 + prog.len() as u16;
    prog.extend_from_slice(&[0x4C, end as u8, (end >> 8) as u8]);
    let mut m = Plain::new(&[
        (0xF000, &prog),
        (0xF200, &[0xA9, 0x01, 0x85, 0x10, 0x60]),
        (0xF210, &[0xA2, 0x02, 0x86, 0x11, 0x60]),
    ]);
    let (r, ran) = run_and_analyze(&mut m, 400);
    assert!(ran.stop.is_none(), "{:?}", ran.stop);
    let forms = r.ram.get(&AT_0300).expect("code at $0300");
    assert_eq!(forms.len(), 2, "{forms:?}");
    let v = r.versions(&options(&m));
    let at: Vec<_> = v
        .at(relift_ramcode::Place {
            src: 0,
            ctx: 0,
            off: 0x300,
        })
        .collect();
    assert_eq!(at.len(), 2);
    assert_ne!(at[0].hash, at[1].hash);
    assert!(
        !misses(&r).contains(&Miss::NoCode(0x0300)),
        "{:?}",
        r.unresolved
    );
    assert!(!ran.recording.executed.is_empty());
}

#[test]
fn a_routine_that_patches_its_own_operand_is_one_version() {
    use plain::*;
    let routine: Vec<u8> = vec![0xAD, 0x00, 0x20, 0xEE, 0x01, 0x03, 0x4C, 0x00, 0x03];
    let mut prog = copy(0xF200, 0x0300, 9);
    prog.extend_from_slice(&[0x4C, 0x00, 0x03]);
    let mut m = Plain::new(&[(0xF000, &prog), (0xF200, &routine)]);
    let (r, _) = run_and_analyze(&mut m, 300);
    if !relift_cpu_mos6502::has_live(Variant::Nmos, 0xAD) {
        eprintln!("SKIPPED: the 6502 templates have no live forms; regenerate them");
        return;
    }
    assert_eq!(
        r.ram.get(&AT_0300).map(|f| f.len()),
        Some(1),
        "{:?}",
        r.ram.get(&AT_0300)
    );
    let form = r.ram[&AT_0300].values().next().expect("one form");
    assert_eq!(form.mask, vec![true, false, false]);
    assert!(
        !r.unresolved
            .get(&AT_0300)
            .is_some_and(|m| m.contains(&Miss::SelfModifying)),
        "{:?}",
        r.unresolved
    );
    let jmp = Loc {
        addr: 0x0306,
        src: RAM,
        off: 0x0306,
    };
    let f = r.ram[&jmp].values().next().expect("the jump");
    assert_eq!(
        f.mask,
        vec![true, true, true],
        "a transfer keeps its operands"
    );
}

#[test]
fn a_program_parked_in_jmp_self_does_its_work_in_nmi() {
    use plain::*;
    let mut nmi = copy(0xF200, 0x0300, 5);
    nmi.extend_from_slice(&[0x20, 0x00, 0x03, 0x40]);
    let mut m = Plain::new(&[
        (0xF000, &[0x78, 0x4C, 0x01, 0xF0]),
        (0xF100, &nmi),
        (0xF200, &[0xA9, 0x05, 0x85, 0x10, 0x60]),
    ]);
    let ran_at = |ran: &concrete::Ran| ran.recording.executed.iter().any(|f| f.addr == 0x0300);
    let (_, ran) = run_and_analyze(&mut m, 200);
    assert!(ran.stop.is_none(), "{:?}", ran.stop);
    assert_eq!(ran.interrupts, [0, 0, 0]);
    assert!(!ran_at(&ran), "no NMI, nothing runs in RAM");
    m.period = Some(500);
    m.next_nmi = 0;
    let (r, ran) = run_and_analyze(&mut m, 600);
    assert!(ran.stop.is_none(), "{:?}", ran.stop);
    assert!(ran.interrupts[1] >= 2, "{:?}", ran.interrupts);
    assert_eq!(ran.interrupts[0], 0, "IRQ is masked by SEI");
    assert!(
        ran_at(&ran),
        "the NMI handler ran the copied routine: steps {} cycles {} ram {:?} stores {:?}",
        ran.steps,
        ran.cycles,
        ran.recording
            .executed
            .iter()
            .map(|f| f.addr)
            .collect::<Vec<_>>(),
        ran.recording
            .stores
            .keys()
            .map(|p| p.off)
            .collect::<Vec<_>>()
    );
    assert!(r.ram.contains_key(&AT_0300), "{:?}", r.unresolved);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn a_pushed_address_rts_table_and_a_copied_vector_give_their_targets() {
    use plain::*;
    let dispatch = [
        0xAD, 0x00, 0xC0, 0x29, 0x01, 0xAA, 0xBD, 0x42, 0xF0, 0x48, 0xBD, 0x40, 0xF0, 0x48, 0x60,
    ];
    let mut vector = copy(0xF280, 0x0200, 2);
    vector.extend_from_slice(&[0x6C, 0x00, 0x02]);
    let m = Plain::new(&[
        (0xF000, &dispatch),
        (0xF030, &[0x4C, 0x00, 0xF1]),
        (0xF038, &[0x4C, 0x00, 0xF1]),
        (0xF040, &[0x2F, 0x37, 0xF0, 0xF0]),
        (0xF100, &vector),
        (0xF280, &[0x00, 0xF3]),
        (0xF300, &[0x4C, 0x00, 0xF3]),
    ]);
    let r = analyze(&input(&m, Vec::new()), Config::default());
    let rom = |a: u16| Loc {
        addr: a,
        src: ROM,
        off: u32::from(a - 0xD000),
    };
    for a in [0xF030, 0xF038, 0xF100, 0xF300] {
        assert!(r.code.contains_key(&rom(a)), "{a:04x}: {:?}", r.unresolved);
    }
    assert!(!r.code.contains_key(&rom(0xF040)), "the table is not code");
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn a_hint_for_an_unknown_vector_does_not_resolve_it() {
    use plain::*;
    let m = Plain::new(&[(0xF000, &[0x6C, 0x00, 0x02]), (0xF300, &[0x4C, 0x00, 0xF3])]);
    let mut source = input(&m, Vec::new());
    source.vectors.insert(0x0200, BTreeSet::from([0xF300]));
    let r = analyze(&source, Config::default());
    assert!(found(&r, 0xF300, ROM, 0x2300));
    assert!(
        misses(&r).contains(&Miss::RamVector(0x0200)),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn a_missing_jump_operand_does_not_create_a_target() {
    use plain::*;
    let m = Plain::new(&[(0xF000, &[0x4C, 0xFE, 0x02]), (0xF3EA, &[0x4C, 0xEA, 0xF3])]);
    let r = analyze(
        &input(
            &m,
            vec![Load {
                src: RAM,
                off: 0x02FE,
                bytes: vec![0x4C, 0xEA],
            }],
        ),
        Config::default(),
    );
    assert!(!r.via.contains_key(&0x00EA), "{:?}", r.via);
    assert!(
        misses(&r).contains(&Miss::NoCode(0x0300)),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn a_65c02_opcode_lifts_only_under_its_variant() {
    use plain::*;
    let mut m = Plain::new(&[(0xF000, &[0x80, 0x10, 0x4C, 0x00, 0xF0])]);
    m.rom[0x2012..0x2015].copy_from_slice(&[0x4C, 0x12, 0xF0]);
    let target = Loc {
        addr: 0xF012,
        src: ROM,
        off: 0x2012,
    };
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(!r.code.contains_key(&target), "NMOS $80 is a two-byte NOP");
    m.variant = Variant::Wdc;
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(r.code.contains_key(&target), "65C02 $80 is BRA");
}

mod board {
    use super::*;

    pub const CHIP: SourceId = SourceId(1);
    pub const FIXED: SourceId = SourceId(2);
    pub const HIGH: SourceId = SourceId(3);
    pub const IO: SourceId = SourceId(4);

    /// The board's state: the banks of the windows at `$8000`, `$A000` and
    /// `$E000` (`None` not known) and the serial register's write count.
    #[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
    pub struct Ctl {
        pub w: [Option<u8>; 3],
        pub count: u8,
    }

    /// RAM `$0000`-`$1FFF`; I/O `$4000`-`$5FFF` (`$4000`/`$4001` select the
    /// `$8000`/`$A000` banks by data, a read of `$4002` selects bank 1 at
    /// `$8000`, `$5000` is a serial register whose accepted write count
    /// selects the `$A000` bank and ignores a write right after a write);
    /// two 8 KiB windows from a 32 KiB chip; fixed ROM `$C000`-`$DFFF`; a
    /// `$E000` window from two 8 KiB banks. With `conflicts`, a write to
    /// the `$8000` window selects the `$A000` bank with the byte the ROM
    /// drives there ANDed in.
    pub struct Board {
        pub chip: Vec<u8>,
        pub fixed: Vec<u8>,
        pub high: Vec<u8>,
        pub conflicts: bool,
        pub starts: Vec<Ctl>,
    }

    impl Board {
        pub fn new(fixed_code: &[u8]) -> Board {
            let mut fixed = vec![0xEAu8; 0x2000];
            fixed[..fixed_code.len()].copy_from_slice(fixed_code);
            fixed[0x1F00] = 0x40;
            let mut high = vec![0xEAu8; 0x4000];
            for b in 0..2 {
                high[b * 0x2000 + 0x1FFA..b * 0x2000 + 0x2000]
                    .copy_from_slice(&[0x00, 0xDF, 0x00, 0xC0, 0x00, 0xDF]);
            }
            Board {
                chip: vec![0xEAu8; 0x8000],
                fixed,
                high,
                conflicts: false,
                starts: vec![Ctl {
                    w: [Some(0), Some(0), Some(0)],
                    count: 0,
                }],
            }
        }

        /// Puts `b` at `off` of bank `bank` of the chip.
        pub fn chip_at(&mut self, bank: usize, off: usize, b: &[u8]) {
            let o = bank * 0x2000 + off;
            self.chip[o..o + b.len()].copy_from_slice(b);
        }

        pub fn window(page: u8) -> Option<usize> {
            match page {
                0x80..=0x9F => Some(0),
                0xA0..=0xBF => Some(1),
                0xE0..=0xFF => Some(2),
                _ => None,
            }
        }

        fn bank_page(w: usize, bank: u8, page: u8) -> PageMap {
            let (src, base) = match w {
                0 => (CHIP, 0x80),
                1 => (CHIP, 0xA0),
                _ => (HIGH, 0xE0),
            };
            PageMap {
                src,
                off: u32::from(bank) * 0x2000 + (u32::from(page - base) << 8),
            }
        }

        fn banks(w: usize) -> u8 {
            if w == 2 { 2 } else { 4 }
        }
    }

    impl Machine for Board {
        type Ctl = Ctl;

        fn variant(&self) -> Variant {
            Variant::Nmos
        }

        fn power_on(&self) -> Vec<Ctl> {
            self.starts.clone()
        }

        fn join_ctl(&self, a: &Ctl, b: &Ctl) -> Ctl {
            let mut w = a.w;
            for (x, y) in w.iter_mut().zip(b.w) {
                if *x != y {
                    *x = None;
                }
            }
            Ctl {
                w,
                count: if a.count == b.count { a.count } else { 0 },
            }
        }

        fn read_page(&self, ctl: &Ctl, page: u8) -> PageMap {
            let off = u32::from(page) << 8;
            match page {
                0x00..=0x1F => PageMap { src: RAM, off },
                0x40..=0x5F => PageMap { src: IO, off },
                0xC0..=0xDF => PageMap {
                    src: FIXED,
                    off: off - 0xC000,
                },
                p => match Board::window(p) {
                    Some(w) => Board::bank_page(w, ctl.w[w].unwrap_or(0), p),
                    None => PageMap { src: IO, off },
                },
            }
        }

        fn page_candidates(&self, ctl: &Ctl, page: u8) -> Vec<PageMap> {
            match Board::window(page) {
                Some(w) if ctl.w[w].is_none() => (0..Board::banks(w))
                    .map(|b| Board::bank_page(w, b, page))
                    .collect(),
                _ => vec![self.read_page(ctl, page)],
            }
        }

        fn assume(&self, ctl: &Ctl, page: u8, p: PageMap) -> Ctl {
            let mut c = *ctl;
            if let Some(w) = Board::window(page) {
                c.w[w] = Some((p.off / 0x2000) as u8);
            }
            c
        }

        fn source_kind(&self, src: SourceId) -> SourceKind {
            match src {
                RAM => SourceKind::Ram,
                IO => SourceKind::Io,
                _ => SourceKind::Rom,
            }
        }

        fn source_name(&self, src: SourceId) -> String {
            ["ram", "chip", "fixed", "high", "io"][usize::from(src.0)].into()
        }

        fn rom(&self, src: SourceId) -> Option<&[u8]> {
            match src {
                CHIP => Some(&self.chip),
                FIXED => Some(&self.fixed),
                HIGH => Some(&self.high),
                _ => None,
            }
        }

        fn access(&self, ctl: &Ctl, c: BusCycle) -> Access<Ctl> {
            let mut n = *ctl;
            let mut lost = false;
            match (c.addr, c.write) {
                (0x4000 | 0x4001, true) => {
                    n.w[usize::from(c.addr & 1)] = c.data.map(|d| d & 3);
                    lost = c.data.is_none();
                }
                (0x4002, false) => n.w[0] = Some(1),
                (0x5000, true) if !c.prev_write => {
                    n.count = n.count.wrapping_add(1);
                    n.w[1] = Some(n.count & 1);
                }
                (0x8000..=0x9FFF, true) if self.conflicts => {
                    n.w[1] = match (c.data, c.rom) {
                        (Some(d), Some(r)) => Some(d & r & 3),
                        _ => None,
                    };
                    lost = n.w[1].is_none();
                }
                _ => {}
            }
            Access { ctl: n, lost }
        }

        fn io_map(&self) -> IoMap {
            io_map(&[
                (0x4000, 0x5FFF, AddrClass::Device, AddrClass::Device),
                (0x8000, 0xFFFF, AddrClass::Memory, AddrClass::Device),
            ])
        }

        fn ctl_io_map(&self) -> IoMap {
            io_map(&[
                (0x4000, 0x4002, AddrClass::Device, AddrClass::Device),
                (0x5000, 0x5000, AddrClass::Device, AddrClass::Device),
                (0x8000, 0x9FFF, AddrClass::Memory, AddrClass::Device),
            ])
        }
    }

    pub fn chip_loc(addr: u16, bank: u32) -> Loc {
        let base = if addr >= 0xA000 { 0xA000 } else { 0x8000 };
        Loc {
            addr,
            src: CHIP,
            off: bank * 0x2000 + u32::from(addr - base),
        }
    }

    pub fn fixed_loc(addr: u16) -> Loc {
        Loc {
            addr,
            src: FIXED,
            off: u32::from(addr - 0xC000),
        }
    }
}

#[test]
fn a_window_switched_by_an_unknown_write_forks_and_the_other_window_stays_known() {
    use board::*;
    let mut m = Board::new(&[
        0xA9, 0x02, 0x8D, 0x01, 0x40, 0xAD, 0x10, 0x40, 0x8D, 0x00, 0x40, 0x20, 0x00, 0x80, 0x4C,
        0x00, 0xA0,
    ]);
    for b in 0..4 {
        m.chip_at(b, 0, &[0x60]);
        m.chip_at(b, 0x10, &[0x4C, 0x10, 0x80]);
    }
    m.chip_at(2, 0, &[0x4C, 0x00, 0xA0]);
    let r = analyze(&input(&m, Vec::new()), Config::default());
    for b in 0..4 {
        assert!(
            r.code.contains_key(&chip_loc(0x8000, b)),
            "bank {b} at $8000"
        );
    }
    let at_a000: Vec<&Loc> = r.code.keys().filter(|l| l.addr == 0xA000).collect();
    assert_eq!(
        at_a000,
        vec![&chip_loc(0xA000, 2)],
        "only the known bank at $A000"
    );
    assert!(!misses(&r).contains(&Miss::Banking), "{:?}", r.unresolved);
}

#[test]
fn a_read_switches_a_window() {
    use board::*;
    let mut m = Board::new(&[0xAD, 0x02, 0x40, 0x4C, 0x00, 0x80]);
    m.chip_at(0, 0, &[0x4C, 0x00, 0x80]);
    m.chip_at(1, 0, &[0x4C, 0x00, 0x80]);
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(r.code.contains_key(&chip_loc(0x8000, 1)));
    assert!(!r.code.contains_key(&chip_loc(0x8000, 0)));
}

#[test]
fn a_register_that_ignores_the_second_write_of_a_read_modify_write() {
    use board::*;
    let mut m = Board::new(&[0xEE, 0x00, 0x50, 0x4C, 0x00, 0xA0]);
    m.chip_at(0, 0, &[0x4C, 0x00, 0x80]);
    m.chip_at(1, 0, &[0x4C, 0x00, 0xA0]);
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(
        r.code.contains_key(&chip_loc(0xA000, 1)),
        "{:?}",
        r.code
            .keys()
            .filter(|l| l.addr >= 0xA000 && l.addr < 0xC000)
            .collect::<Vec<_>>()
    );
    assert!(
        !r.code.contains_key(&chip_loc(0xA000, 0)),
        "the RMW's second write is ignored"
    );
}

#[test]
fn a_bus_conflict_ands_the_rom_byte_into_the_bank_number() {
    use board::*;
    let mut m = Board::new(&[0xA9, 0xFF, 0x8D, 0x10, 0x80, 0x4C, 0x00, 0xA0]);
    m.chip_at(0, 0x10, &[0x01]);
    m.chip_at(1, 0, &[0x4C, 0x00, 0xA0]);
    m.chip_at(3, 0, &[0x4C, 0x00, 0xA0]);
    m.conflicts = true;
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(r.code.contains_key(&chip_loc(0xA000, 1)));
    assert!(
        !r.code.contains_key(&chip_loc(0xA000, 3)),
        "$FF alone would select bank 3"
    );
}

#[test]
fn reset_is_followed_in_every_power_on_state() {
    use board::*;
    let mut m = Board::new(&[0x4C, 0x00, 0xA0]);
    m.chip_at(0, 0, &[0x4C, 0x00, 0xA0]);
    m.chip_at(1, 0, &[0x4C, 0x00, 0xA0]);
    let start = |b| Ctl {
        w: [Some(0), Some(b), Some(0)],
        count: 0,
    };
    m.starts = vec![start(0), start(1)];
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(r.code.contains_key(&chip_loc(0xA000, 0)));
    assert!(r.code.contains_key(&chip_loc(0xA000, 1)));
}

#[test]
fn an_interrupt_with_its_vector_bank_not_known_takes_each_candidate_vector() {
    use board::*;
    let mut m = Board::new(&[0x4C, 0x00, 0xC0]);
    m.fixed[0x100] = 0x40;
    m.fixed[0x200] = 0x40;
    m.high[0x1FFA..0x1FFC].copy_from_slice(&[0x00, 0xC1]);
    m.high[0x3FFA..0x3FFC].copy_from_slice(&[0x00, 0xC2]);
    m.starts = vec![Ctl {
        w: [Some(0), Some(0), None],
        count: 0,
    }];
    let r = analyze(&input(&m, Vec::new()), Config::default());
    assert!(
        r.code.contains_key(&fixed_loc(0xC000)),
        "RESET from either bank"
    );
    assert!(
        r.code.contains_key(&fixed_loc(0xC100)),
        "the NMI vector of bank 0"
    );
    assert!(
        r.code.contains_key(&fixed_loc(0xC200)),
        "the NMI vector of bank 1"
    );
    assert!(
        !misses(&r).iter().any(|m| matches!(m, Miss::RamVector(_))),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn the_machine_names_its_control_registers() {
    use board::*;
    let m = Board::new(&[]);
    let map = m.ctl_io_map();
    assert_eq!(map.ranges.len(), 3);
    let _ = Root::At {
        addr: 0xC000,
        ctl: m.power_on()[0],
    };
}
