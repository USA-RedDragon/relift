use super::*;
use relift_ir::{BinOp, Builder, CmpOp, Endian, Exit as IrExit, Order, Reg, RegDecl, Width};

static DECLS: [RegDecl; 4] = [
    RegDecl {
        name: "r0",
        width: Width::W32,
    },
    RegDecl {
        name: "r1",
        width: Width::W32,
    },
    RegDecl {
        name: "r2",
        width: Width::W32,
    },
    RegDecl {
        name: "r3",
        width: Width::W32,
    },
];

fn regs() -> RegFile {
    RegFile::new("toyrt", &DECLS)
}

/// A toy CPU of 4-byte instructions `op a b c`:
/// 1 `ra = b | c << 8`, 2 `ra = rb + rc`, 3 `[rb] = ra` (32-bit),
/// 4 `jump ra`, 5 trap `a`, 6 `bnz ra, pc + 4 * b`, 7 guard `ra != 0` code 9,
/// 8 `ra = [rb]`, 9 call `ra` (return address in r3), 10 return to r3.
struct Toy;

impl Decoder for Toy {
    fn regs(&self) -> RegFile {
        regs()
    }

    fn max_len(&self) -> usize {
        4
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let Some(&[op, a, b, c]) = bytes.get(..4) else {
            return Err(LiftFailure {
                insn: 0,
                message: "short".into(),
            });
        };
        let r = |x: u8| Reg(u16::from(x & 3));
        let mut k = Builder::new(regs(), Width::W32, pc);
        let next = pc + 4;
        Ok(match op {
            1 => {
                let v = k.konst(Width::W32, u128::from(b) | u128::from(c) << 8);
                k.set(r(a), v);
                k.jump(4, next)
            }
            2 => {
                let x = k.get(r(b));
                let y = k.get(r(c));
                let v = k.bin(BinOp::Add, x, y);
                k.set(r(a), v);
                k.jump(4, next)
            }
            3 => {
                let at = k.get(r(b));
                let v = k.get(r(a));
                k.store(at, v, Endian::Little, Order::Plain);
                k.jump(4, next)
            }
            8 => {
                let at = k.get(r(b));
                let v = k.load(at, Width::W32, Endian::Little, Order::Plain);
                k.set(r(a), v);
                k.jump(4, next)
            }
            4 => {
                let t = k.get(r(a));
                k.finish(
                    4,
                    IrExit {
                        next: Next::Dynamic(t),
                        flow: Flow::Jump,
                    },
                )
            }
            5 => k.finish(
                4,
                IrExit {
                    next: Next::Const(next),
                    flow: Flow::Trap(u32::from(a)),
                },
            ),
            6 => {
                let x = k.get(r(a));
                let z = k.konst(Width::W32, 0);
                let cond = k.cmp(CmpOp::Ne, x, z);
                k.finish(
                    4,
                    IrExit {
                        next: Next::Select {
                            cond,
                            taken: pc.wrapping_add((i64::from(b as i8) * 4) as u64),
                            not_taken: next,
                        },
                        flow: Flow::Jump,
                    },
                )
            }
            9 => {
                let t = k.get(r(a));
                let back = k.konst(Width::W32, u128::from(next));
                k.set(Reg(3), back);
                k.finish(
                    4,
                    IrExit {
                        next: Next::Dynamic(t),
                        flow: Flow::Call { ret: next },
                    },
                )
            }
            10 => {
                let t = k.get(Reg(3));
                k.finish(
                    4,
                    IrExit {
                        next: Next::Dynamic(t),
                        flow: Flow::Return,
                    },
                )
            }
            11 => k.jump(4, next.wrapping_add(u64::from(b) * 4)),
            7 => {
                let x = k.get(r(a));
                let z = k.konst(Width::W32, 0);
                let cond = k.cmp(CmpOp::Ne, x, z);
                k.guard(cond, 9);
                k.jump(4, next)
            }
            _ => {
                return Err(LiftFailure {
                    insn: u64::from(u32::from_le_bytes([op, a, b, c])),
                    message: "unknown".into(),
                });
            }
        })
    }
}

const PAGE: u64 = 0x100;

/// A fake runtime: 16 pages of memory, page 0 lifted (FILE), the rest
/// RUN, a code watch that bumps the generation of a page written while
/// watched, and a log of host entries.
struct Fake {
    mem: Vec<u8>,
    regs: [u128; 4],
    gens: [u32; 16],
    kinds: [Kind; 16],
    watched: [bool; 16],
    checked: [bool; 16],
    lifted_at: Vec<u64>,
    log: Vec<String>,
    polls: u32,
    direct: bool,
    slow_repairs: bool,
}

