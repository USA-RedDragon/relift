//! Write marks (`relift_emit::Options::write_marks`): random words of every
//! form in `cpus/arm64/gen/forms.txt` are lifted and emitted with the marks
//! on, and every guest memory write of the block (store, store-exclusive,
//! atomic, compare-and-swap, DC ZVA) must set its mark, except a plain
//! store whose base register is SP with an immediate offset (or XZR as
//! the offset register), which is on the guest stack (exclusives and
//! atomics mark even there). The same words emitted as cold copies (entered
//! anywhere) mark the same, and with the marks off the C has none. What the
//! marks do at run time is the runtime's `test_dirty` and `test_marks`.

use std::collections::BTreeMap;

use relift_cpu_arm64::decode::{Encoding, Features, decode};
use relift_cpu_arm64::frontend::Arm64;
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::{Block, Op};

/// Random words per form.
const WORDS: usize = 8;

/// A small xorshift generator.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

/// The guest memory writes of `b`, and how many of them are plain stores.
fn writes(fe: &Arm64, b: &Block) -> (usize, usize) {
    let mut all = 0;
    let mut plain = 0;
    for i in &b.insts {
        match &i.op {
            Op::Store { .. } => {
                all += 1;
                plain += 1;
            }
            Op::StoreExclusive { .. } | Op::AtomicRmw { .. } | Op::CompareSwap { .. } => all += 1,
            Op::Intrinsic(c) if fe.intrinsic_store(c.name).is_some() => all += 1,
            _ => {}
        }
    }
    (all, plain)
}

/// The C of the word `w` lifted at `pc` and emitted as one function with
/// options `opts`.
fn c_of(fe: &Arm64, w: u32, b: &Block, pc: u64, opts: &Options) -> String {
    let f = Function {
        entry: pc,
        name: "F".into(),
        guest_name: None,
        span: 4,
        insts: BTreeMap::from([(
            pc,
            Insn::Lifted {
                block: b,
                raw: u64::from(w),
            },
        )]),
        tables: BTreeMap::new(),
        pads: Default::default(),
        guesses: Default::default(),
        entries: Default::default(),
    };
    emit(fe, &[f], &[], opts)
        .files
        .iter()
        .filter(|f| f.name.starts_with("shard"))
        .map(|f| f.text.clone())
        .collect()
}

/// DC ZVA, X0 to X30: its encoding is SYS's, which random words of the
/// form rarely hit.
fn dc_zva(rt: u32) -> u32 {
    0xd50b_7420 | rt
}

#[test]
fn every_guest_write_marks_its_pages_outside_the_stack() {
    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let forms = std::fs::read_to_string(root.join("cpus/arm64/gen/forms.txt"))
        .expect("forms.txt is readable");
    let by_name: BTreeMap<&str, Encoding> = Encoding::all().map(|e| (e.name(), e)).collect();
    let fe = Arm64 {
        cpu: relift_cpu_arm64::cpu::Cpu::new(Features::ALL, relift_cpu_arm64::cpu::Va::BITS39),
    };
    let on = Options {
        write_marks: true,
        ..Options::default()
    };
    let cold = Options {
        write_marks: true,
        enter_anywhere: Some(u64::MAX),
        entry_ranges: true,
        piece_syms: false,
        ..Options::default()
    };
    let mut r = Rng(0x6d61_726b);
    let mut bad = Vec::new();
    let (mut forms_with_writes, mut marked, mut exempt) = (0, 0, 0);
    let mut exempt_forms: BTreeMap<&str, usize> = BTreeMap::new();
    for name in forms.lines().map(str::trim).filter(|l| !l.is_empty()) {
        let enc = *by_name
            .get(name)
            .unwrap_or_else(|| panic!("form {name} decodes"));
        let mut got = 0;
        for k in 0..400 {
            if got == WORDS {
                break;
            }
            let mut w = enc.value() | (r.next() as u32 & !enc.mask());
            if k % 2 == 0 {
                w |= 0x1f << 5;
            }
            let Some(insn) = decode(w).filter(|i| i.encoding == enc) else {
                continue;
            };
            let pc = 0x40_0000;
            let Ok(b) = fe.lift(&w.to_le_bytes(), pc) else {
                continue;
            };
            let (all, plain) = writes(&fe, &b);
            if all == 0 {
                if k >= 16 && got == 0 {
                    break;
                }
                continue;
            }
            if got == 0 {
                forms_with_writes += 1;
            }
            got += 1;
            let c = c_of(&fe, w, &b, pc, &on);
            let marks = c.matches("RL_E_MARK(").count();
            marked += marks;
            exempt += all - marks.min(all);
            let sp_base = insn.field("Rn") == Some(31)
                && (!name.contains("regoff") || insn.field("Rm") == Some(31));
            if marks > all || (!sp_base && marks != all) || (sp_base && all - marks > plain) {
                bad.push(format!(
                    "{name} {w:#010x}: {marks} marks for {all} writes ({plain} plain, SP base {sp_base})"
                ));
            }
            if marks < all {
                *exempt_forms.entry(name).or_default() += 1;
            }
            let cc = c_of(&fe, w, &b, pc, &cold);
            if cc.matches("RL_E_MARK(").count() != marks {
                bad.push(format!("{name} {w:#010x}: the cold copy marks differently"));
            }
            let off = c_of(&fe, w, &b, pc, &Options::default());
            if off.contains("RL_E_MARK(") {
                bad.push(format!("{name} {w:#010x}: marks with the option off"));
            }
        }
    }
    for form in [
        "STP_64_ldstpair_pre",
        "STP_64_ldstpair_off",
        "STR_64_ldst_pos",
        "STUR_64_ldst_unscaled",
        "STP_Q_ldstpair_off",
    ] {
        if !by_name.contains_key(form) || !exempt_forms.contains_key(form) {
            bad.push(format!(
                "{form}: not a form, or never exempt with SP as base"
            ));
        }
    }
    for form in [
        "STR_64_ldst_regoff",
        "STXR_SR32_ldstexclr",
        "CAS_C64_comswap",
        "SWP_64_memop",
    ] {
        if !by_name.contains_key(form) || exempt_forms.contains_key(form) {
            bad.push(format!("{form}: not a form, or exempt from marks"));
        }
    }
    for rt in [0, 5, 30] {
        let w = dc_zva(rt);
        let pc = 0x40_0000;
        let b = fe.lift(&w.to_le_bytes(), pc).expect("DC ZVA lifts");
        let c = c_of(&fe, w, &b, pc, &on);
        if c.matches("RL_E_MARK(").count() != 1 || !c.contains("rl_dc_zva(") {
            bad.push(format!("DC ZVA {w:#010x}: not marked once"));
        }
    }
    assert!(
        forms_with_writes > 100,
        "only {forms_with_writes} forms write memory"
    );
    assert!(
        marked > 1000 && exempt > 50,
        "{marked} marks, {exempt} exempt"
    );
    assert!(
        bad.is_empty(),
        "{} problems:\n{}",
        bad.len(),
        bad.join("\n")
    );
}

