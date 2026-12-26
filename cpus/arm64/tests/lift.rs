//! Lifter tests on words built from field values, run in the `relift-ir`
//! interpreter. The differential check against Unicorn lives in `check/`.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::{Features, decode};
use relift_cpu_arm64::lift::{LiftError, lift, lift_hand, lifter, sail, supported, system};
use relift_cpu_arm64::regs::{self, C, N, SP, V, Z};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Flow, Next};

const ALL: Cpu = Cpu::new(Features::ALL, Va::BITS39);

const PC: u64 = 0x4000;

fn state() -> State {
    State::new(regs::regs().len())
}

fn mem() -> FlatMemory {
    FlatMemory {
        base: 0x1_0000,
        bytes: (0..=255u8).cycle().take(0x1000).collect(),
    }
}

fn step(word: u32, s: &mut State, m: &mut FlatMemory) -> u64 {
    let b = lift(word, PC, &ALL).expect("lifts");
    interp::run(&b, s, m, &mut NoIntrinsics).expect("runs").next
}

fn x(s: &State, n: u32) -> u64 {
    s.regs[regs::x(n).index()] as u64
}

fn setx(s: &mut State, n: u32, v: u64) {
    s.regs[regs::x(n).index()] = u128::from(v);
}

fn flags(s: &State) -> [u128; 4] {
    [N, Z, C, V].map(|r| s.regs[r.index()])
}

#[test]
fn vector_fsub_4s_keeps_the_packed_fast_path() {
    let block = lift(0x4ea0_d601, PC, &ALL).expect("lifts");
    assert!(block.insts.iter().any(
        |i| matches!(&i.op, relift_ir::Op::Intrinsic(call) if call.name == "arm64.vfsub32x4")
    ));
}

#[test]
fn pairwise_float_add_uses_packed_operations_for_all_vector_sizes() {
    for (word, expected) in [
        (0x6e22_d420, Some("arm64.vfaddp32x4")),
        (0x6e62_d420, Some("arm64.vfaddp64x2")),
        (0x2e22_d420, Some("arm64.vfaddp32x2")),
        (0x0e22_d420, None),
    ] {
        let block = lift(word, PC, &ALL).expect("lifts");
        let packed = block.insts.iter().find_map(|i| match &i.op {
            relift_ir::Op::Intrinsic(call) if call.name.starts_with("arm64.vfaddp") => {
                Some(call.name)
            }
            _ => None,
        });
        assert_eq!(packed, expected, "{word:#010x}");
    }
}

#[test]
fn subs_immediate_sets_all_four_flags() {
    let subs = |sf: u32, imm: u32, rn: u32, rd: u32| {
        (sf << 31) | 0x7100_0000 | (imm << 10) | (rn << 5) | rd
    };
    let mut s = state();
    setx(&mut s, 1, 5);
    step(subs(1, 5, 1, 0), &mut s, &mut mem());
    assert_eq!(x(&s, 0), 0);
    assert_eq!(flags(&s), [0, 1, 1, 0]);
    setx(&mut s, 1, 0x8000_0000);
    step(subs(0, 1, 1, 0), &mut s, &mut mem());
    assert_eq!(x(&s, 0), 0x7fff_ffff);
    assert_eq!(flags(&s), [0, 0, 1, 1]);
    setx(&mut s, 1, 0);
    step(subs(1, 1, 1, 31), &mut s, &mut mem());
    assert_eq!(flags(&s), [1, 0, 0, 0]);
}

#[test]
fn add_immediate_reads_and_writes_sp() {
    let mut s = state();
    s.regs[SP.index()] = 0x1000;
    step(
        0x9100_0000 | (16 << 10) | (31 << 5) | 31,
        &mut s,
        &mut mem(),
    );
    assert_eq!(s.regs[SP.index()], 0x1010);
}

#[test]
fn wide_moves_and_logical_immediates() {
    let mut s = state();
    step(
        0xd280_0000 | (0x1234 << 5) | (1 << 21) | 3,
        &mut s,
        &mut mem(),
    );
    assert_eq!(x(&s, 3), 0x1234_0000);
    step(0xf280_0000 | (0xbeef << 5) | 3, &mut s, &mut mem());
    assert_eq!(x(&s, 3), 0x1234_beef);
    step(0x1280_0000 | 4, &mut s, &mut mem());
    assert_eq!(x(&s, 4), 0xffff_ffff);
    setx(&mut s, 1, u64::MAX);
    step(0x9240_0000 | (7 << 10) | (1 << 5) | 2, &mut s, &mut mem());
    assert_eq!(x(&s, 2), 0xff);
}