impl GuestMemory for Fake {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let a = addr as usize;
        if a + buf.len() > self.mem.len() {
            return Err(Fault {
                addr,
                size: buf.len() as u32,
                write: false,
            });
        }
        buf.copy_from_slice(&self.mem[a..a + buf.len()]);
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let a = addr as usize;
        if a + data.len() > self.mem.len() {
            return Err(Fault {
                addr,
                size: data.len() as u32,
                write: true,
            });
        }
        self.host_write(addr, data);
        Ok(())
    }
}

struct NoIntr;

impl Intrinsics for NoIntr {
    fn call(&mut self, name: &'static str, _: &[u128]) -> Result<u128, interp::Error> {
        Err(interp::Error::UnknownIntrinsic(name))
    }
}

impl Fake {
    fn new() -> Fake {
        let mut kinds = [Kind::Run; 16];
        kinds[0] = Kind::File;
        Fake {
            mem: vec![0; 16 * PAGE as usize],
            regs: [0; 4],
            gens: [0; 16],
            kinds,
            watched: [false; 16],
            checked: [false; 16],
            lifted_at: vec![0x10],
            log: Vec::new(),
            polls: 0,
            direct: false,
            slow_repairs: false,
        }
    }

    fn put(&mut self, at: u64, insns: &[[u8; 4]]) {
        for (i, w) in insns.iter().enumerate() {
            let a = at as usize + 4 * i;
            self.mem[a..a + 4].copy_from_slice(w);
        }
    }

    /// A write the host makes (a system call's output), which the code
    /// watch sees.
    fn host_write(&mut self, at: u64, bytes: &[u8]) {
        let p = (at / PAGE) as usize;
        if self.watched[p] {
            self.watched[p] = false;
            self.gens[p] += 1;
        }
        self.mem[at as usize..at as usize + bytes.len()].copy_from_slice(bytes);
    }
}

/// The host side of the fake, with the memory borrowed per call.
struct H<'a>(&'a mut Fake, NoIntr);

impl Host for H<'_> {
    fn page_size(&self) -> u64 {
        PAGE
    }

    fn page(&mut self, addr: u64) -> Page {
        let p = (addr / PAGE) as usize;
        if p >= 16 {
            return Page {
                kind: Kind::None,
                pristine: false,
                generation: 0,
                checked: false,
            };
        }
        Page {
            kind: self.0.kinds[p],
            pristine: self.0.kinds[p] == Kind::File && self.0.gens[p] == 0,
            generation: self.0.gens[p],
            checked: self.0.checked[p],
        }
    }

    fn watch(&mut self, addr: u64) {
        let p = (addr / PAGE) as usize;
        if !self.0.checked[p] {
            self.0.watched[p] = true;
        }
    }

    fn leaves_at(&mut self, addr: u64) -> bool {
        addr == 0xFFFF_FFF0 || self.0.lifted_at.contains(&addr) && self.page(addr).pristine
    }

    fn load(&mut self, regs: &mut [u128]) {
        regs.copy_from_slice(&self.0.regs);
    }

    fn store(&mut self, regs: &[u128]) {
        self.0.regs.copy_from_slice(regs);
    }

    fn fetch(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let a = addr as usize;
        if a + buf.len() > self.0.mem.len() {
            return Err(Fault {
                addr,
                size: buf.len() as u32,
                write: false,
            });
        }
        buf.copy_from_slice(&self.0.mem[a..a + buf.len()]);
        Ok(())
    }

    fn parts(&mut self) -> (&mut dyn GuestMemory, &mut dyn Intrinsics) {
        (&mut *self.0, &mut self.1)
    }

    fn trap(&mut self, code: u32, pc: u64, next: u64) -> Step {
        self.0
            .log
            .push(format!("trap {code} at {pc:#x} -> {next:#x}"));
        if code == 0 {
            Step::Leave
        } else {
            if code == 2 {
                let w = [1u8, 1, 42, 0];
                self.0.host_write(0x204, &w);
            }
            Step::Continue
        }
    }

    fn slow(&mut self, code: u32, pc: u64, _insn: u64) -> Step {
        self.0.log.push(format!("slow {code} at {pc:#x}"));
        if self.0.slow_repairs {
            self.0.put(pc + 4, &[[1, 2, 9, 0]]);
        }
        Step::Continue
    }

    fn stop(&mut self, pc: u64, why: &Stop) {
        self.0.log.push(format!("stop at {pc:#x}: {why:?}"));
    }

    fn compiles(&mut self) -> bool {
        true
    }

    fn direct(&self) -> bool {
        self.0.direct
    }

    fn call(&mut self, target: u64) -> Option<u64> {
        self.0.log.push(format!("call {target:#x}"));
        self.0.regs[0] += 1000;
        Some(self.0.regs[3] as u64)
    }

    fn due(&mut self) -> bool {
        self.0.polls > 0
    }

    fn poll(&mut self, pc: u64) -> Step {
        self.0.polls -= 1;
        self.0.log.push(format!("poll at {pc:#x}"));
        Step::Continue
    }
}