/// The emitter's stack rule and the runtime's guard against it use one
/// distance: `relift_emit::STACK_REACH` and `RL_DIRTY_STACK_REACH`. A
/// runtime guarding less than the emitter exempts would track by marks a
/// page that stack stores write unmarked.
#[test]
fn the_stack_reach_is_the_runtimes() {
    let h = std::fs::read_to_string(
        std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../runtime/core/include/relift/abi_core.h"),
    )
    .expect("abi_core.h");
    let line = h
        .lines()
        .find_map(|l| l.strip_prefix("#define RL_DIRTY_STACK_REACH "))
        .expect("RL_DIRTY_STACK_REACH");
    let shift: u32 = line
        .trim()
        .strip_prefix("(UINT64_C(1) << ")
        .and_then(|s| s.strip_suffix(')'))
        .expect("a power of two")
        .parse()
        .expect("a shift");
    assert_eq!(relift_emit::STACK_REACH, 1i64 << shift);
}

/// A store at the stack pointer plus a constant sets no mark because the
/// runtime knows the memory as a stack. So lifted code hands every value it
/// sets the stack pointer to (a frame's allocation, a frame pointer, a
/// saved context) to the runtime first (`RL_E_SP_SET`), which learns of a
/// stack the kernel never gave the thread before any store goes through
/// it; nothing does with the marks off.
#[test]
fn every_stack_pointer_set_is_told_to_the_runtime() {
    let fe = Arm64 {
        cpu: relift_cpu_arm64::cpu::Cpu::new(Features::ALL, relift_cpu_arm64::cpu::Va::BITS39),
    };
    let on = Options {
        write_marks: true,
        ..Options::default()
    };
    let pc = 0x40_0000;
    let c = |w: u32, o: &Options| {
        let b = fe.lift(&w.to_le_bytes(), pc).expect("lifts");
        c_of(&fe, w, &b, pc, o)
    };
    let mov_sp_x29 = 0x9100_03bf;
    let add_sp_x9_x10 = 0x8b2a_613f;
    let sub_sp_0x40 = 0xd101_03ff;
    let add_sp_0x1000 = 0x9140_07ff;
    let stp_fp_lr_pre = 0xa9bf_7bfd;
    let ldp_fp_lr_post = 0xa8c1_7bfd;
    for w in [
        mov_sp_x29,
        add_sp_x9_x10,
        sub_sp_0x40,
        add_sp_0x1000,
        stp_fp_lr_pre,
        ldp_fp_lr_post,
    ] {
        assert_eq!(c(w, &on).matches("RL_E_SP_SET(").count(), 1, "{w:#010x}");
        assert!(
            !c(w, &Options::default()).contains("RL_E_SP_SET("),
            "{w:#010x} with marks off"
        );
    }
    let str_x0_sp_8 = 0xf900_07e0;
    assert!(!c(str_x0_sp_8, &on).contains("RL_E_SP_SET("));
}
