//! Hand-assembled methods: what javac never emits (swap), what CLDC
//! excludes (jsr, ret, jsr_w, invokedynamic), the switch padding at every
//! alignment, the stack pass and its checks, and the resolved forms of the
//! object operations under a fake resolver.

use relift_cpu_jvm::{
    Const, Frame, InitAt, Invoke, LiftError, Link, Operand, Pool, Resolver, Sig, StackError,
    StaticField, Target, Type, decode, depths, lift, regs,
};
use relift_guest::Frontend;
use relift_ir::interp::{self, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Next, Op};

struct Fake {
    resolve: bool,
}

impl Pool for Fake {
    fn constant(&self, i: u16) -> Option<Const> {
        Some(match i {
            1 => Const::Int(-5),
            2 => Const::Long(0x1_0000_0002),
            3 => Const::String,
            4 => Const::Class,
            _ => return None,
        })
    }
    fn field_type(&self, i: u16) -> Option<Type> {
        Some(match i {
            10 => Type::Int,
            11 => Type::Long,
            12 => Type::Byte,
            13 => Type::Char,
            _ => return None,
        })
    }
    fn method_sig(&self, i: u16) -> Option<Sig> {
        Some(match i {
            20 => Sig {
                args: 3,
                ret: Type::Long,
            },
            21 => Sig {
                args: 0,
                ret: Type::Void,
            },
            _ => return None,
        })
    }
}

impl Resolver for Fake {
    fn class(&self, i: u16) -> Result<u32, Link> {
        if self.resolve {
            Ok(u32::from(i) + 100)
        } else {
            Err(Link { kind: 1, name: 77 })
        }
    }
    fn array_class(&self, i: u16) -> Result<u32, Link> {
        self.class(i).map(|c| c + 1000)
    }
    fn primitive_array(&self, t: u8) -> Result<u32, Link> {
        Ok(u32::from(t))
    }
    fn instance_field(&self, i: u16) -> Result<u32, Link> {
        if self.resolve {
            Ok(u32::from(i) * 4)
        } else {
            Err(Link { kind: 2, name: 78 })
        }
    }
    fn static_field(&self, i: u16) -> Result<StaticField, Link> {
        Ok(StaticField {
            addr: 0x400 + u64::from(i) * 8,
            init: Some(55),
        })
    }
    fn method(&self, k: Invoke, i: u16) -> Result<Target, Link> {
        if !self.resolve {
            return Err(Link { kind: 3, name: 79 });
        }
        Ok(match k {
            Invoke::Virtual => Target::Virtual(3),
            Invoke::Interface => Target::Interface { iface: 9, slot: 2 },
            _ => Target::Direct(0x5000 + u64::from(i)),
        })
    }
    fn string(&self, _i: u16) -> Result<u32, Link> {
        Ok(42)
    }
    fn init(&self, _at: InitAt, _i: u16) -> Option<u32> {
        Some(66)
    }
}

const YES: Fake = Fake { resolve: true };
const NO: Fake = Fake { resolve: false };

fn frame(stack: u16) -> Frame {
    Frame { locals: 2, stack }
}

fn calls(b: &relift_ir::Block) -> Vec<(&'static str, usize)> {
    b.insts
        .iter()
        .filter_map(|x| match &x.op {
            Op::Intrinsic(c) if c.name != "rl_j_pending" => Some((c.name, c.args.len())),
            _ => None,
        })
        .collect()
}

type Case = (&'static [u8], u16, Vec<(&'static str, usize)>);

struct NoCalls;

impl Intrinsics for NoCalls {
    fn call(&mut self, n: &'static str, _a: &[u128]) -> Result<u128, interp::Error> {
        Err(interp::Error::UnknownIntrinsic(n))
    }
}

fn run(code: &[u8], at: usize, depth: u16, st: &mut State) -> interp::Outcome {
    let l = lift(code, at, 0x100 + at as u64, frame(6), depth, &YES).unwrap();
    let mut mem = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    interp::run(&l.block, st, &mut mem, &mut NoCalls).unwrap()
}

