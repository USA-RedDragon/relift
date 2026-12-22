use super::*;
use std::sync::atomic::{AtomicUsize, Ordering};

struct Counting {
    lifts: AtomicUsize,
}

impl Counting {
    fn new() -> Self {
        Self {
            lifts: AtomicUsize::new(0),
        }
    }
}

impl Frontend for Counting {
    fn granule(&self) -> u64 {
        frontend_x64().granule()
    }
    fn regs(&self) -> relift_ir::RegFile {
        frontend_x64().regs()
    }
    fn stack_pointer(&self) -> Option<relift_ir::Reg> {
        frontend_x64().stack_pointer()
    }
    fn preserved(&self) -> Vec<relift_ir::Reg> {
        frontend_x64().preserved()
    }
    fn bookkeeping(&self) -> Vec<relift_ir::Reg> {
        frontend_x64().bookkeeping()
    }
    fn return_on_stack(&self) -> bool {
        frontend_x64().return_on_stack()
    }
    fn pad_resume(&self) -> Option<&'static str> {
        frontend_x64().pad_resume()
    }
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<relift_ir::Block, relift_guest::LiftFailure> {
        self.lifts.fetch_add(1, Ordering::Relaxed);
        frontend_x64().lift(bytes, pc)
    }
    fn abi_headers(&self) -> &'static [&'static str] {
        frontend_x64().abi_headers()
    }
    fn home(&self, reg: relift_ir::Reg) -> relift_guest::Home {
        frontend_x64().home(reg)
    }
    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        frontend_x64().intrinsic(name, args)
    }
    fn trap(&self, code: u32) -> String {
        frontend_x64().trap(code)
    }
    fn unreachable_trap(&self, code: u32) -> bool {
        frontend_x64().unreachable_trap(code)
    }
    fn unreachable_insn(&self, failure: &relift_guest::LiftFailure) -> bool {
        frontend_x64().unreachable_insn(failure)
    }
    fn undefined(&self, pc: u64, insn: u64) -> String {
        frontend_x64().undefined(pc, insn)
    }
    fn monitor(&self) -> &'static str {
        frontend_x64().monitor()
    }
    fn fp_state(&self) -> Vec<relift_ir::Reg> {
        frontend_x64().fp_state()
    }
    fn guard_state(&self, code: u32) -> Option<relift_ir::Reg> {
        frontend_x64().guard_state(code)
    }
    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        frontend_x64().guard_slow(code, pc, insn)
    }
    fn fp(
        &self,
        op: relift_ir::FpOp,
        from: relift_ir::Width,
        to: relift_ir::Width,
        args: &[String],
        reg: &dyn Fn(relift_ir::Reg) -> String,
    ) -> Option<String> {
        frontend_x64().fp(op, from, to, args, reg)
    }
}

impl Target for Counting {
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        frontend_x64().clone_continuations_in(f)
    }
    fn maps_executable_in(&self, f: &relift_analyze::Function) -> Option<u64> {
        frontend_x64().maps_executable_in(f)
    }
    fn raw(&self, module: &relift_guest::Module, pc: u64) -> u64 {
        frontend_x64().raw(module, pc)
    }
}

fn cached(tag: &str) -> (std::path::PathBuf, Emit<'_>) {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let dir = loop {
        let n = NEXT.fetch_add(1, Ordering::Relaxed);
        let dir =
            std::env::temp_dir().join(format!("relift-round-{tag}-{}-{n}", std::process::id()));
        match std::fs::create_dir(&dir) {
            Ok(()) => break dir,
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => panic!("create {}: {e}", dir.display()),
        }
    };
    let emit = Emit {
        cache: Some(relift_liftcache::Dir {
            path: dir.clone(),
            tool: [7; 32],
        }),
        ..Emit::default()
    };
    (dir, emit)
}

#[test]
fn warm_round_relifts_only_changed_outlines() {
    let mut m = super::tests::calls_module();
    m.image = vec![0x90, 0xb8, 56, 0, 0, 0, 0x0f, 0x05, 0xc3, 0xc3];
    m.sections[0].size = m.image.len() as u64;
    m.roots.truncate(1);
    m.roots.push(Root {
        addr: 0x1009,
        kind: RootKind::Entry,
        name: None,
    });
    let mut next = m.clone();
    next.roots.push(Root {
        addr: 0x1006,
        kind: RootKind::Pointer,
        name: None,
    });
    let fe = Counting::new();
    let slots = BTreeMap::new();
    let (dir, emit) = cached("changed");
    let round =
        |m, n, previous| find(&fe, m, &slots, (0, n), &emit, &mut |_| {}, previous).unwrap();
    round(m.clone(), 0, None);
    round(next.clone(), 1, None);
    let mut prior = round(m, 0, None);
    assert!(prior.cached);
    assert_eq!(prior.clones[&0x1000], [0x1008]);
    fe.lifts.store(0, Ordering::Relaxed);
    let got = round(next.clone(), 1, Some(&mut prior));
    let warm_lifts = fe.lifts.swap(0, Ordering::Relaxed);
    let fresh = round(next, 1, None);
    let fresh_lifts = fe.lifts.load(Ordering::Relaxed);
    std::fs::remove_dir_all(&dir).unwrap();
    assert!(got.cached && fresh.cached);
    assert_ne!(
        got.layout.functions[&0x1000],
        prior.layout.functions[&0x1000]
    );
    assert_eq!(
        got.layout.functions[&0x1009],
        prior.layout.functions[&0x1009]
    );
    assert_eq!(got.layout, fresh.layout);
    assert_eq!(got.escape, fresh.escape);
    assert_eq!(got.mode, fresh.mode);
    assert_eq!(got.clones, fresh.clones);
    assert!(got.clones.is_empty());
    assert!(
        warm_lifts > 0 && warm_lifts < fresh_lifts,
        "relifted {warm_lifts} of {fresh_lifts} instructions"
    );
}