fn engine() -> Engine {
    Engine::new(Box::new(Toy))
}

fn run(e: &Engine, f: &mut Fake, pc: u64) -> Exit {
    e.run(&mut H(f, NoIntr), pc)
}

#[test]
fn straight_code_runs_and_leaves_at_lifted_code() {
    let mut f = Fake::new();
    f.put(
        0x200,
        &[
            [1, 0, 5, 0],
            [1, 1, 7, 0],
            [2, 2, 0, 1],
            [1, 3, 0x10, 0],
            [4, 3, 0, 0],
        ],
    );
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::At(0x10));
    assert_eq!(f.regs[2], 12);
    assert_eq!(e.stats.traces.load(Ordering::Relaxed), 1);
    assert_eq!(e.stats.insns.load(Ordering::Relaxed), 5);
    assert!(f.watched[2]);
}

#[test]
fn a_loop_reuses_its_traces() {
    let mut f = Fake::new();
    f.mem[0x400..0x404].copy_from_slice(&u32::MAX.to_le_bytes());
    f.put(
        0x200,
        &[
            [1, 2, 0, 0],
            [1, 3, 0x00, 0x04],
            [8, 1, 3, 0],
            [1, 0, 10, 0],
            [2, 2, 2, 0],
            [5, 1, 0, 0],
            [2, 0, 0, 1],
            [6, 0, 0xfd, 0],
            [5, 0, 0, 0],
        ],
    );
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 0);
    assert_eq!(f.regs[2], 55);
    assert_eq!(f.log.iter().filter(|l| l.starts_with("trap 1")).count(), 10);
    // The loop branch now includes the exit trap on its not-taken path.
    assert_eq!(e.stats.traces.load(Ordering::Relaxed), 3);
}

