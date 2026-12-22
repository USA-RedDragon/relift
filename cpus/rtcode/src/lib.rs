//! The run-time code engine of a program (docs/abi.md section 6.1), for any
//! guest, behind a C ABI: `relift-rtcode` over the program's CPU frontend, with
//! the runtime's C entries as its [`Host`]. The runtime calls
//! [`rl_rtcode_run`] from its dispatch miss path once the program's
//! generated code registered it (`rl_rtcode_set_engine`); the build
//! generates `rl_rtcode_load`, `rl_rtcode_store` and `rl_rtcode_intrinsic`
//! from the same frontend (`relift_rtcode::glue`).

/// The compiled tier on hosts with an executable-mapping implementation.
#[cfg(all(target_arch = "x86_64", windows))]
pub mod jit;

#[cfg(all(target_arch = "x86_64", windows))]
mod profile;

use std::collections::HashMap;
use std::ffi::{CString, c_char, c_void};
use std::sync::OnceLock;
use std::sync::atomic::Ordering;

use relift_guest::Frontend;
use relift_ir::interp::{self, Fault, GuestMemory, Intrinsics};
use relift_rtcode::glue::MAX_ARGS;
use relift_rtcode::{Engine, Exit, FrontendDecoder, Host, Kind, Page, Step, Stop};

/// The CPU frontend the program was lifted with.
#[cfg(feature = "arm64")]
type Cpu = relift_cpu_arm64::frontend::Arm64;
/// The CPU frontend the program was lifted with.
#[cfg(feature = "x86")]
type Cpu = relift_cpu_x86::X86;
#[cfg(feature = "x64-win")]
type Cpu = relift_cpu_x86::X64;

/// The longest instruction of the CPU in bytes.
#[cfg(feature = "arm64")]
const MAX_LEN: usize = 4;
/// The longest instruction of the CPU in bytes.
#[cfg(any(feature = "x86", feature = "x64-win"))]
const MAX_LEN: usize = 15;

/// The CPU the program was lifted for: a Cortex-A57 with 39 address bits,
/// the Linux guest's (`relift_linux::cpu`) and the Switch's.
#[cfg(feature = "arm64")]
fn frontend() -> Cpu {
    use relift_cpu_arm64::cpu::{Cpu as A64, Va};
    use relift_cpu_arm64::decode::Features;
    relift_cpu_arm64::frontend::Arm64 {
        cpu: A64::new(Features::CORTEX_A57, Va::BITS39),
    }
}

/// The CPU the program was lifted for: IA-32.
#[cfg(feature = "x86")]
fn frontend() -> Cpu {
    relift_cpu_x86::X86
}

#[cfg(feature = "x64-win")]
fn frontend() -> Cpu {
    relift_cpu_x86::X64::WIN64
}

/// `RL_OK` of `abi_core.h`: the host entry went on normally.
const RL_OK: i32 = 0;

unsafe extern "C" {
    fn rl_rtcode_load(c: *mut c_void, r: *mut u128);
    fn rl_rtcode_store(c: *mut c_void, r: *const u128);
    fn rl_rtcode_intrinsic(
        c: *mut c_void,
        mem: *mut u8,
        id: u32,
        a: *const u128,
        out: *mut u128,
    ) -> i32;
    fn rl_rtcode_mem_read(addr: u64, buf: *mut u8, n: usize, at: *mut u64) -> i32;
    fn rl_rtcode_mem_write(addr: u64, buf: *const u8, n: usize, at: *mut u64) -> i32;
    fn rl_rtcode_page(addr: u64, generation: *mut u32) -> u32;
    fn rl_rtcode_page_size() -> u64;
    fn rl_cw_watch(addr: u64) -> i32;
    fn rl_rtcode_leaves(c: *mut c_void, pc: u64) -> i32;
    fn rl_rtcode_trap(c: *mut c_void, mem: *mut u8, code: u32, pc: u64, next: u64) -> i32;
    fn rl_rtcode_slow(c: *mut c_void, mem: *mut u8, code: u32, pc: u64, insn: u64) -> i32;
    fn rl_rtcode_due(c: *mut c_void) -> i32;
    fn rl_rtcode_direct() -> i32;
    fn rl_rtcode_call(c: *mut c_void, mem: *mut u8, target: u64, back: *mut u64) -> i32;
    fn rl_rtcode_poll(c: *mut c_void, mem: *mut u8, pc: u64) -> i32;
    fn rl_rtcode_stop(
        c: *mut c_void,
        pc: u64,
        kind: u32,
        insn: u64,
        addr: u64,
        write: i32,
        msg: *const c_char,
    );
}

/// `RL_RTCODE_PRISTINE` of `core.h`.
const PRISTINE: u32 = 4;
/// `RL_RTCODE_CHECKED` of `core.h`.
const CHECKED: u32 = 8;