#[test]
fn nearby_call_preserves_the_branch_back_to_the_epilogue() {
    use relift_cpu_arm64::frontend::Arm64;
    use relift_guest::Frontend;

    let fe = Arm64 { cpu: ALL };
    let code = [0x9400_0002_u32, 0x1400_0002, 0xd65f_03c0, 0xd65f_0260];
    let bytes: Vec<_> = code.into_iter().flat_map(u32::to_le_bytes).collect();
    let call = fe.lift(&bytes, PC).expect("lifts");
    assert_eq!(call.exit.next, Next::Const(PC + 8));
    assert_eq!(call.exit.flow, Flow::Call { ret: PC + 4 });
}

#[test]
fn inline_literal_load_through_the_link_register_skips_data() {
    use relift_cpu_arm64::frontend::Arm64;
    use relift_guest::Frontend;

    let fe = Arm64 { cpu: ALL };
    let code = [
        0x9400_0002_u32,
        0x20,
        0xb940_03c5,
        0x9340_7ca5,
        0x8b1e_00a5,
        0x1400_0000,
    ];
    let bytes: Vec<_> = code.into_iter().flat_map(u32::to_le_bytes).collect();
    let jump = fe.lift(&bytes, PC).expect("lifts");
    assert_eq!(jump.exit.next, Next::Const(PC + 8));
    assert_eq!(jump.exit.flow, Flow::Jump);
}

#[test]
fn adrp_and_branches_compute_targets() {
    let mut s = state();
    let adrp = 0x9000_0000 | (1 << 29) | (2 << 5) | 7;
    step(adrp, &mut s, &mut mem());
    assert_eq!(x(&s, 7), (PC & !0xfff) + (9 << 12));

    let bl = lift(0x9400_0000 | 0x3ff_ffff, PC, &ALL).expect("lifts");
    assert_eq!(bl.exit.next, Next::Const(PC - 4));
    assert_eq!(bl.exit.flow, Flow::Call { ret: PC + 4 });
    let lit = lift(0x9400_0002, PC, &ALL).expect("lifts");
    assert_eq!(lit.exit.next, Next::Const(PC + 8));
    assert_eq!(lit.exit.flow, Flow::Call { ret: PC + 4 });
    let mut s = state();
    let mut m = mem();
    assert_eq!(step(0x9400_0002, &mut s, &mut m), PC + 8);
    assert_eq!(x(&s, 30), PC + 4);

    let beq = 0x5400_0000 | (4 << 5);
    s.regs[Z.index()] = 1;
    assert_eq!(step(beq, &mut s, &mut mem()), PC + 16);
    s.regs[Z.index()] = 0;
    assert_eq!(step(beq, &mut s, &mut mem()), PC + 4);

    let tbnz = 0x3700_0000 | (1 << 31) | (1 << 19) | (2 << 5) | 9;
    setx(&mut s, 9, 1 << 33);
    assert_eq!(step(tbnz, &mut s, &mut mem()), PC + 8);

    let ret = lift(0xd65f_03c0, PC, &ALL).expect("lifts");
    assert_eq!(ret.exit.flow, Flow::Return);
}

#[test]
fn loads_stores_and_pairs_use_the_window() {
    let mut s = state();
    let mut m = mem();
    setx(&mut s, 1, 0x1_0000);
    step(0xf940_0000 | (1 << 10) | (1 << 5), &mut s, &mut m);
    assert_eq!(x(&s, 0), 0x0f0e_0d0c_0b0a_0908);
    step(0xb980_0000 | (1 << 5) | 2, &mut s, &mut m);
    assert_eq!(x(&s, 2), 0x0302_0100);
    setx(&mut s, 3, 0xaabb);
    let stp_pre = 0xa980_0000 | (0x7e << 15) | (4 << 10) | (1 << 5) | 3;
    setx(&mut s, 1, 0x1_0100);
    step(stp_pre, &mut s, &mut m);
    assert_eq!(x(&s, 1), 0x1_00f0);
    assert_eq!(&m.bytes[0xf0..0xf2], &[0xbb, 0xaa]);
}

#[test]
fn exclusive_pairs_report_status() {
    let mut s = state();
    let mut m = mem();
    setx(&mut s, 1, 0x1_0008);
    setx(&mut s, 2, 0x55);
    step(0xc85f_fc00 | (1 << 5), &mut s, &mut m);
    step(0xc800_fc00 | (3 << 16) | (1 << 5) | 2, &mut s, &mut m);
    assert_eq!(x(&s, 3), 0);
    assert_eq!(m.bytes[8], 0x55);
    step(0xc800_fc00 | (3 << 16) | (1 << 5) | 2, &mut s, &mut m);
    assert_eq!(x(&s, 3), 1);
}

