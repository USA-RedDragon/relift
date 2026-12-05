//! The spike: `guests/gc/formats/tests/prog/uart.dol` (devkitPPC, freestanding,
//! prints through the IPL chip's debug UART) booted the HLE way, lifted
//! one instruction at a time by `relift-cpu-ppc` on the Gekko profile and
//! run on the IR interpreter. Its UART lines must equal what Dolphin 2609
//! logs as OSREPORT for the same DOL (headless, Null video backend), kept
//! in `formats/tests/prog/uart-dolphin.txt`.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use relift_cpu_ppc::lift::{Options, lift_word};
use relift_cpu_ppc::{Profile, regs};
use relift_gc::boot::{BOOT_HID2, BOOT_MSR, BOOT_SPRS, boot_dol};
use relift_gc::bus::Bus;
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

const UART: &[u8] = include_bytes!("../../formats/tests/prog/uart.dol");
const UART_DOLPHIN: &str = include_str!("../../formats/tests/prog/uart-dolphin.txt");
const PS: &[u8] = include_bytes!("../../formats/tests/prog/ps.dol");
const PS_DOLPHIN_INTERP: &str = include_str!("../../formats/tests/prog/ps-dolphin-interp.txt");
const PS_DOLPHIN_JIT: &str = include_str!("../../formats/tests/prog/ps-dolphin-jit.txt");
const SUP: &[u8] = include_bytes!("../../formats/tests/prog/sup.dol");
const SUP_DOLPHIN: &str = include_str!("../../formats/tests/prog/sup-dolphin-interp.txt");

/// The runtime's intrinsics as the test gives them: the FP core and the
/// guarded loads and stores of the quantized instructions, over the same
/// bus the interpreter uses (stores applied after the instruction, as the
/// runtime does).
struct Rt {
    bus: Rc<RefCell<Bus>>,
    stores: Vec<(u64, u128, usize)>,
    /// The values of the locked-cache DMA requests, for the bus to run.
    dma: Vec<u64>,
}

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            relift_cpu_ppc::lift::LOAD_IF => {
                if a[0] & 1 == 0 {
                    return Ok(0);
                }
                let mut buf = vec![0u8; a[2] as usize];
                self.bus
                    .borrow_mut()
                    .read(a[1] as u64, &mut buf)
                    .map_err(Error::Fault)?;
                Ok(buf.iter().fold(0, |v, b| (v << 8) | u128::from(*b)))
            }
            relift_cpu_ppc::lift::STORE_IF => {
                if a[0] & 1 == 1 {
                    self.stores.push((a[1] as u64, a[2], a[3] as usize));
                }
                Ok(0)
            }
            relift_cpu_ppc::lift::SUP => {
                if a[2] == 0 {
                    return Ok(0);
                }
                match a[0] {
                    // WPAR: no gather pipe, its buffer is empty.
                    4 => Ok(a[1] & !1),
                    // The locked-cache DMA, run by the bus after the block.
                    6 => {
                        self.dma.push(a[1] as u64);
                        Ok(0)
                    }
                    // icbi and ICFI: the interpreter lifts every instruction
                    // afresh, so there is nothing to invalidate.
                    7 | 8 => Ok(0),
                    op => panic!("supervisor operation {op} in a test program"),
                }
            }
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

/// The bus as the interpreter's guest memory.
struct Mem(Rc<RefCell<Bus>>);

impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        self.0.borrow_mut().read(addr, buf)
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        self.0.borrow_mut().write(addr, data)
    }
}

/// The slot of SPR number `n` (the order of `system.sail`'s `SprIndex`).
fn spr_slot(n: u32) -> usize {
    const PLAIN: &[u32] = &[
        26, 27, 272, 273, 274, 275, 19, 18, 25, 282, 528, 529, 530, 531, 532, 533, 534, 535, 536,
        537, 538, 539, 540, 541, 542, 543, 560, 561, 562, 563, 564, 565, 566, 567, 568, 569, 570,
        571, 572, 573, 574, 575, 921, 922, 923, 952, 953, 954, 955, 956, 957, 958, 936, 939, 940,
        1008, 1009, 1010, 1011, 1013, 1017, 1019, 1020, 1021, 1022,
    ];
    PLAIN.iter().position(|&p| p == n).expect("a plain SPR")
}

