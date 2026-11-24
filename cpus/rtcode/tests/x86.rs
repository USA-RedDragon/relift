//! Code written at run time on IA-32, through the real frontend: a JIT
//! function's bytes run in the engine give what the same bytes gave on the
//! host CPU (`sum` below, recorded natively on this PC from a static i386
//! program built with `zig cc -target x86-linux-musl`).

use relift_cpu_x86::X86;
use relift_ir::interp::{self, Fault, GuestMemory, Intrinsics};
use relift_rtcode::{Engine, Exit, FrontendDecoder, Host, Kind, Page, Step, Stop};

/// sum(n): eax = 0; do { eax += (3 * ecx) ^ ecx } while (--ecx); ret.
const SUM: [u8; 16] = [
    0x8b, 0x4c, 0x24, 0x04, 0x31, 0xc0, 0x8d, 0x14, 0x49, 0x31, 0xca, 0x01, 0xd0, 0xe2, 0xf7, 0xc3,
];

/// What the native run printed for sum(1), sum(10), sum(1000).
const NATIVE: [(u32, u32); 3] = [(1, 2), (10, 126), (1000, 1_348_920)];

/// What the native run printed for sum(10) after the same rewrite.
const NATIVE_REWRITTEN: u32 = 165;

const CODE: u64 = 0x1000;
const STACK: u64 = 0x8000;
const BACK: u32 = 0x0000_dead;

struct Fake {
    mem: Vec<u8>,
    regs: Vec<u128>,
    writes: u32,
    stops: Vec<String>,
}

impl GuestMemory for Fake {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let a = addr as usize;
        let s = self.mem.get(a..a + buf.len()).ok_or(Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        })?;
        buf.copy_from_slice(s);
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let a = addr as usize;
        if a < 0x2000 {
            self.writes += 1;
        }
        let d = self.mem.get_mut(a..a + data.len()).ok_or(Fault {
            addr,
            size: data.len() as u32,
            write: true,
        })?;
        d.copy_from_slice(data);
        Ok(())
    }
}

struct NoIntr;

impl Intrinsics for NoIntr {
    fn call(&mut self, name: &'static str, _: &[u128]) -> Result<u128, interp::Error> {
        Err(interp::Error::UnknownIntrinsic(name))
    }
}

struct H<'a>(&'a mut Fake, NoIntr);

impl Host for H<'_> {
    fn page_size(&self) -> u64 {
        0x1000
    }
    fn page(&mut self, addr: u64) -> Page {
        Page {
            kind: if addr / 0x1000 == 1 {
                Kind::Run
            } else {
                Kind::None
            },
            pristine: false,
            generation: self.0.writes,
            checked: false,
        }
    }
    fn watch(&mut self, _: u64) {}
    fn leaves_at(&mut self, addr: u64) -> bool {
        addr == u64::from(BACK)
    }
    fn load(&mut self, regs: &mut [u128]) {
        regs.copy_from_slice(&self.0.regs);
    }
    fn store(&mut self, regs: &[u128]) {
        self.0.regs.copy_from_slice(regs);
    }
    fn fetch(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        self.0.read(addr, buf)
    }
    fn parts(&mut self) -> (&mut dyn GuestMemory, &mut dyn Intrinsics) {
        (&mut *self.0, &mut self.1)
    }
    fn trap(&mut self, code: u32, pc: u64, _: u64) -> Step {
        self.0.stops.push(format!("trap {code:#x} at {pc:#x}"));
        Step::Leave
    }
    fn slow(&mut self, code: u32, pc: u64, _: u64) -> Step {
        self.0.stops.push(format!("slow {code:#x} at {pc:#x}"));
        Step::Leave
    }
    fn stop(&mut self, pc: u64, why: &Stop) {
        self.0.stops.push(format!("stop at {pc:#x}: {why:?}"));
    }
    fn direct(&self) -> bool {
        false
    }
    fn call(&mut self, _: u64) -> Option<u64> {
        None
    }
    fn due(&mut self) -> bool {
        false
    }
    fn poll(&mut self, _: u64) -> Step {
        Step::Continue
    }
}

fn call_sum(e: &Engine, f: &mut Fake, n: u32) -> u32 {
    let esp = relift_cpu_x86::regs::ESP.index();
    let sp = STACK - 8;
    f.mem[sp as usize..sp as usize + 4].copy_from_slice(&BACK.to_le_bytes());
    f.mem[sp as usize + 4..sp as usize + 8].copy_from_slice(&n.to_le_bytes());
    f.regs[esp] = u128::from(sp);
    assert_eq!(
        e.run(&mut H(f, NoIntr), CODE),
        Exit::At(u64::from(BACK)),
        "{:?}",
        f.stops
    );
    assert_eq!(
        f.regs[esp],
        u128::from(sp + 4),
        "ret popped the return address"
    );
    f.regs[0] as u32
}

#[test]
fn a_jit_function_gives_what_the_host_cpu_gave() {
    let e = Engine::new(Box::new(FrontendDecoder {
        frontend: X86,
        max_len: 15,
    }));
    let mut f = Fake {
        mem: vec![0; 0x9000],
        regs: vec![0; e.slots()],
        writes: 0,
        stops: Vec::new(),
    };
    f.mem[CODE as usize..CODE as usize + SUM.len()].copy_from_slice(&SUM);
    for (n, want) in NATIVE {
        assert_eq!(call_sum(&e, &mut f, n), want, "sum({n})");
    }
    let traces = e.stats.traces.load(std::sync::atomic::Ordering::Relaxed);
    assert!(traces <= 3, "the loop reuses its traces: {traces}");
    f.write(CODE + 9, &[0x89, 0xd2]).expect("in memory");
    assert_eq!(
        call_sum(&e, &mut f, 10),
        NATIVE_REWRITTEN,
        "xor edx, ecx rewritten to mov edx, edx"
    );
}