/// LDXP X3, X4, [X1] reads both registers in one 16-byte exclusive access
/// that STXP can complete, and a base that is not 16-byte aligned leaves
/// for the alignment fault before any register changes. The checker only
/// places aligned bases for exclusives, so the fault is tested here.
#[test]
fn exclusive_pair_of_64_bit_registers() {
    let ldxp = 0xc87f_0000 | (4 << 10) | (1 << 5) | 3;
    let stxp = 0xc820_0000 | (5 << 16) | (4 << 10) | (1 << 5) | 3;
    let mut s = state();
    let mut m = mem();
    setx(&mut s, 1, 0x1_0010);
    step(ldxp, &mut s, &mut m);
    assert_eq!(x(&s, 3), 0x1716_1514_1312_1110);
    assert_eq!(x(&s, 4), 0x1f1e_1d1c_1b1a_1918);
    step(stxp, &mut s, &mut m);
    assert_eq!(x(&s, 5), 0);
    setx(&mut s, 1, 0x1_0008);
    setx(&mut s, 3, 7);
    let b = lift(ldxp, PC, &ALL).expect("lifts");
    let o = interp::run(&b, &mut s, &mut m, &mut NoIntrinsics).expect("runs");
    assert_eq!(o.flow, Flow::Trap(sail::SLOW_ALIGN));
    assert_eq!(x(&s, 3), 7);
}

/// Runs `word` lifted for `cpu` with x1 = `addr`, x2 = 1; returns the
/// block's flow and x3.
fn at(word: u32, cpu: &Cpu, addr: u64) -> (Flow, u64) {
    let mut s = state();
    let mut m = mem();
    setx(&mut s, 1, addr);
    setx(&mut s, 2, 1);
    setx(&mut s, 3, 7);
    let b = lift(word, PC, cpu).expect("lifts");
    let o = interp::run(&b, &mut s, &mut m, &mut NoIntrinsics).expect("runs");
    (o.flow, x(&s, 3))
}

#[test]
fn the_cortex_a78c_runs_unaligned_atomics_inside_a_16_byte_granule() {
    let a78c = Cpu::new(Features::CORTEX_A78C, Va::BITS39);
    let a57 = Cpu::new(Features::CORTEX_A57, Va::BITS39);
    let ldadd = 0xb822_0023;
    let ldar = 0x88df_fc23;
    let ldxr = 0x885f_7c23;
    let fault = Flow::Trap(sail::SLOW_ALIGN);
    let (flow, old) = at(ldadd, &a78c, 0x1_0121);
    assert_ne!(flow, fault);
    assert_eq!(old, 0x2423_2221);
    assert_ne!(at(ldadd, &a78c, 0x1_012c).0, fault);
    assert_eq!(at(ldadd, &a78c, 0x1_012d).0, fault);
    let (flow, v) = at(ldar, &a78c, 0x1_0125);
    assert_ne!(flow, fault);
    assert_eq!(v, 0x2827_2625);
    assert_eq!(at(ldar, &a78c, 0x1_013e).0, fault);
    assert_eq!(at(ldxr, &a78c, 0x1_0121).0, fault);
    let (flow, v) = at(ldar, &a57, 0x1_0124);
    assert_ne!(flow, fault);
    assert_eq!(v, 0x2726_2524);
    assert_eq!(at(ldar, &a57, 0x1_0125).0, fault);
}

#[test]
fn unpredictable_and_unallocated_words_are_refused() {
    let ldr_post_same = 0xf840_0400 | (1 << 5) | 1;
    assert!(matches!(
        lift(ldr_post_same, PC, &ALL),
        Err(LiftError::Unpredictable(_))
    ));
    let unallocated = 0x0200_0000;
    assert!(relift_cpu_arm64::decode::decode(unallocated).is_none());
    assert!(matches!(
        lift(unallocated, PC, &ALL),
        Err(LiftError::Unallocated(_))
    ));
    assert!(supported().count() > 150);
}

/// A small deterministic generator for the agreement test.
struct Lcg(u64);

impl Lcg {
    fn next(&mut self) -> u64 {
        self.0 = self
            .0
            .wrapping_mul(6_364_136_223_846_793_005)
            .wrapping_add(1_442_695_040_888_963_407);
        self.0 ^ (self.0 >> 29)
    }
}