/// Runs from the entry until the program reaches its closing `b .`
/// (a branch to itself); gives the bus and the instructions run.
fn run(dol: &[u8]) -> (Bus, usize) {
    let image = boot_dol(dol).expect("boots");
    let bus = Rc::new(RefCell::new(Bus::new(image.mem1)));
    let mut mem = Mem(bus.clone());
    let mut rt = Rt {
        bus: bus.clone(),
        stores: Vec::new(),
        dma: Vec::new(),
    };
    let mut st = State::new(regs::regs().len());
    st.regs[regs::MSR.index()] = u128::from(BOOT_MSR);
    st.regs[regs::HID2.index()] = u128::from(BOOT_HID2);
    for &(n, v) in BOOT_SPRS {
        st.regs[regs::spr(spr_slot(n)).index()] = u128::from(v);
    }
    let opts = Options {
        supervisor: true,
        ..Options::new(Profile::Gekko)
    };
    let mut cache: HashMap<u64, Block> = HashMap::new();
    let mut pc = u64::from(image.entry);
    for steps in 0..500_000_000usize {
        let block = match cache.get(&pc) {
            Some(b) => b,
            None => {
                let mut w = [0u8; 4];
                mem.read(pc, &mut w).expect("code in MEM1");
                let l = lift_word(u32::from_be_bytes(w), pc, &opts)
                    .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
                l.block.verify().expect("verifies");
                cache.entry(pc).or_insert(l.block)
            }
        };
        let o = interp::run(block, &mut st, &mut mem, &mut rt)
            .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
        for (addr, v, n) in rt.stores.drain(..) {
            let bytes = v.to_be_bytes();
            mem.write(addr, &bytes[16 - n..]).expect("quantized store");
        }
        for v in rt.dma.drain(..) {
            bus.borrow_mut().lc_dma((v >> 32) as u32, v as u32);
        }
        assert!(
            !matches!(o.flow, Flow::Trap(_)),
            "{pc:#x}: trap {:?}",
            o.flow
        );
        if o.next == pc {
            drop(mem);
            drop(rt);
            let bus = Rc::try_unwrap(bus).ok().expect("one owner").into_inner();
            return (bus, steps);
        }
        pc = o.next;
    }
    panic!("the program did not reach its end");
}

#[test]
fn the_uart_dol_prints_what_dolphin_logs() {
    let (bus, steps) = run(UART);
    let want: Vec<&str> = UART_DOLPHIN.lines().collect();
    assert_eq!(bus.uart_lines(), want, "after {steps} instructions");
}

const PS_SETTLED: &str = include_str!("../../formats/tests/prog/ps-settled.txt");
const PS_EXPECTED: &str = include_str!("../../formats/tests/prog/ps-expected.txt");

/// `ps.dol` checked line for line against `ps-expected.txt`: Dolphin's
/// interpreter's output, except on the lines `ps-settled.txt` lists with
/// the document or hardware test that settles each. Any line where the
/// expected output differs from either Dolphin path must be listed there.
#[test]
fn the_paired_single_dol_prints_what_dolphin_logs() {
    let (bus, steps) = run(PS);
    let got = bus.uart_lines();
    let want: Vec<&str> = PS_EXPECTED.lines().collect();
    let interp: Vec<&str> = PS_DOLPHIN_INTERP.lines().collect();
    let jit: Vec<&str> = PS_DOLPHIN_JIT.lines().collect();
    assert_eq!((want.len(), interp.len()), (jit.len(), jit.len()));
    let settled: Vec<usize> = PS_SETTLED
        .lines()
        .filter(|l| !l.starts_with('#') && !l.trim().is_empty())
        .map(|l| l.split_whitespace().next().unwrap().parse().unwrap())
        .collect();
    let differ: Vec<usize> = (0..want.len())
        .filter(|&i| want[i] != interp[i] || want[i] != jit[i])
        .map(|i| i + 1)
        .collect();
    assert_eq!(
        differ, settled,
        "the expected output leaves Dolphin on lines no source settles"
    );
    let mut broken: Vec<String> = (0..got.len().max(want.len()))
        .filter(|&i| got.get(i).map(String::as_str) != want.get(i).copied())
        .map(|i| {
            format!(
                "{}: relift {:?}, expected {:?}",
                i + 1,
                got.get(i),
                want.get(i)
            )
        })
        .collect();
    let n = broken.len();
    broken.truncate(40);
    assert!(
        broken.is_empty(),
        "after {steps} instructions, {n} lines differ:\n{}",
        broken.join("\n")
    );
}
#[test]
fn the_supervisor_dol_prints_what_dolphins_interpreter_logs() {
    let (bus, steps) = run(SUP);
    let want: Vec<&str> = SUP_DOLPHIN.lines().collect();
    assert_eq!(bus.uart_lines(), want, "after {steps} instructions");
}