#[test]
fn swap_and_the_dup_forms_move_slots() {
    let code = [0x5f, 0x5e, 0x5b, 0x5d];
    let s = |i: u16| regs::stack(2, i).index();
    let mut st = State::new(regs::frame(2, 6).len());
    for i in 0..4 {
        st.regs[s(i)] = 10 + u128::from(i);
    }
    run(&code, 0, 4, &mut st);
    assert_eq!(&st.regs[s(0)..s(4)], &[10, 11, 13, 12]);
    run(&code, 1, 4, &mut st);
    assert_eq!(&st.regs[s(0)..s(6)], &[13, 12, 10, 11, 13, 12]);
    let mut st = State::new(regs::frame(2, 6).len());
    for i in 0..3 {
        st.regs[s(i)] = 1 + u128::from(i);
    }
    run(&code, 2, 3, &mut st);
    assert_eq!(&st.regs[s(0)..s(4)], &[3, 1, 2, 3]);
    let mut st = State::new(regs::frame(2, 6).len());
    for i in 0..3 {
        st.regs[s(i)] = 1 + u128::from(i);
    }
    run(&code, 3, 3, &mut st);
    assert_eq!(&st.regs[s(0)..s(5)], &[2, 3, 1, 2, 3]);
    let i = decode(&code, 0, Some(&YES)).unwrap();
    assert_eq!((i.name, i.effect), ("swap", Some((2, 0))));
    let i = decode(&code, 1, Some(&YES)).unwrap();
    assert_eq!((i.name, i.effect), ("dup2_x2", Some((4, 2))));
}

#[test]
fn cldc_excluded_opcodes_decode_and_refuse() {
    for (code, name, len) in [
        (vec![0xa8, 0, 5], "jsr", 3),
        (vec![0xa9, 1], "ret", 2),
        (vec![0xc9, 0, 0, 0, 5], "jsr_w", 5),
        (vec![0xba, 0, 3, 0, 0], "invokedynamic", 5),
        (vec![0xc4, 0xa9, 1, 0], "ret_w", 4),
    ] {
        let i = decode(&code, 0, None).unwrap();
        assert_eq!((i.name, i.len, i.refused), (name, len, true));
        assert_eq!(
            lift(&code, 0, 0, frame(4), 0, &YES).err(),
            Some(LiftError::Refused(name))
        );
    }
    let code = [0xa8, 0, 3, 0xb1];
    assert_eq!(
        depths(&code, 4, &YES, &[], None),
        Err(StackError::Refused(0, "jsr"))
    );
}

#[test]
fn undefined_opcodes_do_not_decode() {
    for op in 0xcau8..=0xff {
        assert!(decode(&[op, 0, 0, 0], 0, None).is_err(), "{op:#x}");
    }
    assert!(decode(&[0xc4, 0x60, 0, 0], 0, None).is_err());
}

#[test]
fn switch_padding_follows_the_method_start() {
    for at in 0..4usize {
        let mut code = vec![0u8; at];
        code.push(0xaa);
        while code.len() % 4 != 0 {
            code.push(0xee);
        }
        let base = code.len();
        for v in [40i32, 1, 3, 20, 24, 28] {
            code.extend_from_slice(&v.to_be_bytes());
        }
        let i = decode(&code, at, None).unwrap();
        assert_eq!(i.len as usize, base + 24 - at, "at {at}");
        assert_eq!(
            i.operands,
            vec![
                Operand::Target(40),
                Operand::Case(1, 20),
                Operand::Case(2, 24),
                Operand::Case(3, 28)
            ]
        );
        assert!(!i.falls);
        let mut lk = vec![0u8; at];
        lk.push(0xab);
        while lk.len() % 4 != 0 {
            lk.push(0);
        }
        let lbase = lk.len();
        for v in [16i32, 2, -9, 30, 70000, 34] {
            lk.extend_from_slice(&v.to_be_bytes());
        }
        let i = decode(&lk, at, None).unwrap();
        assert_eq!(i.len as usize, lbase + 24 - at);
        assert_eq!(
            i.operands[1..],
            [Operand::Case(-9, 30), Operand::Case(70000, 34)]
        );
    }
}

#[test]
fn a_switch_jumps_to_its_matching_case() {
    let mut code = vec![0x1a, 0xaa, 0, 0];
    for v in [100i32, 5, 6, 200, 300] {
        code.extend_from_slice(&v.to_be_bytes());
    }
    for (key, want) in [
        (5u128, 0x101 + 200),
        (6, 0x101 + 300),
        (7, 0x101 + 100),
        (0xffff_ffff, 0x101 + 100),
    ] {
        let mut st = State::new(regs::frame(2, 6).len());
        st.regs[regs::stack(2, 0).index()] = key;
        let out = run(&code, 1, 1, &mut st);
        assert_eq!(out.next, want, "key {key}");
    }
}