/// Every encoding with both a hand-written lifter and a generated template
/// computes the same state in the interpreter, from random words and states
/// whose base registers point into the memory window.
#[test]
fn generated_templates_agree_with_the_hand_lifter() {
    let mut r = Lcg(7);
    let encs: Vec<_> = supported()
        .filter(|e| lifter(*e).is_some() && sail::has_template(*e))
        .collect();
    assert!(
        encs.len() >= 10,
        "control: only {} encodings have both lifters",
        encs.len()
    );
    for enc in encs {
        let mut tried = 0;
        for _ in 0..400 {
            let w = enc.value() | (r.next() as u32 & !enc.mask());
            if decode(w).map(|i| i.encoding) != Some(enc) {
                continue;
            }
            let (Ok(h), Ok(g)) = (lift_hand(w, PC), lift(w, PC, &ALL)) else {
                continue;
            };
            let mut s = state();
            for i in 0..31 {
                setx(&mut s, i, 0x1_0000 + (r.next() & 0x7f8));
            }
            s.regs[SP.index()] = 0x1_0800;
            for f in [N, Z, C, V] {
                s.regs[f.index()] = u128::from(r.next() & 1);
            }
            let (mut s1, mut s2) = (s.clone(), s);
            let (mut m1, mut m2) = (mem(), mem());
            let o1 = interp::run(&h, &mut s1, &mut m1, &mut NoIntrinsics);
            let o2 = interp::run(&g, &mut s2, &mut m2, &mut NoIntrinsics);
            match (o1, o2) {
                (Ok(a), Ok(b)) => {
                    assert_eq!(a.next, b.next, "{} {w:#010x}: next pc", enc.name());
                    assert_eq!(s1.regs, s2.regs, "{} {w:#010x}: registers", enc.name());
                    assert_eq!(m1.bytes, m2.bytes, "{} {w:#010x}: memory", enc.name());
                }
                (Err(_), Err(_)) => {}
                (a, b) => panic!("{} {w:#010x}: {a:?} vs {b:?}", enc.name()),
            }
            tried += 1;
        }
        assert!(tried > 50, "control: {} ran only {tried} words", enc.name());
    }
}

/// FCVTZS H12, H1, #15 (scalar, half precision, fixed point) writes the
/// 16-bit result zero-extended to the whole vector register. Unicorn 2.1.5
/// sign-extends it to 32 bits (0xffffffde); the Apple M2 and QEMU 11.1.2
/// give 0xffde, as here.
#[test]
fn fcvtzs_half_to_fixed_zero_extends_unlike_unicorn() {
    let word = 0x5f11_fc2c;
    let n = (word >> 5) & 31;
    let d = word & 31;
    let mut s = state();
    s.regs[regs::vreg(n).index()] = 0xdead_beef_0000_9440;
    s.regs[regs::vreg(d).index()] = u128::MAX;
    step(word, &mut s, &mut mem());
    assert_eq!(s.regs[regs::vreg(d).index()], 0xffde);
}

/// The ordering of the first load in the IR of `word`.
fn load_order(word: u32) -> String {
    let text = lift(word, PC, &ALL).expect("lifts").to_string();
    let line = text
        .lines()
        .find(|l| l.contains("load"))
        .unwrap_or_else(|| panic!("no load in {text}"));
    line.to_string()
}

#[test]
fn rcpc_loads_keep_their_weaker_ordering_apart_from_ldar() {
    let ldar = 0xc8df_fc20; // LDAR X0, [X1]
    let ldapr = 0xf8bf_c020; // LDAPR X0, [X1]
    let ldapur = 0x1900_0000 | (3 << 30) | (1 << 22) | (1 << 5); // LDAPUR X0, [X1]
    assert!(load_order(ldar).contains("acquire"), "{}", load_order(ldar));
    assert!(!load_order(ldar).contains("acquirepc"));
    assert!(
        load_order(ldapr).contains("acquirepc"),
        "{}",
        load_order(ldapr)
    );
    assert!(
        load_order(ldapur).contains("acquirepc"),
        "{}",
        load_order(ldapur)
    );
}

/// LDAPRB, LDAPRH and LDAPR W and X (FEAT_LRCPC), and LDAPURB, LDAPURH and
/// LDAPUR W and X (FEAT_LRCPC2), of `X1` into register 0.
const RCPC_LOADS: [(&str, u32); 8] = [
    ("LDAPRB W0, [X1]", 0x38bf_c020),
    ("LDAPRH W0, [X1]", 0x78bf_c020),
    ("LDAPR W0, [X1]", 0xb8bf_c020),
    ("LDAPR X0, [X1]", 0xf8bf_c020),
    ("LDAPURB W0, [X1]", 0x1940_0020),
    ("LDAPURH W0, [X1]", 0x5940_0020),
    ("LDAPUR W0, [X1]", 0x9940_0020),
    ("LDAPUR X0, [X1]", 0xd940_0020),
];

