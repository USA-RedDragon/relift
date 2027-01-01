//! Live templates against fixed ones: for every opcode of every template
//! set that has a live form, the block from `lift_bytes_live` run over a
//! memory that holds the instruction ends in the same registers, memory,
//! clock and next address as the block from `lift_bytes`, its bus log being
//! the fixed one's plus the reads of its own operand bytes. A control
//! transfer keeps its operands fixed and matched.

use std::cell::RefCell;

use relift_cpu_mos6502::{
    ENTRY, JAM, Options, POLL, STP, Variant, WAI, has_live, lift_bytes, lift_bytes_live,
    matched_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, IoMap};

const PC: u16 = 0x0400;

struct Bus {
    mem: Vec<u8>,
    clock: u64,
    log: Vec<(u16, u8, bool)>,
}

struct Dev<'a> {
    bus: &'a RefCell<Bus>,
    map: &'a IoMap,
}

struct NoMem;

impl GuestMemory for NoMem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        })
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: data.len() as u32,
            write: true,
        })
    }
}

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.bus.borrow_mut().clock += cycles;
    }

    fn map(&self) -> &IoMap {
        self.map
    }

    fn io_read(
        &mut self,
        _m: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u16;
        buf[0] = b.mem[usize::from(a)];
        let v = buf[0];
        b.log.push((a, v, false));
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let a = addr as u16;
        b.mem[usize::from(a)] = data[0];
        b.log.push((a, data[0], true));
        Ok(())
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Intr;

impl Intrinsics for Intr {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            JAM | STP | WAI | POLL => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

const SETS: [Variant; 5] = [
    Variant::Nmos,
    Variant::Sc02,
    Variant::Synertek,
    Variant::Rockwell,
    Variant::Wdc,
];

fn opts(v: Variant, map: &IoMap) -> Options {
    let mut o = Options::new(map.clone());
    o.variant = v;
    o
}

/// A small deterministic generator.
fn next(seed: &mut u64) -> u64 {
    *seed ^= *seed << 13;
    *seed ^= *seed >> 7;
    *seed ^= *seed << 17;
    *seed
}

struct Out {
    regs: Vec<u128>,
    mem: Vec<u8>,
    clock: u64,
    next: u64,
    log: Vec<(u16, u8, bool)>,
}

/// Runs the instruction at `PC` from `st` over `mem`, following the paths of
/// its decisions until it leaves the instruction.
fn run(live: bool, o: &Options, map: &IoMap, mem: &[u8], st: &State) -> Option<Out> {
    let bus = RefCell::new(Bus {
        mem: mem.to_vec(),
        clock: 0,
        log: Vec::new(),
    });
    let mut s = st.clone();
    let mut pc = u64::from(PC);
    let bytes: Vec<u8> = mem[usize::from(PC)..usize::from(PC) + 8].to_vec();
    for _ in 0..16 {
        let l = if live {
            lift_bytes_live(&bytes, pc, o)
        } else {
            lift_bytes(&bytes, pc, o)
        }
        .ok()?;
        let mut dev = Dev { bus: &bus, map };
        let r = interp::run_verified(&l.block, &mut s, &mut NoMem, &mut Intr, &mut dev).ok()?;
        pc = r.next;
        if pc <= 0xFFFF || pc >= ENTRY {
            break;
        }
    }
    let b = bus.into_inner();
    Some(Out {
        regs: s.regs,
        mem: b.mem,
        clock: b.clock,
        next: pc,
        log: b.log,
    })
}

#[test]
fn interrupt_frames_match_the_entry_bus_writes() {
    use relift_cpu_mos6502::{Entry, lift::interrupt_frame};

    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    for variant in [Variant::Mos6510, Variant::Sc02] {
        for entry in [Entry::Irq, Entry::Nmi] {
            let block = lift_bytes(&[], entry.addr(), &opts(variant, &map))
                .unwrap()
                .block;
            let bus = RefCell::new(Bus {
                mem: vec![0; 0x10000],
                clock: 0,
                log: Vec::new(),
            });
            let mut dev = Dev {
                bus: &bus,
                map: &map,
            };
            for s in 0..=u8::MAX {
                let mut st = State::new(regs::DECLS.len());
                st.regs[regs::S.index()] = s.into();
                interp::run_verified(&block, &mut st, &mut NoMem, &mut Intr, &mut dev).unwrap();
                let mut writes: Vec<_> = bus
                    .borrow_mut()
                    .log
                    .drain(..)
                    .filter_map(|(a, _, w)| w.then_some(u32::from(a)))
                    .collect();
                writes.sort_unstable();
                let frame: Vec<_> = (0..0x300)
                    .filter(|&a| interrupt_frame(Some(s.into()), a))
                    .collect();
                assert_eq!(writes, frame, "{variant:?} {entry:?} S={s:02x}");
            }
        }
    }
    for a in 0..=0xffff {
        assert_eq!(interrupt_frame(None, a), (0x100..0x200).contains(&a));
    }
}

#[test]
fn every_live_template_runs_as_its_fixed_one() {
    let map = IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    };
    let mut seed = 0x9E37_79B9_7F4A_7C15u64;
    let mut checked = 0usize;
    for v in SETS {
        let o = opts(v, &map);
        for op in 0..=u8::MAX {
            if !has_live(v, op) {
                continue;
            }
            for case in 0..6 {
                let mut mem: Vec<u8> = (0..0x1_0000).map(|_| next(&mut seed) as u8).collect();
                mem[usize::from(PC)] = op;
                if case == 0 {
                    mem[usize::from(PC) + 1] = 0xFF;
                    mem[usize::from(PC) + 2] = 0x00;
                }
                let mut st = State::new(regs::DECLS.len());
                for (i, d) in regs::DECLS.iter().enumerate() {
                    let bits = d.width.bits();
                    if bits <= 16 {
                        st.regs[i] = u128::from(next(&mut seed)) & ((1u128 << bits) - 1);
                    }
                }
                st.regs[regs::PC.index()] = u128::from(PC);
                let window: Vec<u8> = mem[usize::from(PC)..usize::from(PC) + 8].to_vec();
                if !lift_bytes_live(&window, u64::from(PC), &o).is_ok_and(|l| l.live) {
                    continue;
                }
                let fixed = run(false, &o, &map, &mem, &st);
                let live = run(true, &o, &map, &mem, &st);
                let (Some(f), Some(l)) = (fixed, live) else {
                    panic!("{v:?} {op:02x}: one form did not run");
                };
                let at = format!("{v:?} opcode {op:02x} case {case}");
                assert_eq!(f.regs, l.regs, "{at}: registers");
                assert_eq!(f.mem, l.mem, "{at}: memory");
                assert_eq!(f.clock, l.clock, "{at}: clock");
                assert_eq!(f.next, l.next, "{at}: next");
                let mut extra: Vec<(u16, u8, bool)> = l.log.clone();
                for e in &f.log {
                    let i = extra
                        .iter()
                        .position(|x| x == e)
                        .unwrap_or_else(|| panic!("{at}: {e:?} missing"));
                    extra.remove(i);
                }
                for (a, _, w) in extra {
                    assert!(
                        !w && (PC + 1..PC + 3).contains(&a),
                        "{at}: extra access {a:04x}"
                    );
                }
                checked += 1;
            }
        }
    }
    assert!(checked > 5 * 4 * 150, "{checked}");
    assert!((0..=u8::MAX).all(|op| !has_live(Variant::HuC6280, op)));
}

#[test]
fn a_transfer_keeps_its_operands_and_matches_them() {
    let map = IoMap::default();
    let o = opts(Variant::Nmos, &map);
    let lda = [0xAD, 0x34, 0x12, 0, 0, 0, 0, 0];
    assert!(lift_bytes_live(&lda, 0x400, &o).expect("LDA abs").live);
    assert_eq!(
        matched_bytes(&lda, 0x400, &o).expect("LDA"),
        vec![true, false, false]
    );
    for jump in [
        [0x4C, 0x00, 0x30, 0, 0, 0, 0, 0],
        [0x20, 0x00, 0x30, 0, 0, 0, 0, 0],
        [0xD0, 0x10, 0, 0, 0, 0, 0, 0],
        [0x6C, 0x00, 0x02, 0, 0, 0, 0, 0],
    ] {
        let l = lift_bytes_live(&jump, 0x400, &o).expect("a transfer");
        assert!(!l.live, "{:02x}", jump[0]);
        assert!(l.transfer, "{:02x}", jump[0]);
        assert!(
            !relift_cpu_mos6502::has_live(Variant::Nmos, jump[0]),
            "{:02x}",
            jump[0]
        );
        let m = matched_bytes(&jump, 0x400, &o).expect("a transfer");
        assert!(m.iter().all(|x| *x), "{:02x}: {m:?}", jump[0]);
    }
    let ldx = [0xBD, 0xFF, 0x12, 0, 0, 0, 0, 0];
    let l = lift_bytes_live(&ldx, 0x400, &o).expect("LDA abs,X");
    assert!(!l.live, "a continuation must not reread the operands");
    assert_eq!(
        matched_bytes(&ldx, 0x400, &o).expect("LDA abs,X"),
        vec![true; 3]
    );
    let nop = [0xEA, 0, 0, 0, 0, 0, 0, 0];
    assert_eq!(matched_bytes(&nop, 0x400, &o).expect("NOP"), vec![true]);
}
