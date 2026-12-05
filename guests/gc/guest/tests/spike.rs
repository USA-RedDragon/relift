//! The spike: `guests/gc/formats/tests/prog/uart.dol` (devkitPPC, freestanding,
//! prints through the IPL chip's debug UART) booted the HLE way, lifted
//! one instruction at a time by `relift-cpu-ppc` on the Gekko profile and
//! run on the IR interpreter. Its UART lines must equal what Dolphin 2609
//! logs as OSREPORT for the same DOL (headless, Null video backend), kept
//! in `formats/tests/prog/dolphin-osreport.txt`.

use std::collections::HashMap;

use relift_cpu_ppc::lift::{Options, lift_word};
use relift_cpu_ppc::{Profile, regs};
use relift_gc::boot::boot_dol;
use relift_gc::bus::Bus;
use relift_ir::interp::{self, Error, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

const UART: &[u8] = include_bytes!("../../formats/tests/prog/uart.dol");
const DOLPHIN: &str = include_str!("../../formats/tests/prog/dolphin-osreport.txt");

struct Rt;

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            relift_cpu_ppc::fpcore::FCORE => Ok(relift_cpu_ppc::fpcore::eval(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// Runs from the entry until the program reaches its closing `b .`
/// (a branch to itself); gives the bus and the instructions run.
fn run(dol: &[u8]) -> (Bus, usize) {
    let image = boot_dol(dol).expect("boots");
    let mut bus = Bus::new(image.mem1);
    let mut st = State::new(regs::regs().len());
    let opts = Options::new(Profile::Gekko);
    let mut cache: HashMap<u64, Block> = HashMap::new();
    let mut pc = u64::from(image.entry);
    for steps in 0..50_000_000usize {
        let block = match cache.get(&pc) {
            Some(b) => b,
            None => {
                let mut w = [0u8; 4];
                bus.read(pc, &mut w).expect("code in MEM1");
                let l = lift_word(u32::from_be_bytes(w), pc, &opts)
                    .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
                l.block.verify().expect("verifies");
                cache.entry(pc).or_insert(l.block)
            }
        };
        let o = interp::run(block, &mut st, &mut bus, &mut Rt)
            .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
        assert!(
            !matches!(o.flow, Flow::Trap(_)),
            "{pc:#x}: trap {:?}",
            o.flow
        );
        if o.next == pc {
            return (bus, steps);
        }
        pc = o.next;
    }
    panic!("the program did not reach its end");
}

#[test]
fn the_uart_dol_prints_what_dolphin_logs() {
    let (bus, steps) = run(UART);
    let want: Vec<&str> = DOLPHIN.lines().collect();
    assert_eq!(bus.uart_lines(), want, "after {steps} instructions");
}