#[test]
fn every_size_of_ldapr_and_ldapur_lifts_on_the_a78c_and_is_undefined_on_the_a57() {
    let a78c = Cpu::new(Features::CORTEX_A78C, Va::BITS39);
    let a57 = Cpu::new(Features::CORTEX_A57, Va::BITS39);
    for (name, word) in RCPC_LOADS {
        let text = lift(word, PC, &a78c)
            .unwrap_or_else(|e| panic!("{name}: {e:?}"))
            .to_string();
        assert!(
            text.lines()
                .any(|l| l.contains("load") && l.contains("acquirepc")),
            "{name}: {text}"
        );
        assert!(
            matches!(lift(word, PC, &a57), Err(LiftError::Unallocated(_))),
            "{name} on the A57"
        );
    }
}

/// The value `MRS X0, <reg>` leaves in X0 on `cpu`, for (op1, CRn, CRm, op2).
fn mrs_value(cpu: &Cpu, (op1, crn, crm, op2): (u32, u32, u32, u32)) -> Result<u64, LiftError> {
    let word = 0xd530_0000 | 1 << 19 | op1 << 16 | crn << 12 | crm << 8 | op2 << 5;
    let b = lift(word, PC, cpu)?;
    let mut s = state();
    let mut m = mem();
    interp::run(&b, &mut s, &mut m, &mut NoIntrinsics).expect("runs");
    Ok(x(&s, 0))
}

#[test]
fn an_mrs_of_an_id_register_reads_the_features_where_the_os_answers_it() {
    use relift_cpu_arm64::idregs::{ID_AA64ISAR1_EL1, user_id_reg};
    let f = Features::CORTEX_A78C;
    let linux = Cpu::new(f, Va::BITS39).with_user_ids(0x410f_d4b2);
    let (_, op1, crn, crm, op2) = ID_AA64ISAR1_EL1;
    let isar1 = mrs_value(&linux, (op1, crn, crm, op2)).expect("lifts");
    assert_eq!(Some(isar1), user_id_reg(&f, 0x410f_d4b2, ID_AA64ISAR1_EL1));
    assert_eq!(isar1 >> 20 & 0xf, 2, "LRCPC2");
    assert_eq!(
        mrs_value(&linux, (0, 0, 0, 0)).expect("MIDR lifts"),
        0x410f_d4b2
    );
    let plain = Cpu::new(f, Va::BITS39);
    assert!(
        mrs_value(&plain, (op1, crn, crm, op2)).is_err(),
        "no OS answers it"
    );
}

/// The FPSR flags lifted code raises through `system::FP_RAISE`, and the intrinsics of `system::InterpIntrinsics`.
#[derive(Default)]
struct Raised(u32);

impl interp::Intrinsics for Raised {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, interp::Error> {
        if name == system::FP_RAISE {
            self.0 |= args[0] as u32;
            return Ok(0);
        }
        // the vector FP intrinsics' values are the runtime's (abi.h rl_vf*); these tests look at where blocks go
        if relift_cpu_arm64::lift::native::VFP_NAMES.contains(&name) {
            return Ok(0);
        }
        system::InterpIntrinsics.call(name, args)
    }
}

/// Runs `word` with FPCR = FZ (the mode games run in) and returns how it ended: Some(trap code) when a guard sent it to a slow path.
fn trap_under_fz(word: u32, s: &mut State) -> Option<u32> {
    let mut m = mem();
    s.regs[regs::FPCR.index()] = 1u128 << 24;
    let b = lift(word, PC, &ALL).expect("lifts");
    match interp::run(&b, s, &mut m, &mut Raised::default())
        .expect("runs")
        .flow
    {
        Flow::Trap(code) => Some(code),
        _ => None,
    }
}

#[test]
fn fmov_fabs_and_fneg_never_leave_the_fast_path_under_fz() {
    // FMOV, FABS, FNEG of a register: scalar single and double, and the vector FABS and FNEG: no FPCR bit changes their result.
    for word in [
        0x1e204041u32, // fmov s1, s2
        0x1e20c041,    // fabs s1, s2
        0x1e214041,    // fneg s1, s2
        0x1e604041,    // fmov d1, d2
        0x1e60c041,    // fabs d1, d2
        0x1e614041,    // fneg d1, d2
        0x4ea0f841,    // fabs v1.4s, v2.4s
        0x6ea0f841,    // fneg v1.4s, v2.4s
    ] {
        let mut s = state();
        assert_eq!(
            trap_under_fz(word, &mut s),
            None,
            "{word:#010x} left for a slow path"
        );
    }
}

#[test]
fn full_register_divide_and_fused_add_lift_as_one_packed_operation_each() {
    for (word, name, operands) in [
        (0x6e22_fc20, "arm64.vfdiv32x4", 3),
        (0x4e22_cc20, "arm64.vfmuladd32x4", 4),
    ] {
        let block = lift(word, PC, &ALL).unwrap();
        let found = block
            .insts
            .iter()
            .filter_map(|i| match &i.op {
                relift_ir::Op::Intrinsic(c) if c.name == name => Some(c.args.len()),
                _ => None,
            })
            .collect::<Vec<_>>();
        assert_eq!(found, [operands], "{word:#010x}");
    }
}