#[test]
fn the_stack_pass_finds_depths_and_checks_them() {
    let code = [0x04, 0x05, 0x9f, 0, 8, 0x10, 9, 0xa7, 0, 4, 0x08, 0xac];
    let d = depths(&code, 2, &YES, &[], None).unwrap();
    let at: Vec<(usize, u16)> = (0..code.len())
        .filter_map(|i| d.get(i).map(|v| (i, v)))
        .collect();
    assert_eq!(
        at,
        vec![(0, 0), (1, 1), (2, 2), (5, 0), (7, 1), (10, 0), (11, 1)]
    );
    assert_eq!(d.get(11), Some(1));
    assert!(depths(&code, 2, &YES, &[], Some(&[(9, 0), (11, 1)])).is_err());
    assert!(depths(&code, 2, &YES, &[], Some(&[(11, 1)])).is_ok());
    assert_eq!(
        depths(&code, 2, &YES, &[], Some(&[(11, 0)])),
        Err(StackError::Frame(11, 0, 1))
    );
    assert_eq!(
        depths(&code, 1, &YES, &[], None),
        Err(StackError::Overflow(1))
    );
    assert_eq!(
        depths(&[0x57, 0xb1], 2, &YES, &[], None),
        Err(StackError::Underflow(0))
    );
    assert!(matches!(
        depths(&[0x03, 0x99, 0, 5, 0x04, 0x04, 0xb1], 2, &YES, &[], None),
        Err(StackError::Mismatch(6, ..))
    ));
    assert_eq!(
        depths(&[0xb4, 0, 99, 0xac], 2, &YES, &[], None),
        Err(StackError::Untyped(0))
    );
    let d = depths(&[0x2a, 0xbf, 0x57, 0xb1], 2, &YES, &[2], None).unwrap();
    assert_eq!((d.get(0), d.get(1), d.get(2)), (Some(0), Some(1), Some(1)));
}

#[test]
fn field_access_is_a_null_check_and_a_load_or_store() {
    let get = [0xb4, 0, 12];
    let i = decode(&get, 0, Some(&YES)).unwrap();
    assert_eq!(i.effect, Some((1, 0)));
    let l = lift(&get, 0, 0x100, frame(4), 1, &YES).unwrap();
    assert!(l.block.insts.iter().any(|x| matches!(x.op, Op::Guard(..))));
    assert!(
        l.block
            .insts
            .iter()
            .any(|x| matches!(x.op, Op::Load { .. }))
    );
    let mut st = State::new(regs::frame(2, 4).len());
    st.regs[regs::stack(2, 0).index()] = 0x10;
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 0x100],
    };
    mem.bytes[0x10 + 48] = 0x80;
    interp::run(&l.block, &mut st, &mut mem, &mut NoCalls).unwrap();
    assert_eq!(st.regs[regs::stack(2, 0).index()], 0xffff_ff80);
    let out = interp::run(
        &l.block,
        &mut State::new(regs::frame(2, 4).len()),
        &mut mem,
        &mut NoCalls,
    )
    .unwrap();
    assert_eq!(out.flow, Flow::Trap(relift_cpu_jvm::TRAP_NULL));
    let put = [0xb5, 0, 11];
    assert_eq!(decode(&put, 0, Some(&YES)).unwrap().effect, Some((3, -3)));
    let l = lift(&put, 0, 0x100, frame(4), 3, &YES).unwrap();
    assert!(
        l.block
            .insts
            .iter()
            .any(|x| matches!(x.op, Op::Store { .. }))
    );
    let ps = [0xb3, 0, 10];
    let l = lift(&ps, 0, 0x100, frame(4), 1, &YES).unwrap();
    assert_eq!(calls(&l.block), vec![("rl_j_class_init", 1)]);
    let l = lift(&get, 0, 0x100, frame(4), 1, &NO).unwrap();
    assert_eq!(calls(&l.block), vec![("rl_j_throw_linkage", 2)]);
    assert_eq!(l.block.exit.flow, Flow::Trap(relift_cpu_jvm::TRAP_THROW));
}

