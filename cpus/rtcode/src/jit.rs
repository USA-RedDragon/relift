//! W^X placement and execution of validated traces. Guest loads and stores
//! use the same checked memory API as the interpreter, including fault and
//! code invalidation semantics.

use relift_ir::interp::{Fault, GuestMemory, Intrinsics};
use relift_ir::{Block, Op};
use relift_rtcode::{Compiler, Host, Native, NativeExit};
use relift_rtjit::lower::{Env, Stop};
use relift_rtjit::slow::{Slow, eval};
use relift_rtjit::{Backend, Error};

#[cfg(all(test, feature = "x86"))]
#[path = "../tests/differential/mod.rs"]
mod differential;

struct Run<'a> {
    slow: Slow<'a>,
    mem: &'a mut dyn GuestMemory,
    fault: Option<Fault>,
}

fn mem_step(
    block: &Block,
    op: usize,
    args: &[u128],
    mem: &mut dyn GuestMemory,
) -> Result<Option<u128>, Fault> {
    let inst = &block.insts[op];
    // compile_checked rejects big-endian accesses and the verifier bounds widths.
    let addr = |v: u128| (v & block.addr_width.mask()) as u64;
    match inst.op {
        Op::Load { .. } => {
            let len = inst.width.expect("load width").bits() as usize / 8;
            let mut bytes = [0; 16];
            mem.read(addr(args[0]), &mut bytes[..len])?;
            Ok(Some(u128::from_le_bytes(bytes)))
        }
        Op::Store { value, .. } => {
            let len = block.width_of(value).expect("store width").bits() as usize / 8;
            mem.write(addr(args[0]), &args[1].to_le_bytes()[..len])?;
            Ok(Some(0))
        }
        _ => Ok(None),
    }
}