#[test]
fn tolerant_arithmetic_stays_on_the_fast_path_under_fz_and_leaves_for_other_modes() {
    // Every operation of these is exact under FZ in the emitted code (abi.h) or flushes its operands (compares,
    // min/max); any other mode bit leaves.
    for word in [
        0x1e222820u32,
        0x1e220820,
        0x1f020c20,
        0x1e61c020,
        0x1e21c020, // scalar arithmetic
        0x4e22d420,
        0x4e22cc20,
        0x4f829020,
        0x6ea1f820,
        0x6e22dc20, // vector FADD, FMLA, FMUL by element, FSQRT, FMUL
        0x1e380020,
        0x9e780020,
        0x1e220020,
        0x1e22c020,
        0x1e624020, // FCVTZS, SCVTF, FCVT
        0x4e21d820,
        0x4ea1b820, // vector SCVTF, FCVTZS
        0x1e222020, // fcmp s1, s2
        0x1e202028, // fcmp s1, #0.0
        0x1e220420, // fccmp s1, s2, #0, eq
        0x1e622020, // fcmp d1, d2
        0x1e234841, // fmax s1, s2, s3
        0x1e237841, // fminnm s1, s2, s3
        0x2e23d441, // faddp v1.2s, v2.2s, v3.2s
        0x7e30d841, // faddp s1, v2.2s
        0x0ea0e841, // fcmlt v1.2s, v2.2s, #0.0
        0x6e23e441, // fcmge v1.4s, v2.4s, v3.4s
        0x6ea3e441, // fcmgt v1.4s, v2.4s, v3.4s
        0x5e21d841, // scvtf s1, s2
        0x7e21d841, // ucvtf s1, s2
        0x4f30e441, // scvtf v1.4s, v2.4s, #16
        0x4f38fc41, // fcvtzs v1.4s, v2.4s, #8
        0x5ea1b841, // fcvtzs s1, s2
        0x7ea3d441, // fabd s1, s2, s3
        0x5fa39041, // fmul s1, s2, v3.s[1]
        0x5fa31041, // fmla s1, s2, v3.s[1]
        0x6e30f841, // fmaxv s1, v2.4s
        0x4e23f441, // fmax v1.4s, v2.4s, v3.4s
        0x2e23f441, // fmaxp v1.2s, v2.2s, v3.2s
        0x1e25c041, // frintz s1, s2
        0x5ea1d841, // frecpe s1, s2
        0x2ea1d841, // frsqrte v1.2s, v2.2s
        0x4ea3fc41, // frsqrts v1.4s, v2.4s, v3.4s
        0x4e23fc41, // frecps v1.4s, v2.4s, v3.4s
    ] {
        let mut s = state();
        assert_eq!(
            trap_under_fz(word, &mut s),
            None,
            "{word:#010x} left for a slow path under FZ"
        );
        let mut s = state();
        let mut m = mem();
        s.regs[regs::FPCR.index()] = 1u128 << 23; // RMode bit
        let b = lift(word, PC, &ALL).expect("lifts");
        let flow = interp::run(&b, &mut s, &mut m, &mut Raised::default())
            .expect("runs")
            .flow;
        assert!(
            matches!(flow, Flow::Trap(c) if c == sail::SLOW_FPCR_FZ),
            "{word:#010x} {flow:?}"
        );
    }
}

#[test]
fn operations_not_exact_under_fz_leave_the_fast_path_under_fz() {
    for word in [
        0x1e274041u32, // frintx s1, s2: its IXC test sees the operand before the flush
        0x1ee32841,    // fadd h1, h2, h3: half precision follows FZ16
        0x7e616841,    // fcvtxn s1, d2
    ] {
        let mut s = state();
        assert_eq!(
            trap_under_fz(word, &mut s),
            Some(sail::SLOW_FPCR),
            "{word:#010x}"
        );
    }
}

const IDC: u32 = 0x80;

/// Runs `word` with the vector registers `v` (number, value) and FPCR `fpcr`; returns the state and the flags raised.
fn run_fp(word: u32, v: &[(u32, u128)], fpcr: u32) -> (State, u32) {
    let mut s = state();
    let mut m = mem();
    for &(n, x) in v {
        s.regs[regs::vreg(n).index()] = x;
    }
    s.regs[regs::FPCR.index()] = u128::from(fpcr);
    s.regs[regs::FP_FLAGS.index()] = 0;
    let b = lift(word, PC, &ALL).expect("lifts");
    let mut r = Raised::default();
    let flow = interp::run(&b, &mut s, &mut m, &mut r).expect("runs").flow;
    assert!(
        !matches!(flow, Flow::Trap(_)),
        "{word:#010x} fpcr {fpcr:#x}: {flow:?}"
    );
    (s, r.0)
}

