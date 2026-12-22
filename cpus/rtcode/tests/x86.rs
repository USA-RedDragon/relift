//! Code written at run time on IA-32, through the real frontend: a JIT
//! function's bytes run in the engine give what the same bytes gave on the
//! host CPU (`sum` below, recorded natively on this PC from a static i386
//! program built with `zig cc -target x86-linux-musl`).

use relift_cpu_x86::X86;
use relift_ir::interp::{self, Fault, GuestMemory, Intrinsics};
use relift_rtcode::{Engine, Exit, FrontendDecoder, Host, Kind, Page, Step, Stop};

#[cfg(all(target_arch = "x86_64", any(unix, windows)))]
#[path = "../src/jit.rs"]
mod jit;
#[cfg(all(target_arch = "x86_64", any(unix, windows)))]
#[path = "../src/pool.rs"]
mod pool;
#[cfg(all(windows, target_arch = "x86_64"))]
mod windows_ffi;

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
    fn compiles(&mut self) -> bool {
        true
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

#[cfg(all(target_arch = "x86_64", any(unix, windows)))]
#[test]
fn compiled_guest_bytes_are_reused_until_the_trace_changes() {
    use jit::Jit;
    use std::sync::atomic::Ordering::Relaxed;

    let engine = Engine::new(Box::new(FrontendDecoder {
        frontend: X86,
        max_len: 15,
    }))
    .with_compiler(Box::new(Jit::new().expect("host backend")));
    let mut f = Fake {
        mem: vec![0; 0x9000],
        regs: vec![0; engine.slots()],
        writes: 0,
        stops: Vec::new(),
    };
    // mov eax, 7; jmp BACK (no guest data accesses).
    f.write(CODE, &[0xb8, 7, 0, 0, 0, 0xe9]).unwrap();
    let dest = BACK - u32::try_from(CODE + 10).unwrap();
    f.write(CODE + 6, &dest.to_le_bytes()).unwrap();
    for (gap_write, eax, compiled) in [(None, 7, 1), (Some((0xff, 33)), 7, 1), (Some((1, 9)), 9, 2)]
    {
        if let Some((at, value)) = gap_write {
            f.write(CODE + at, &[value]).unwrap();
        }
        assert_eq!(
            engine.run(&mut H(&mut f, NoIntr), CODE),
            Exit::At(u64::from(BACK))
        );
        assert_eq!(f.regs[0], eax);
        assert_eq!(engine.stats.compiled.load(Relaxed), compiled);
    }
    assert!(f.stops.is_empty());
    assert_eq!(engine.stats.native_insns.load(Relaxed), 6);
    assert_eq!(engine.stats.kept.load(Relaxed), 1);
}

#[cfg(all(target_arch = "x86_64", any(unix, windows)))]
#[test]
fn compiled_region_follows_a_same_page_jump_and_exits_on_a_taken_branch() {
    use jit::Jit;
    use std::sync::atomic::Ordering::Relaxed;

    let engine = Engine::new(Box::new(FrontendDecoder {
        frontend: X86,
        max_len: 15,
    }))
    .with_compiler(Box::new(Jit::new().expect("host backend")));
    let mut f = Fake {
        mem: vec![0; 0x9000],
        regs: vec![0; engine.slots()],
        writes: 0,
        stops: Vec::new(),
    };
    // cmp eax,0; je taken; jmp fall; ...; taken: mov eax,41;
    // jmp end; fall: mov eax,42; end: jmp BACK.
    f.write(
        CODE,
        &[
            0x83, 0xf8, 0, 0x74, 7, 0xeb, 12, 0x90, 0x90, 0x90, 0x90, 0x90, 0xb8, 41, 0, 0, 0,
            0xeb, 5, 0xb8, 42, 0, 0, 0, 0xe9,
        ],
    )
    .unwrap();
    let dest = BACK - u32::try_from(CODE + 29).unwrap();
    f.write(CODE + 25, &dest.to_le_bytes()).unwrap();
    let oracle = Engine::new(Box::new(FrontendDecoder {
        frontend: X86,
        max_len: 15,
    }));
    let mut reference = Fake {
        mem: f.mem.clone(),
        regs: vec![0; oracle.slots()],
        writes: 0,
        stops: Vec::new(),
    };
    for (input, output, regions, instructions) in [(1, 42, 1, 5), (0, 41, 2, 10)] {
        f.regs[0] = input;
        assert_eq!(
            engine.run(&mut H(&mut f, NoIntr), CODE),
            Exit::At(u64::from(BACK))
        );
        assert_eq!(f.regs[0], output);
        reference.regs[0] = input;
        assert_eq!(
            oracle.run(&mut H(&mut reference, NoIntr), CODE),
            Exit::At(u64::from(BACK))
        );
        assert_eq!(
            f.regs, reference.regs,
            "both branch exits must commit registers and flags"
        );
        assert_eq!(engine.stats.compiled.load(Relaxed), regions);
        assert_eq!(engine.stats.native_insns.load(Relaxed), instructions);
    }
    assert!(f.stops.is_empty());
}

#[cfg(all(target_arch = "x86_64", any(unix, windows)))]
#[test]
fn carry_and_borrow_match_the_interpreter_at_all_four_widths() {
    use relift_ir::{BinOp, Builder, Reg, RegDecl, RegFile, Width};
    static REGS: [RegDecl; 4] = [
        RegDecl {
            name: "x",
            width: Width::W64,
        },
        RegDecl {
            name: "y",
            width: Width::W64,
        },
        RegDecl {
            name: "in",
            width: Width::W1,
        },
        RegDecl {
            name: "out",
            width: Width::W1,
        },
    ];
    let jit = jit::Jit::new().unwrap();
    let host = relift_rtjit::Backend::host().unwrap();
    for n in [8, 16, 32, 64] {
        let w = Width::new(n);
        let wide = Width::new(n + 1);
        for op in [BinOp::Add, BinOp::Sub] {
            let mut b = Builder::new(RegFile::new("carry", &REGS), Width::W64, CODE);
            let x = b.get(Reg(0));
            let y = b.get(Reg(1));
            let cin = b.get(Reg(2));
            let x = b.extract(x, 0, w);
            let y = b.extract(y, 0, w);
            let zero = b.konst(Width::W1, 0);
            let x = b.concat(zero, x);
            let y = b.concat(zero, y);
            let sum = b.bin(op, x, y);
            let zeros = b.konst(w, 0);
            let cin = b.concat(zeros, cin);
            let sum = b.bin(op, sum, cin);
            let result = b.extract(sum, n, Width::W1);
            b.set(Reg(3), result);
            let blocks = [b.jump(1, CODE + 1)];
            let ir = relift_rtjit::lower::lower(&host, &blocks).unwrap();
            let wide_arith = ir
                .layout
                .blocks()
                .flat_map(|b| ir.layout.block_insts(b))
                .any(|i| {
                    matches!(
                        ir.dfg.insts[i].opcode().to_string().as_str(),
                        "iadd" | "isub"
                    ) && ir
                        .dfg
                        .inst_results(i)
                        .iter()
                        .any(|&v| ir.dfg.value_type(v).bits() > n)
                });
            assert!(!wide_arith, "{n} {op:?}: {}", ir.display());
            let trace = jit.jit(&blocks).unwrap();
            let mut f = Fake {
                mem: Vec::new(),
                regs: Vec::new(),
                writes: 0,
                stops: Vec::new(),
            };
            let edges = [
                0,
                1,
                w.mask() >> 1,
                (w.mask() >> 1) + 1,
                w.mask() - 1,
                w.mask(),
            ];
            for x in edges {
                for y in edges {
                    for cin in [0, 1] {
                        let input = [x, y, cin, 0];
                        let mut state = interp::State::new(REGS.len());
                        state.regs.copy_from_slice(&input);
                        interp::run(&blocks[0], &mut state, &mut f, &mut NoIntr).unwrap();
                        let full = match op {
                            BinOp::Add => x + y + cin,
                            _ => x.wrapping_sub(y).wrapping_sub(cin),
                        } & wide.mask();
                        assert_eq!(state.regs[3], full >> n);
                        let mut actual = input;
                        assert_eq!(
                            trace.run_with(&mut actual, &mut f, &mut NoIntr, 0),
                            relift_rtcode::NativeExit::End(0, CODE + 1)
                        );
                        assert_eq!(
                            actual.as_slice(),
                            state.regs,
                            "{n} {op:?} {x:#x} {y:#x} {cin}"
                        );
                    }
                }
            }
        }
    }
}

#[cfg(all(target_arch = "x86_64", any(unix, windows)))]
#[test]
fn win64_compiled_fault_preserves_pc_registers_flags_and_prior_store() {
    use jit::Jit;
    use relift_cpu_x86::X64;
    use std::sync::atomic::Ordering::Relaxed;

    let make_engine = || {
        Engine::new(Box::new(FrontendDecoder {
            frontend: X64::WIN64,
            max_len: 15,
        }))
    };
    let run_case = |e: Engine| {
        let mut f = Fake {
            mem: vec![0; 0x9000],
            regs: vec![0; e.slots()],
            writes: 0,
            stops: Vec::new(),
        };
        // mov eax, 7; mov [0x3000], eax; cmp eax, 8; mov eax, [0x9000]
        f.write(
            CODE,
            &[
                0xb8, 7, 0, 0, 0, 0x89, 0x04, 0x25, 0, 0x30, 0, 0, 0x83, 0xf8, 8, 0x8b, 0x04, 0x25,
                0, 0x90, 0, 0,
            ],
        )
        .unwrap();
        assert_eq!(e.run(&mut H(&mut f, NoIntr), CODE), Exit::Pending);
        assert_eq!(f.regs[0], 7);
        assert_eq!(&f.mem[0x3000..0x3004], &[7, 0, 0, 0]);
        assert_eq!(f.stops.len(), 1, "{:?}", f.stops);
        assert!(
            f.stops[0].starts_with("stop at 0x100f: Fault"),
            "{:?}",
            f.stops
        );
        (f, e.stats.native_insns.load(Relaxed))
    };
    let (oracle, _) = run_case(make_engine());
    let (compiled, native) =
        run_case(make_engine().with_compiler(Box::new(Jit::new().expect("backend"))));
    assert_eq!(compiled.regs, oracle.regs);
    assert_eq!(compiled.mem, oracle.mem);
    assert_eq!(compiled.stops, oracle.stops);
    assert_eq!(
        native, 3,
        "the three instructions before the fault ran compiled"
    );
}