#[test]
fn a_page_write_reuses_only_traces_whose_bytes_are_unchanged() {
    let mut f = Fake::new();
    f.put(0x200, &[[1, 0, 1, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 1);

    f.host_write(0x2f0, &[7]);
    assert_eq!(f.gens[2], 1, "the same page was invalidated");
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 1);
    assert_eq!(
        e.stats.traces.load(Ordering::Relaxed),
        1,
        "identical bytes reuse the trace"
    );
    assert!(
        f.watched[2],
        "the trace is protected against the next write"
    );

    f.host_write(0x202, &[2]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 2, "changed byte must execute fresh code");
    assert_eq!(e.stats.traces.load(Ordering::Relaxed), 2);
}

#[test]
fn rewritten_code_is_decoded_again() {
    let mut f = Fake::new();
    f.put(0x200, &[[1, 0, 1, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 1);
    f.host_write(0x200, &[1, 0, 2, 0]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 2);
    assert_eq!(e.stats.stale.load(Ordering::Relaxed), 1);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(e.stats.traces.load(Ordering::Relaxed), 2);
}

struct OneJump;

impl Compiler for OneJump {
    fn compile(&self, blocks: &[Block]) -> Option<Box<dyn Native>> {
        assert_eq!(blocks.len(), 1);
        Some(Box::new(OneJump))
    }
}

impl Native for OneJump {
    fn run(&self, _: &mut [u128], _: &mut dyn Host, _: u64) -> NativeExit {
        NativeExit::End(0, 0xFFFF_FFF0)
    }
}

#[test]
fn profile_counts_three_entries_and_one_compile_and_is_opt_in() {
    let mut f = Fake::new();
    f.regs[0] = 0xFFFF_FFF0;
    f.put(0x200, &[[4, 0, 0, 0]]);
    let e = engine().with_compiler(Box::new(OneJump)).with_profile();
    for _ in 0..3 {
        assert_eq!(run(&e, &mut f, 0x200), Exit::At(0xFFFF_FFF0));
    }
    assert_eq!(e.stats.compiled.load(Ordering::Relaxed), 1);
    let profile = e.profile();
    assert_eq!(profile.len(), 1);
    let trace = &profile[0];
    assert_eq!((trace.pc, trace.entries, trace.ran), (0x200, 3, 3));
    assert!(trace.compiled && !trace.replaced);
    assert!(trace.compile_ns.is_some());

    let silent = engine().with_compiler(Box::new(OneJump));
    assert_eq!(run(&silent, &mut f, 0x200), Exit::At(0xFFFF_FFF0));
    assert_eq!(silent.stats.compiled.load(Ordering::Relaxed), 1);
    assert!(silent.profile().is_empty());
}

#[test]
fn a_profile_counts_each_traces_entries_and_replacements() {
    let mut f = Fake::new();
    f.put(0x200, &[[1, 0, 1, 0], [5, 0, 0, 0]]);
    let e = engine().with_profile();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    f.host_write(0x200, &[1, 0, 2, 0]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    let p = e.profile();
    assert_eq!(p.len(), 2);
    assert_eq!(
        (p[0].pc, p[0].insns, p[0].entries, p[0].replaced),
        (0x200, 2, 1, true)
    );
    assert_eq!((p[1].pc, p[1].entries, p[1].replaced), (0x200, 2, false));
    assert!(!p[0].compiled && p[0].compile_ns.is_none());
    assert_eq!(e.try_profile(), Some(p));
    let _held = e.cache.lock().unwrap();
    assert!(e.try_profile().is_none());
}

#[test]
fn a_region_follows_direct_jumps_but_exits_at_the_page_boundary() {
    let mut f = Fake::new();
    f.put(0x200, &[[1, 0, 1, 0], [11, 0, 2, 0]]);
    f.put(0x208, &[[1, 0, 99, 0]]);
    f.put(0x210, &[[1, 1, 2, 0], [11, 0, 58, 0]]);
    f.put(0x300, &[[2, 2, 0, 1], [5, 0, 0, 0]]);
    let e = engine().with_profile();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[..3], [1, 2, 3]);
    assert_eq!(
        e.profile()
            .iter()
            .map(|t| (t.pc, t.insns))
            .collect::<Vec<_>>(),
        [(0x200, 4), (0x300, 2)]
    );
    f.host_write(0x208, &[1, 0, 98, 0]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(e.stats.kept.load(Ordering::Relaxed), 1);
    f.host_write(0x210, &[1, 1, 5, 0]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[..3], [1, 5, 6]);
    assert_eq!(e.profile().len(), 3);
}

#[test]
fn a_store_into_the_running_trace_takes_effect_at_once() {
    let mut f = Fake::new();
    f.regs[2] = u128::from(u32::from_le_bytes([1, 3, 9, 0]));
    let e = engine();
    f.put(
        0x200,
        &[
            [1, 1, 0x08, 0x02],
            [3, 2, 1, 0],
            [0xee, 0, 0, 0],
            [5, 0, 0, 0],
        ],
    );
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(
        f.regs[3], 9,
        "the stored instruction ran, not the old bytes"
    );
    assert!(f.log.iter().any(|l| l.starts_with("trap 0")));
    assert!(!f.log.iter().any(|l| l.starts_with("stop")));
}

#[test]
fn a_system_call_that_writes_code_ends_the_trace() {
    let mut f = Fake::new();
    f.put(0x200, &[[5, 2, 0, 0], [1, 1, 7, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[1], 42, "{:?}", f.log);
}

#[test]
fn guards_take_the_slow_path_and_go_on() {
    let mut f = Fake::new();
    f.put(
        0x200,
        &[[1, 1, 1, 0], [7, 1, 0, 0], [1, 2, 3, 0], [5, 0, 0, 0]],
    );
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.log[0], "slow 9 at 0x204");
    assert_eq!(f.regs[2], 3);
}

#[test]
fn undefined_instructions_and_faults_stop() {
    let mut f = Fake::new();
    f.put(0x200, &[[1, 0, 1, 0], [0xee, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 1, "the instructions before the stop ran");
    assert!(f.log[0].starts_with("stop at 0x204: Undefined"));
    let mut f = Fake::new();
    f.put(0x300, &[[1, 1, 0, 0x7f], [8, 0, 1, 0]]);
    assert_eq!(run(&e, &mut f, 0x300), Exit::Pending);
    assert!(f.log[0].starts_with("stop at 0x304: Fault"), "{:?}", f.log);
}

#[test]
fn checked_pages_compare_their_bytes() {
    let mut f = Fake::new();
    f.checked[2] = true;
    f.put(0x200, &[[1, 0, 1, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert!(!f.watched[2]);
    f.mem[0x202] = 9;
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 9);
    assert_eq!(e.stats.stale.load(Ordering::Relaxed), 1);
}

#[test]
fn written_lifted_code_runs_here_and_pristine_code_leaves() {
    let mut f = Fake::new();
    f.put(0x10, &[[1, 0, 4, 0], [5, 0, 0, 0]]);
    f.put(0x200, &[[1, 3, 0x10, 0], [4, 3, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::At(0x10));
    f.host_write(0x10, &[1, 0, 6, 0]);
    f.gens[0] = 1;
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 6);
}

#[test]
fn safe_points_come_before_traces() {
    let mut f = Fake::new();
    f.put(0x200, &[[5, 0, 0, 0]]);
    f.polls = 1;
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.log[0], "poll at 0x200");
}

#[test]
fn direct_builds_call_lifted_code_and_return_to_it() {
    let mut f = Fake::new();
    f.direct = true;
    f.put(
        0x200,
        &[
            [1, 1, 0x10, 0],
            [9, 1, 0, 0],
            [1, 2, 5, 0],
            [1, 3, 0x10, 0],
            [10, 0, 0, 0],
        ],
    );
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::At(0x10));
    assert_eq!(f.log, ["call 0x10"]);
    assert_eq!(f.regs[0], 1000);
    assert_eq!(f.regs[2], 5, "the code after the call ran");
    let mut f = Fake::new();
    f.direct = true;
    f.regs[3] = 0x10;
    f.put(0x300, &[[1, 2, 7, 0], [10, 0, 0, 0]]);
    assert_eq!(run(&e, &mut f, 0x300), Exit::At(0x10));
    assert!(f.log.is_empty(), "a return leaves: {:?}", f.log);
    let mut f = Fake::new();
    f.direct = true;
    f.regs[3] = 0x10;
    f.put(0x300, &[[1, 1, 0x10, 0], [4, 1, 0, 0]]);
    assert_eq!(run(&engine(), &mut f, 0x300), Exit::At(0x10));
    assert_eq!(
        f.log,
        ["call 0x10"],
        "a tail call is a call that returns for the code"
    );
}

#[test]
fn review_checked_repair() {
    let mut f = Fake::new();
    f.checked[2] = true;
    f.put(0x200, &[[1, 0, 1, 0], [0xee, 0, 0, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    f.mem[0x204..0x208].copy_from_slice(&[1, 0, 9, 0]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 9);
}
struct ReviewGuard;
impl Compiler for ReviewGuard {
    fn compile(&self, blocks: &[Block]) -> Option<Box<dyn Native>> {
        if blocks[0].pc == 0x200 {
            Some(Box::new(ReviewGuard))
        } else {
            None
        }
    }
}
impl Native for ReviewGuard {
    fn run(&self, regs: &mut [u128], _: &mut dyn Host, _: u64) -> NativeExit {
        regs[1] = 1;
        NativeExit::Guard(1, 9)
    }
}
#[test]
fn review_guard_count() {
    let mut f = Fake::new();
    f.put(
        0x200,
        &[[1, 1, 1, 0], [7, 1, 0, 0], [1, 2, 3, 0], [5, 0, 0, 0]],
    );
    let e = engine().with_compiler(Box::new(ReviewGuard)).with_profile();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[2], 3);
    assert_eq!(e.stats.native_insns.load(Ordering::Relaxed), 1);
}

#[test]
fn repaired_first_instruction_on_checked_page_is_decoded_again() {
    let mut f = Fake::new();
    f.checked[2] = true;
    f.put(0x200, &[[0xee, 0, 0, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    f.put(0x200, &[[1, 0, 9, 0]]);
    assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
    assert_eq!(f.regs[0], 9);
}

#[test]
fn opening_the_next_page_repairs_a_short_decode() {
    let mut f = Fake::new();
    f.kinds[3] = Kind::None;
    f.put(0x2fa, &[[1, 0, 1, 0], [1, 0, 9, 0], [5, 0, 0, 0]]);
    let e = engine();
    assert_eq!(run(&e, &mut f, 0x2fa), Exit::Pending);
    assert_eq!(f.regs[0], 1);
    f.kinds[3] = Kind::Run;
    assert_eq!(run(&e, &mut f, 0x2fa), Exit::Pending);
    assert_eq!(f.regs[0], 9);
}

#[test]
fn slow_guard_rechecks_a_repaired_fallthrough() {
    for e in [engine(), engine().with_compiler(Box::new(ReviewGuard))] {
        let mut f = Fake::new();
        f.checked[2] = true;
        f.slow_repairs = true;
        f.put(
            0x200,
            &[[1, 1, 1, 0], [7, 1, 0, 0], [0xee, 0, 0, 0], [5, 0, 0, 0]],
        );
        assert_eq!(run(&e, &mut f, 0x200), Exit::Pending);
        assert_eq!(f.regs[2], 9);
    }
}