fn nzcv(s: &State) -> u8 {
    [N, Z, C, V]
        .iter()
        .fold(0, |a, r| (a << 1) | (s.regs[r.index()] as u8 & 1))
}

const FZ: u32 = 1 << 24;

#[test]
fn compares_flush_denormal_operands_under_fz() {
    // fcmp s1, s2 and fcmp d1, d2: a denormal against a zero of the other sign.
    for (word, den, zero) in [
        (0x1e222020u32, 0x0000_0001u128, 0x8000_0000u128),
        (0x1e222020, 0x8040_0000, 0),
        (0x1e622020, 0x000f_ffff_ffff_ffff, 0x8000_0000_0000_0000),
    ] {
        let (s, f) = run_fp(word, &[(1, den), (2, zero)], FZ);
        assert_eq!(
            (nzcv(&s), f & IDC),
            (0b0110, IDC),
            "{word:#010x} {den:#x} FZ"
        );
        let (s, f) = run_fp(word, &[(1, den), (2, zero)], 0);
        let want = if den >> 31 & 1 == 1 && den < 1 << 32 {
            0b1000
        } else {
            0b0010
        };
        assert_eq!((nzcv(&s), f & IDC), (want, 0), "{word:#010x} {den:#x}");
    }
    // fcmp s1, #0.0 with a denormal; a NaN stays unordered and a normal compares as itself.
    let (s, _) = run_fp(0x1e202028, &[(1, 0x0000_0010)], FZ);
    assert_eq!(nzcv(&s), 0b0110);
    let (s, _) = run_fp(0x1e202028, &[(1, 0x7fc0_0000)], FZ);
    assert_eq!(nzcv(&s), 0b0011);
    let (s, f) = run_fp(0x1e202028, &[(1, 0x0080_0000)], FZ);
    assert_eq!((nzcv(&s), f & IDC), (0b0010, 0));
    // A signaling NaN against a denormal: unordered, IOC and IDC.
    let (s, f) = run_fp(0x1e222020, &[(1, 0x7f80_0001), (2, 0x0000_0001)], FZ);
    assert_eq!((nzcv(&s), f & (IDC | 1)), (0b0011, IDC | 1));
}

#[test]
fn vector_compares_flush_each_lane_under_fz() {
    // fcmgt v1.4s, v2.4s, v3.4s against zeros: lanes denormal, -denormal, 1.0, quiet NaN.
    let a = 0x7fc0_0000_3f80_0000_8000_0001_0000_0001u128;
    let (s, f) = run_fp(0x6ea3e441, &[(2, a), (3, 0)], FZ);
    assert_eq!(
        s.regs[regs::vreg(1).index()],
        0x0000_0000_ffff_ffff_0000_0000_0000_0000
    );
    assert_eq!(f & IDC, IDC);
    let (s, f) = run_fp(0x6ea3e441, &[(2, a), (3, 0)], 0);
    assert_eq!(
        s.regs[regs::vreg(1).index()],
        0x0000_0000_ffff_ffff_0000_0000_ffff_ffff
    );
    assert_eq!(f & IDC, 0);
    // fcmlt v1.2s, v2.2s, #0.0: -denormal is not below zero under FZ.
    let (s, _) = run_fp(0x0ea0e841, &[(2, 0x8000_0001_8000_0001)], FZ);
    assert_eq!(s.regs[regs::vreg(1).index()], 0);
    let (s, _) = run_fp(0x0ea0e841, &[(2, 0x8000_0001_8000_0001)], 0);
    assert_eq!(s.regs[regs::vreg(1).index()], 0xffff_ffff_ffff_ffff);
}