#[test]
fn invokes_are_calls_with_resolved_targets() {
    let st = [0xb8, 0, 20];
    let i = decode(&st, 0, Some(&YES)).unwrap();
    assert_eq!(i.effect, Some((3, -1)));
    let l = lift(&st, 0, 0x100, frame(4), 3, &YES).unwrap();
    assert_eq!(
        l.block.exit.next,
        Next::Select {
            cond: match l.block.exit.next {
                Next::Select { cond, .. } => cond,
                _ => panic!("no pending test"),
            },
            taken: 0x100 | relift_cpu_jvm::PENDING,
            not_taken: 0x5014,
        }
    );
    assert_eq!(
        l.block.exit.flow,
        Flow::Call {
            ret: 0x103 | relift_cpu_jvm::CONT
        }
    );
    let c = l.call.unwrap();
    assert_eq!((c.args_at, c.args, c.ret), (0, 3, 2));
    let cont = l.cont.unwrap();
    assert_eq!(cont.pc, 0x103 | relift_cpu_jvm::CONT);
    assert_eq!(cont.exit.next, Next::Const(0x103));
    assert_eq!(calls(&l.block), vec![("rl_j_class_init", 1)]);
    let v = [0xb6, 0, 21];
    let l = lift(&v, 0, 0x100, frame(4), 2, &YES).unwrap();
    assert!(matches!(l.block.exit.next, Next::Dynamic(_)));
    assert_eq!(calls(&l.block), vec![("rl_j_vcall_target", 2)]);
    assert_eq!(l.block.exit.flow, Flow::Call { ret: 0x103 });
    assert!(l.cont.is_none());
    assert_eq!(l.call.unwrap().args_at, 1);
    let ii = [0xb9, 0, 21, 1, 0];
    let l = lift(&ii, 0, 0x100, frame(4), 1, &YES).unwrap();
    assert_eq!(calls(&l.block), vec![("rl_j_icall_target", 3)]);
    assert_eq!(l.len, 5);
    let l = lift(&v, 0, 0x100, frame(4), 1, &NO).unwrap();
    assert_eq!(calls(&l.block), vec![("rl_j_throw_linkage", 2)]);
}

#[test]
fn class_and_constant_operations_call_the_runtime() {
    let cases: [Case; 10] = [
        (
            &[0xbb, 0, 5],
            0,
            vec![("rl_j_class_init", 1), ("rl_j_new", 1)],
        ),
        (&[0xbc, 10], 1, vec![("rl_j_array_new", 2)]),
        (&[0xbd, 0, 5], 1, vec![("rl_j_array_new", 2)]),
        (&[0xc5, 0, 5, 3], 3, vec![("rl_j_array_new_multi", 5)]),
        (&[0xc0, 0, 5], 1, vec![("rl_j_checkcast", 2)]),
        (&[0xc1, 0, 5], 1, vec![("rl_j_instanceof", 2)]),
        (&[0xbe], 1, vec![("rl_j_array_length", 1)]),
        (&[0x53], 3, vec![("rl_j_astore_ref", 3)]),
        (&[0x31], 2, vec![("rl_j_element", 3)]),
        (&[0x12, 3], 0, vec![("rl_j_string", 1)]),
    ];
    for (code, d, want) in cases {
        let l = lift(code, 0, 0x100, frame(6), d, &YES).unwrap();
        assert_eq!(calls(&l.block), want, "{:#x}", code[0]);
    }
    let l = lift(&[0x13, 0, 4], 0, 0x100, frame(4), 0, &YES).unwrap();
    assert_eq!(calls(&l.block), vec![("rl_j_class_object", 1)]);
    for (code, d, name) in [
        (&[0xbf][..], 1, "rl_j_throw"),
        (&[0xc2], 1, "rl_j_monitor_enter"),
        (&[0xc3], 1, "rl_j_monitor_exit"),
    ] {
        let l = lift(code, 0, 0x100, frame(4), d, &YES).unwrap();
        assert_eq!(calls(&l.block), vec![(name, 1)]);
    }
    let l = lift(&[0xbb, 0, 5], 0, 0x100, frame(4), 0, &NO).unwrap();
    assert_eq!(calls(&l.block), vec![("rl_j_throw_linkage", 2)]);
    let mut st = State::new(regs::frame(2, 6).len());
    run(&[0x14, 0, 2], 0, 0, &mut st);
    assert_eq!(
        &st.regs[regs::stack(2, 0).index()..regs::stack(2, 2).index()],
        &[2, 1]
    );
    run(&[0x12, 1], 0, 0, &mut st);
    assert_eq!(st.regs[regs::stack(2, 0).index()], 0xffff_fffb);
    assert!(lift(&[0x12, 2], 0, 0x100, frame(4), 0, &YES).is_err());
}