#[cfg(all(windows, target_arch = "x86_64"))]
fn attach_host_compiler(engine: Engine) -> Engine {
    match jit::Jit::new() {
        Some(jit) => {
            #[cfg(not(test))]
            let jit = if profile::enabled() {
                let mut jit = jit;
                jit.enable_profile();
                jit
            } else {
                jit
            };
            engine.with_compiler(Box::new(jit))
        }
        None => engine,
    }
}

#[cfg(not(all(windows, target_arch = "x86_64")))]
fn attach_host_compiler(engine: Engine) -> Engine {
    engine
}

static ENGINE: OnceLock<Engine> = OnceLock::new();

#[cfg(windows)]
#[unsafe(no_mangle)]
pub extern "C" fn rl_rtcode_profile_dump() {
    #[cfg(target_arch = "x86_64")]
    if let Some(engine) = ENGINE.get() {
        profile::dump(engine);
    }
}

fn engine() -> &'static Engine {
    ENGINE.get_or_init(|| {
        let engine = Engine::new(Box::new(FrontendDecoder {
            frontend: frontend(),
            max_len: MAX_LEN,
        }));
        #[cfg(all(windows, target_arch = "x86_64"))]
        let engine = if profile::enabled() {
            engine.with_profile()
        } else {
            engine
        };
        attach_host_compiler(engine)
    })
}

/// Guest instructions retired as compiled host code, excluding faulting instructions.
#[unsafe(no_mangle)]
pub extern "C" fn rl_rtcode_compiled_insns() -> u64 {
    engine().stats.native_insns.load(Ordering::Relaxed)
}

/// Each listed intrinsic's id (its index, as the generated C numbers it)
/// and argument count.
fn intrinsic_ids() -> &'static HashMap<&'static str, (u32, usize)> {
    static IDS: OnceLock<HashMap<&'static str, (u32, usize)>> = OnceLock::new();
    IDS.get_or_init(|| {
        frontend()
            .intrinsic_list()
            .iter()
            .enumerate()
            .map(|(i, s)| (s.name, (i as u32, s.args)))
            .collect()
    })
}

/// The runtime as the engine's host, for one run on one context.
struct CHost {
    c: *mut c_void,
    mem: *mut u8,
}

impl GuestMemory for CHost {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let mut at = 0;
        // SAFETY: buf is valid for buf.len() bytes; the C side catches guest faults.
        let rc = unsafe { rl_rtcode_mem_read(addr, buf.as_mut_ptr(), buf.len(), &mut at) };
        if rc == 0 {
            Ok(())
        } else {
            Err(Fault {
                addr: at,
                size: buf.len() as u32,
                write: false,
            })
        }
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut at = 0;
        // SAFETY: data is valid for data.len() bytes; the C side catches guest faults.
        let rc = unsafe { rl_rtcode_mem_write(addr, data.as_ptr(), data.len(), &mut at) };
        if rc == 0 {
            Ok(())
        } else {
            Err(Fault {
                addr: at,
                size: data.len() as u32,
                write: true,
            })
        }
    }
}

/// The intrinsics, through the C the frontend gives lifted code.
struct CIntrinsics {
    c: *mut c_void,
    mem: *mut u8,
}

impl Intrinsics for CIntrinsics {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, interp::Error> {
        let Some(&(id, n)) = intrinsic_ids().get(name) else {
            return Err(interp::Error::UnknownIntrinsic(name));
        };
        if n != args.len() || n > MAX_ARGS {
            return Err(interp::Error::UnknownIntrinsic(name));
        }
        let mut a = [0u128; MAX_ARGS];
        for (d, s) in a.iter_mut().zip(args) {
            *d = *s;
        }
        let mut out = 0u128;
        // SAFETY: a holds MAX_ARGS arguments, out one result; c and mem are the running thread's.
        let rc = unsafe { rl_rtcode_intrinsic(self.c, self.mem, id, a.as_ptr(), &mut out) };
        if rc == 0 {
            Ok(out)
        } else {
            Err(interp::Error::UnknownIntrinsic(name))
        }
    }
}

struct Run {
    mem: CHost,
    intr: CIntrinsics,
}

impl Host for Run {
    #[cfg(all(windows, target_arch = "x86_64"))]
    fn compiles(&mut self) -> bool {
        // Only the Windows identity-mapped runtime opts in. Other guests
        // keep their established interpreter path even on a Windows host.
        self.mem.mem.is_null()
    }

    fn page_size(&self) -> u64 {
        // SAFETY: no arguments.
        unsafe { rl_rtcode_page_size() }
    }

    fn page(&mut self, addr: u64) -> Page {
        let mut generation = 0;
        // SAFETY: generation is a valid out pointer.
        let f = unsafe { rl_rtcode_page(addr, &mut generation) };
        Page {
            kind: match f & 3 {
                1 => Kind::File,
                2 => Kind::Run,
                _ => Kind::None,
            },
            pristine: f & PRISTINE != 0,
            generation,
            checked: f & CHECKED != 0,
        }
    }