#[test]
fn min_and_max_flush_denormal_operands_under_fz() {
    let s1 = |s: &State| s.regs[regs::vreg(1).index()] as u32;
    // fmax s1, s2, s3: denormal against -0 gives +0 (the flushed operand) under FZ, the denormal without.
    let (s, f) = run_fp(0x1e234841, &[(2, 0x0040_0000), (3, 0x8000_0000)], FZ);
    assert_eq!((s1(&s), f & IDC), (0, IDC));
    let (s, _) = run_fp(0x1e234841, &[(2, 0x0040_0000), (3, 0x8000_0000)], 0);
    assert_eq!(s1(&s), 0x0040_0000);
    // fmin s1, s2, s3 (0x1e235841): -denormal against +0 gives -0.
    let (s, _) = run_fp(0x1e235841, &[(2, 0x8000_0005), (3, 0)], FZ);
    assert_eq!(s1(&s), 0x8000_0000);
    // fminnm s1, s2, s3: a quiet NaN against a denormal gives the flushed zero.
    let (s, _) = run_fp(0x1e237841, &[(2, 0x7fc0_0000), (3, 0x8000_0003)], FZ);
    assert_eq!(s1(&s), 0x8000_0000);
    let (s, _) = run_fp(0x1e237841, &[(2, 0x7fc0_0000), (3, 0x8000_0003)], 0);
    assert_eq!(s1(&s), 0x8000_0003);
    // A NaN operand is not changed by the flush: fmax gives the quieted signaling NaN.
    let (s, _) = run_fp(0x1e234841, &[(2, 0x0000_0001), (3, 0x7f80_0001)], FZ);
    assert_eq!(s1(&s), 0x7fc0_0001);
}

#[test]
fn estimates_and_steps_flush_under_fz() {
    const UFC: u32 = 0x08;
    const DZC: u32 = 0x02;
    let s1 = |s: &State| s.regs[regs::vreg(1).index()] as u32;
    // frecpe s1, s2 of 2^127: a zero and UFC under FZ, a denormal estimate of 2^-127 without.
    let (s, f) = run_fp(0x5ea1d841, &[(2, 0x7f00_0000)], FZ);
    assert_eq!((s1(&s), f & UFC), (0, UFC));
    let (s, f) = run_fp(0x5ea1d841, &[(2, 0xff00_0000)], FZ);
    assert_eq!((s1(&s), f & UFC), (0x8000_0000, UFC));
    let (s, f) = run_fp(0x5ea1d841, &[(2, 0x7f00_0000)], 0);
    assert_eq!((s1(&s), f & UFC), (0x003f_e000, 0));
    // Just below 2^126 the estimate stays normal under FZ.
    let (s, _) = run_fp(0x5ea1d841, &[(2, 0x7e7f_ffff)], FZ);
    assert_ne!(s1(&s), 0);
    // frecpe of a denormal: the infinity of its sign with DZC and IDC under FZ.
    let (s, f) = run_fp(0x5ea1d841, &[(2, 0x8000_0010)], FZ);
    assert_eq!((s1(&s), f & (DZC | IDC)), (0xff80_0000, DZC | IDC));
    // frsqrte v1.2s, v2.2s: a denormal lane is a zero under FZ (+infinity, DZC).
    let (s, f) = run_fp(0x2ea1d841, &[(2, 0x3f80_0000_0000_0001)], FZ);
    assert_eq!(
        s.regs[regs::vreg(1).index()] as u64 & 0xffff_ffff,
        0x7f80_0000
    );
    assert_eq!(f & (DZC | IDC), DZC | IDC);
    let (s, _) = run_fp(0x2ea1d841, &[(2, 0x3f80_0000_0000_0001)], 0);
    assert_ne!(
        s.regs[regs::vreg(1).index()] as u64 & 0xffff_ffff,
        0x7f80_0000
    );
    // frecps v1.4s, v2.4s, v3.4s: a denormal times an infinity is 0 * inf under FZ, which gives 2.0.
    let (s, _) = run_fp(0x4e23fc41, &[(2, 1), (3, 0x7f80_0000)], FZ);
    assert_eq!(s1(&s), 0x4000_0000);
    let (s, _) = run_fp(0x4e23fc41, &[(2, 1), (3, 0x7f80_0000)], 0);
    assert_eq!(s1(&s), 0xff80_0000);
}

#[test]
fn rmif_rotates_and_sets_only_the_masked_flags() {
    for value in [0x8421_c639_5af0_1e2du64, 1, 1 << 63, u64::MAX, 0] {
        for shift in 0..64u32 {
            for mask in 0..16u32 {
                for old in [0u32, 0b1111, 0b1010] {
                    let mut s = state();
                    setx(&mut s, 7, value);
                    for (bit, r) in [(3, N), (2, Z), (1, C), (0, V)] {
                        s.regs[r.index()] = u128::from(old >> bit & 1);
                    }
                    step(
                        0xba00_0400 | (shift << 15) | (7 << 5) | mask,
                        &mut s,
                        &mut mem(),
                    );
                    let new = value.rotate_right(shift) as u32 & 0xf;
                    let want = (new & mask) | (old & !mask);
                    assert_eq!(
                        flags(&s),
                        [3, 2, 1, 0].map(|bit| u128::from(want >> bit & 1)),
                        "value {value:#x} shift {shift} mask {mask:#x} old {old:#x}"
                    );
                }
            }
        }
    }
}