#[test]
fn calls_that_can_throw_leave_for_the_pending_path() {
    let l = lift(&[0xbb, 0, 5], 0, 0x100, frame(4), 0, &YES).unwrap();
    assert!(
        l.block
            .insts
            .iter()
            .any(|x| matches!(&x.op, Op::Intrinsic(c) if c.name == "rl_j_pending"))
    );
    assert!(matches!(
        l.block.exit.next,
        Next::Select { taken, not_taken: 0x103, .. } if taken == 0x100 | relift_cpu_jvm::PENDING
    ));
    let v = lift(&[0xb6, 0, 21], 0, 0x100, frame(4), 2, &YES).unwrap();
    assert!(matches!(v.block.exit.next, Next::Dynamic(_)));
    let i = lift(&[0xc1, 0, 5], 0, 0x100, frame(4), 1, &YES).unwrap();
    assert_eq!(i.block.exit.next, Next::Const(0x103));
    let a = lift(&[0x60], 0, 0x100, frame(4), 2, &YES).unwrap();
    assert_eq!(a.block.exit.next, Next::Const(0x101));
}

#[test]
fn every_emitted_runtime_call_is_in_the_table() {
    for p in relift_cpu_jvm::PRIMS {
        assert!(p.name.starts_with("rl_j_"), "{}", p.name);
    }
    let names: Vec<&str> = relift_cpu_jvm::PRIMS.iter().map(|p| p.name).collect();
    let readme =
        std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/README.md")).unwrap();
    for n in &names {
        assert!(readme.contains(&format!("`{n}`")), "README lacks {n}");
    }
}

#[test]
fn the_frontend_homes_slots_and_names_calls() {
    let code = [0x1a, 0x1b, 0x60, 0xac];
    let d = depths(&code, 2, &YES, &[], None).unwrap();
    let f = relift_cpu_jvm::Jvm {
        code: &code,
        base: 0x2000,
        frame: Frame {
            locals: 2,
            stack: 2,
        },
        depths: &d,
        resolver: &YES,
    };
    let b = f.lift(&[], 0x2002).unwrap();
    assert_eq!(b.pc, 0x2002);
    assert!(f.lift(&[], 0x2003).is_ok());
    assert!(f.lift(&[], 0x2004).is_err());
    assert_eq!(
        f.home(regs::local(1)),
        relift_guest::Home::Field("c->l[1]".into())
    );
    assert_eq!(
        f.home(regs::stack(2, 1)),
        relift_guest::Home::Field("c->s[1]".into())
    );
    assert_eq!(
        f.home(regs::res(2, 2)),
        relift_guest::Home::Field("c->res".into())
    );
    let s = |v: &[&str]| v.iter().map(|x| x.to_string()).collect::<Vec<String>>();
    for (name, args, want) in [
        (
            "rl_j_array_new_multi",
            s(&["7", "2", "x", "y"]),
            "rl_j_array_new_multi(e, rl_j_classes[7], 2, (const int32_t[]){x, y})",
        ),
        ("rl_j_new", s(&["5"]), "rl_j_new(e, rl_j_classes[5])"),
        (
            "rl_j_instanceof",
            s(&["r", "5"]),
            "rl_j_instanceof(r, rl_j_classes[5])",
        ),
        (
            "rl_j_checkcast",
            s(&["r", "5"]),
            "rl_j_checkcast(e, r, rl_j_classes[5])",
        ),
        (
            "rl_j_icall_target",
            s(&["r", "9", "2"]),
            "rl_j_icall_target(e, r, rl_j_classes[9], 2)",
        ),
        (
            "rl_j_class_init",
            s(&["5"]),
            "(rl_j_class_ready(rl_j_classes[5]) ? (void)0 : rl_j_class_init(e, rl_j_classes[5]))",
        ),
        (
            "rl_j_throw_linkage",
            s(&["3", "11"]),
            "rl_j_throw_linkage(e, 3, rl_j_link_names[11])",
        ),
        ("rl_j_pending", s(&[]), "(e->exc != 0)"),
        (
            "rl_j_astore_ref",
            s(&["a", "i", "v"]),
            "rl_j_astore_ref(e, a, i, v)",
        ),
    ] {
        assert_eq!(f.intrinsic(name, &args).as_deref(), Some(want), "{name}");
    }
    assert!(
        f.intrinsic("rl_j_element", &s(&["a", "i", "4"]))
            .unwrap()
            .contains("rl_j_element(e, a, i, 4)")
    );
    let p = f.lift(&[], 0x2002 | relift_cpu_jvm::PENDING).unwrap();
    assert_eq!(p.exit.flow, Flow::Trap(relift_cpu_jvm::TRAP_THROW));
    assert_eq!(f.intrinsic("memcpy", &[]), None);
}