    fn watch(&mut self, addr: u64) {
        // SAFETY: no pointers.
        unsafe { rl_cw_watch(addr) };
    }

    fn leaves_at(&mut self, addr: u64) -> bool {
        // SAFETY: c is the running thread's context.
        unsafe { rl_rtcode_leaves(self.mem.c, addr) != 0 }
    }

    fn load(&mut self, regs: &mut [u128]) {
        // SAFETY: regs holds every slot of the register file the glue was generated for.
        unsafe { rl_rtcode_load(self.mem.c, regs.as_mut_ptr()) }
    }

    fn store(&mut self, regs: &[u128]) {
        // SAFETY: as load.
        unsafe { rl_rtcode_store(self.mem.c, regs.as_ptr()) }
    }

    fn fetch(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        self.mem.read(addr, buf)
    }

    fn parts(&mut self) -> (&mut dyn GuestMemory, &mut dyn Intrinsics) {
        (&mut self.mem, &mut self.intr)
    }

    fn trap(&mut self, code: u32, pc: u64, next: u64) -> Step {
        // SAFETY: c and mem are the running thread's; the context is stored.
        let rc = unsafe { rl_rtcode_trap(self.mem.c, self.mem.mem, code, pc, next) };
        if rc == RL_OK {
            Step::Continue
        } else {
            Step::Leave
        }
    }

    fn slow(&mut self, code: u32, pc: u64, insn: u64) -> Step {
        // SAFETY: as trap.
        let rc = unsafe { rl_rtcode_slow(self.mem.c, self.mem.mem, code, pc, insn) };
        if rc == RL_OK {
            Step::Continue
        } else {
            Step::Leave
        }
    }

    fn stop(&mut self, pc: u64, why: &Stop) {
        let (kind, insn, addr, write, msg) = match why {
            Stop::Undefined { insn, message } => (0, *insn, 0, 0, message.clone()),
            Stop::Fault(f) => (1, 0, f.addr, i32::from(f.write), String::new()),
            Stop::Unsupported(n) => (2, 0, 0, 0, format!("intrinsic {n} has no C")),
            Stop::Invalid(m) => (2, 0, 0, 0, m.clone()),
        };
        let msg = CString::new(msg.replace('\0', " ")).unwrap_or_default();
        // SAFETY: msg is a valid C string for the call.
        unsafe { rl_rtcode_stop(self.mem.c, pc, kind, insn, addr, write, msg.as_ptr()) }
    }

    fn direct(&self) -> bool {
        // SAFETY: no arguments.
        unsafe { rl_rtcode_direct() != 0 }
    }

    fn call(&mut self, target: u64) -> Option<u64> {
        let mut back = 0;
        // SAFETY: as trap; back is a valid out pointer.
        let rc = unsafe { rl_rtcode_call(self.mem.c, self.mem.mem, target, &mut back) };
        (rc == RL_OK).then_some(back)
    }

    fn due(&mut self) -> bool {
        // SAFETY: c is the running thread's context.
        unsafe { rl_rtcode_due(self.mem.c) != 0 }
    }

    fn poll(&mut self, pc: u64) -> Step {
        // SAFETY: as trap.
        let rc = unsafe { rl_rtcode_poll(self.mem.c, self.mem.mem, pc) };
        if rc == RL_OK {
            Step::Continue
        } else {
            Step::Leave
        }
    }
}

/// Runs the code written at run time at `pc` on context `c` until execution
/// leaves it: 0 with `*at` where it goes on, or 1 with a pending record set.
///
/// # Safety
///
/// `c` is the calling thread's context, `mem` the guest memory base and
/// `at` a valid out pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rl_rtcode_run(c: *mut c_void, mem: *mut u8, pc: u64, at: *mut u64) -> u32 {
    let mut host = Run {
        mem: CHost { c, mem },
        intr: CIntrinsics { c, mem },
    };
    match engine().run(&mut host, pc) {
        Exit::At(to) => {
            // SAFETY: the caller gives a valid out pointer.
            unsafe { *at = to };
            0
        }
        Exit::Pending => 1,
    }
}

/// The engine's counters: traces decoded, instructions run, runs and stale
/// traces, into `out[0..4]`.
///
/// # Safety
///
/// `out` holds four words.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rl_rtcode_counts(out: *mut u64) {
    let s = &engine().stats;
    let v = [
        s.traces.load(Ordering::Relaxed),
        s.insns.load(Ordering::Relaxed),
        s.entries.load(Ordering::Relaxed),
        s.stale.load(Ordering::Relaxed),
    ];
    for (i, x) in v.iter().enumerate() {
        // SAFETY: the caller gives four words.
        unsafe { *out.add(i) = *x };
    }
}