unsafe extern "C" fn helper(
    env: *mut Env,
    insn: u32,
    op: u32,
    args: *const u128,
    out: *mut u128,
) -> u32 {
    // SAFETY: every call comes from validated generated code and env, its
    // data, the arguments and result are live until the helper returns.
    let run = unsafe { &mut *((*env).data.cast::<Run<'_>>()) };
    let Some(block) = run.slow.blocks.get(insn as usize) else {
        return 1;
    };
    let n = block
        .insts
        .get(op as usize)
        .map_or(0, |i| i.op.operands().len());
    let args = unsafe { std::slice::from_raw_parts(args, n) };
    let value = match mem_step(block, op as usize, args, run.mem) {
        Ok(Some(value)) => Some(value),
        Ok(None) => eval(block, op as usize, args, run.slow.intr),
        Err(fault) => {
            run.fault = Some(fault);
            None
        }
    };
    let Some(value) = value else {
        // The compiler loads the return slot before branching on status.
        unsafe { *out = 0 };
        return 1;
    };
    unsafe { *out = value };
    0
}

/// The checked-memory Cranelift tier for this host.
pub struct Jit {
    backend: Backend,
    mappings: std::sync::Arc<MappingPool>,
    report_verify: bool,
    #[cfg(all(windows, not(test)))]
    comparison: Option<Backend>,
}

const VERIFY_BY_DEFAULT: bool = cfg!(debug_assertions);

impl Jit {
    /// Creates a backend when code generation is available.
    pub fn new() -> Option<Self> {
        let report_verify = std::env::var_os("RELIFT_JIT_VERIFY").is_some_and(|v| v == "1");
        Some(Self {
            backend: Backend::quick(VERIFY_BY_DEFAULT || report_verify).ok()?,
            mappings: std::sync::Arc::new(MappingPool::default()),
            report_verify,
            #[cfg(all(windows, not(test)))]
            comparison: None,
        })
    }

    #[cfg(all(windows, not(test)))]
    pub(crate) fn enable_profile(&mut self) {
        self.comparison = Backend::host_with(self.backend.verifies()).ok();
        crate::profile::enable();
    }

    fn place(&self, blocks: &[Block]) -> Result<Mapping, Error> {
        #[cfg(all(windows, not(test)))]
        if let Some(speed) = &self.comparison {
            return crate::profile::measure(&self.backend, speed, blocks, |bytes| {
                Mapping::place(bytes, &self.mappings)
            });
        }
        let compiled = relift_rtjit::lower::compile_checked(&self.backend, blocks)?;
        Mapping::place(&compiled.code, &self.mappings)
    }

    /// Validates, compiles and places a checked trace.
    ///
    /// # Errors
    /// A block is invalid, requires unsupported semantics, or cannot be
    /// compiled or placed on this host.
    pub fn jit(&self, blocks: &[Block]) -> Result<Jitted, Error> {
        for block in blocks {
            block
                .verify()
                .map_err(|e| Error::Unsupported(e.to_string()))?;
        }
        let blocks = relift_rtjit::lower::prepare(blocks);
        let code = self.place(&blocks)?;
        if self.report_verify && self.backend.verifies() {
            static REPORTED: std::sync::Once = std::sync::Once::new();
            REPORTED.call_once(|| {
                use std::io::Write;
                let _ = writeln!(std::io::stderr(), "relift: rtcode: compiler verifier on");
            });
        }
        Ok(Jitted { code, blocks })
    }
}

impl Compiler for Jit {
    fn compile(&self, blocks: &[Block]) -> Option<Box<dyn Native>> {
        self.jit(blocks)
            .ok()
            .map(|j| Box::new(j) as Box<dyn Native>)
    }
}

/// Verified trace with an owned executable mapping.
pub struct Jitted {
    code: Mapping,
    blocks: Vec<Block>,
}

impl Jitted {
    /// Runs the trace on a register file and the checked guest interface.
    ///
    /// # Panics
    /// `regs` must be large enough for every instruction in the trace.
    pub fn run_with(
        &self,
        regs: &mut [u128],
        mem: &mut dyn GuestMemory,
        intr: &mut dyn Intrinsics,
        epoch: u64,
    ) -> NativeExit {
        assert!(self.blocks.iter().all(|b| b.regs.len() <= regs.len()));
        let mut context = Run {
            slow: Slow {
                blocks: &self.blocks,
                intr,
            },
            mem,
            fault: None,
        };
        let mut env = Env {
            regs: regs.as_mut_ptr(),
            mem: 0,
            epoch: &epoch,
            epoch0: epoch,
            next: 0,
            code: 0,
            pad: 0,
            call: (helper as *const ()).cast(),
            data: (&raw mut context).cast(),
        };
        // SAFETY: the owned mapping contains the generated function with
        // this ABI. Its blocks verify and cannot touch guest addresses.
        // Both the register slice and the helper context remain live.
        let run: extern "C" fn(*mut Env) -> u64 = unsafe { std::mem::transmute(self.code.addr()) };
        match Stop::from_raw(run(&mut env)) {
            Stop::End(i) => NativeExit::End(i as usize, env.next),
            Stop::Check(i) => NativeExit::Check(i as usize, env.next),
            Stop::Guard(i) => NativeExit::Guard(i as usize, env.code),
            Stop::Error(i) => match context.fault {
                Some(f) => NativeExit::Fault(i as usize, f),
                None => NativeExit::Error(i as usize),
            },
        }
    }
}

impl Native for Jitted {
    fn run(&self, regs: &mut [u128], host: &mut dyn Host, epoch: u64) -> NativeExit {
        let (mem, intr) = host.parts();
        self.run_with(regs, mem, intr, epoch)
    }
}

// Cache only fixed-size slots and only while this compiler is live. All
// idle slots are non-executable; live traces own their leases exclusively.
// Supported x86-64 hosts round small mappings up to at least one 4 KiB page.
const CACHE_BYTES: usize = 4096;
/// Retain at most four small mappings (16 KiB of requested backing) per
/// compiler so a burst of trace replacements does not grow the idle cache.
const CACHE_SLOTS: usize = 4;

#[derive(Default)]
struct MappingPool {
    idle: std::sync::Mutex<Vec<Slot>>,
    #[cfg(test)]
    allocations: std::sync::atomic::AtomicUsize,
}

#[cfg(test)]
fn record_allocation(pool: &MappingPool) {
    pool.allocations
        .fetch_add(1, std::sync::atomic::Ordering::Relaxed);
}

#[cfg(not(test))]
fn record_allocation(_: &MappingPool) {}

struct Slot {
    addr: usize,
    size: usize,
}

impl Drop for Slot {
    fn drop(&mut self) {
        os::free(self.addr, self.size);
    }
}

struct Mapping {
    slot: Option<Slot>,
    pool: std::sync::Weak<MappingPool>,
}

impl Mapping {
    fn addr(&self) -> usize {
        self.slot.as_ref().expect("live mapping").addr
    }

    fn place(code: &[u8], pool: &std::sync::Arc<MappingPool>) -> Result<Self, Error> {
        let size = code.len().max(CACHE_BYTES);
        let cached = if size == CACHE_BYTES {
            pool.idle.lock().expect("mapping pool").pop()
        } else {
            None
        };
        let slot = match cached {
            Some(slot) => slot,
            None => {
                let addr =
                    os::rw(size).ok_or_else(|| Error::Host("cannot map code memory".into()))?;
                record_allocation(pool);
                Slot { addr, size }
            }
        };
        // SAFETY: the new or recycled slot is writable, non-executable, and
        // exclusively owned until it is published through this Mapping.
        unsafe { std::ptr::copy_nonoverlapping(code.as_ptr(), slot.addr as *mut u8, code.len()) };
        if !os::rx(slot.addr, slot.size) {
            return Err(Error::Host("cannot protect code as executable".into()));
        }
        Ok(Self {
            slot: Some(slot),
            pool: std::sync::Arc::downgrade(pool),
        })
    }
}

impl Drop for Mapping {
    fn drop(&mut self) {
        let slot = self.slot.take().expect("live mapping");
        let Some(pool) = self.pool.upgrade() else {
            return;
        };
        if slot.size != CACHE_BYTES {
            return;
        }
        let mut idle = pool.idle.lock().expect("mapping pool");
        if idle.len() < CACHE_SLOTS && os::make_rw(slot.addr, slot.size) {
            idle.push(slot);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn released_executable_slots_are_reused_and_bounded_by_the_owner() {
        let pool = std::sync::Arc::new(MappingPool::default());
        let be = Backend::host().unwrap();
        let cold = be.compile(be.constant(41)).unwrap();
        let warm = be.compile(be.constant(42)).unwrap();
        let run = |m: &Mapping| {
            // SAFETY: the test places only backend constant functions in these mappings.
            let f: extern "C" fn(*mut Env, *mut u8) -> u64 =
                unsafe { std::mem::transmute(m.addr()) };
            f(std::ptr::null_mut(), std::ptr::null_mut())
        };
        let first = Mapping::place(&cold, &pool).unwrap();
        let address = first.addr();
        assert_eq!(run(&first), 41);
        drop(first);
        let second = Mapping::place(&warm, &pool).unwrap();
        assert_eq!(second.addr(), address);
        assert_eq!(run(&second), 42);
        assert_eq!(
            pool.allocations.load(std::sync::atomic::Ordering::Relaxed),
            1
        );

        let extra: Vec<_> = (0..CACHE_SLOTS + 1)
            .map(|_| Mapping::place(&cold, &pool).unwrap())
            .collect();
        drop(extra);
        assert_eq!(pool.idle.lock().unwrap().len(), CACHE_SLOTS);
        let owner = std::sync::Arc::downgrade(&pool);
        drop(pool);
        assert!(owner.upgrade().is_none());
        assert_eq!(run(&second), 42, "live mappings remain executable");
    }
}

#[cfg(windows)]
mod os {
    use core::ffi::c_void;
    const RESERVE_COMMIT: u32 = 0x3000;
    const RELEASE: u32 = 0x8000;
    const READWRITE: u32 = 0x04;
    const EXECUTE_READ: u32 = 0x20;

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn VirtualAlloc(at: *mut c_void, size: usize, ty: u32, protect: u32) -> *mut c_void;
        fn VirtualProtect(at: *mut c_void, size: usize, new: u32, old: *mut u32) -> i32;
        fn VirtualFree(at: *mut c_void, size: usize, ty: u32) -> i32;
        fn GetCurrentProcess() -> *mut c_void;
        fn FlushInstructionCache(proc: *mut c_void, addr: *const c_void, size: usize) -> i32;
    }

    pub(super) fn rw(size: usize) -> Option<usize> {
        // SAFETY: null asks for a new independent mapping.
        let at = unsafe { VirtualAlloc(std::ptr::null_mut(), size, RESERVE_COMMIT, READWRITE) };
        (!at.is_null()).then_some(at as usize)
    }

    pub(super) fn make_rw(at: usize, size: usize) -> bool {
        let mut old = 0;
        // SAFETY: the previous lease is dead; only the recycler owns the slot.
        unsafe { VirtualProtect(at as *mut c_void, size, READWRITE, &mut old) != 0 }
    }

    pub(super) fn rx(at: usize, size: usize) -> bool {
        let mut old = 0;
        // SAFETY: the caller owns this mapping; its code has not run yet.
        unsafe {
            VirtualProtect(at as *mut c_void, size, EXECUTE_READ, &mut old) != 0
                && FlushInstructionCache(GetCurrentProcess(), at as *const c_void, size) != 0
        }
    }

    pub(super) fn free(at: usize, _size: usize) {
        // SAFETY: the last reference to the original allocation is gone.
        unsafe { VirtualFree(at as *mut c_void, 0, RELEASE) };
    }
}

#[cfg(unix)]
mod os {
    use core::ffi::c_void;
    const READ_WRITE: i32 = 3;
    const READ_EXECUTE: i32 = 5;
    const PRIVATE: i32 = 2;
    #[cfg(any(target_os = "linux", target_os = "android"))]
    const ANON: i32 = 0x20;
    #[cfg(not(any(target_os = "linux", target_os = "android")))]
    const ANON: i32 = 0x1000;

    unsafe extern "C" {
        fn mmap(
            at: *mut c_void,
            len: usize,
            prot: i32,
            flags: i32,
            fd: i32,
            off: i64,
        ) -> *mut c_void;
        fn mprotect(at: *mut c_void, len: usize, prot: i32) -> i32;
        fn munmap(at: *mut c_void, len: usize) -> i32;
    }

    pub(super) fn rw(size: usize) -> Option<usize> {
        // SAFETY: an independent, non-fixed anonymous mapping.
        let at = unsafe {
            mmap(
                std::ptr::null_mut(),
                size,
                READ_WRITE,
                ANON | PRIVATE,
                -1,
                0,
            )
        };
        (at as isize != -1).then_some(at as usize)
    }

    pub(super) fn make_rw(at: usize, size: usize) -> bool {
        // SAFETY: the previous lease is dead; only the recycler owns the slot.
        unsafe { mprotect(at as *mut c_void, size, READ_WRITE) == 0 }
    }

    pub(super) fn rx(at: usize, size: usize) -> bool {
        // SAFETY: the caller owns this mapping and its code has not run.
        // On x86-64 the instruction cache is coherent with these stores.
        unsafe { mprotect(at as *mut c_void, size, READ_EXECUTE) == 0 }
    }

    pub(super) fn free(at: usize, size: usize) {
        // SAFETY: the last reference to this original mapping is gone.
        unsafe { munmap(at as *mut c_void, size) };
    }
}
