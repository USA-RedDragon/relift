//! The C ABI of the frontend: every primitive the Sail model declares is
//! in [`PRIMITIVES`] with the arity the lifter calls it with and has a
//! prototype in the header, intrinsics become calls with the context, and
//! [`prepare`] turns slow-path guards into branches and the unwind into a
//! pending return.

use std::collections::BTreeMap;

use relift_cpu_avm2::frontend::{
    Avm2, BODY, FMOD, HEADER_NAME, PRIMITIVES, TRAP_UNWIND, header, prepare, primitive,
};
use relift_cpu_avm2::lift::regs;
use relift_cpu_avm2::{Module, SLOW, Site, lift_body, verify};
use relift_guest::{Frontend, Home};
use relift_ir::{Flow, Next, Op};
use swf::avm2::types::{AbcFile, ConstantPool, Index, Method, MethodBody, MethodFlags};

#[test]
fn the_committed_header_is_generated() {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../runtime/guests/flash/include/rl_avm2.h");
    let want = header();
    let have = std::fs::read_to_string(&path).expect("reads the header");
    assert!(
        have == want,
        "{} does not match the generated header",
        path.display()
    );
}

fn sail_primitives() -> BTreeMap<String, usize> {
    let sail = include_str!("../sail/avm2.sail");
    let mut out = BTreeMap::new();
    for line in sail.lines() {
        let Some(rest) = line.strip_prefix("val rl_avm2_") else {
            continue;
        };
        let (name, ty) = rest.split_once(" : ").expect("a val line has a type");
        let args = ty.split(" -> ").next().unwrap_or("");
        out.insert(format!("rl_avm2_{name}"), args.matches("int").count());
    }
    out
}

#[test]
fn every_sail_primitive_is_declared_with_its_arity() {
    let sail = sail_primitives();
    assert_eq!(sail.len(), 128, "{sail:?}");
    for (name, n) in &sail {
        let args = primitive(name).unwrap_or_else(|| panic!("{name} is not in PRIMITIVES"));
        assert_eq!(args.len(), *n, "{name}");
    }
    let extra: Vec<&str> = PRIMITIVES
        .iter()
        .map(|(n, _)| *n)
        .filter(|n| !sail.contains_key(*n))
        .collect();
    assert_eq!(extra, ["rl_avm2_catch_match", "rl_avm2_take_exception"]);
    let h = header();
    for (name, args) in PRIMITIVES {
        let mut params = vec!["rl_ctx *c".to_string()];
        params.extend(args.iter().map(|a| format!("uint32_t {a}")));
        let proto = format!("uint32_t {name}({});", params.join(", "));
        assert!(h.contains(&proto), "{proto}");
    }
    assert!(h.contains("static inline uint64_t rl_es_fmod(uint64_t a, uint64_t b)"));
}

#[test]
fn intrinsics_are_calls_with_the_context() {
    let fe = Avm2::new(4);
    assert_eq!(
        fe.intrinsic("rl_avm2_getslot", &["1".into(), "2".into(), "3".into()]),
        Some("rl_avm2_getslot(c, (uint32_t)(1), (uint32_t)(2), (uint32_t)(3))".into())
    );
    assert_eq!(
        fe.intrinsic(FMOD, &["a".into(), "b".into()]),
        Some("rl_es_fmod(a, b)".into())
    );
    assert_eq!(fe.intrinsic("rl_avm2_getslot", &["1".into()]), None);
    assert_eq!(fe.intrinsic("rl_avm2_nope", &[]), None);
    assert_eq!(fe.abi_headers(), [HEADER_NAME]);
    assert_eq!(fe.intrinsic_list().len(), PRIMITIVES.len() + 1);
    assert_eq!(fe.trap(TRAP_UNWIND), "RL_PENDING");
    assert_eq!(
        fe.home(regs::domain_base(4)),
        Home::Field("c->dm_base".into())
    );
    assert_eq!(
        fe.home(regs::domain_len(4)),
        Home::Field("c->dm_len".into())
    );
    assert_eq!(fe.home(regs::tag(3)), Home::Field("c->w[3].tag".into()));
    assert_eq!(
        fe.home(regs::payload(2)),
        Home::Field("c->w[2].payload".into())
    );
}

/// `getlocal0; pushscope; getlocal1; getlocal1; add_i; returnvalue`.
fn adder() -> Module {
    use swf::avm2::types::Op;
    let ops = [
        Op::GetLocal { index: 0 },
        Op::PushScope,
        Op::GetLocal { index: 1 },
        Op::GetLocal { index: 1 },
        Op::AddI,
        Op::ReturnValue,
    ];
    let mut code = Vec::new();
    for op in &ops {
        swf::avm2::write::Writer::new(&mut code)
            .write_op(op)
            .expect("writes an op");
    }
    let abc = AbcFile {
        major_version: 46,
        minor_version: 16,
        constant_pool: ConstantPool {
            ints: Vec::new(),
            uints: Vec::new(),
            doubles: Vec::new(),
            strings: Vec::new(),
            namespaces: Vec::new(),
            namespace_sets: Vec::new(),
            multinames: Vec::new(),
        },
        methods: vec![Method {
            name: Index::new(0),
            params: Vec::new(),
            return_type: Index::new(0),
            flags: MethodFlags::empty(),
            body: None,
        }],
        metadata: Vec::new(),
        instances: Vec::new(),
        classes: Vec::new(),
        scripts: Vec::new(),
        method_bodies: vec![MethodBody {
            method: Index::new(0),
            max_stack: 2,
            num_locals: 2,
            init_scope_depth: 0,
            max_scope_depth: 1,
            code,
            exceptions: Vec::new(),
            traits: Vec::new(),
        }],
    };
    let mut bytes = Vec::new();
    swf::avm2::write::Writer::new(&mut bytes)
        .write(abc)
        .expect("writes the abc");
    Module::read(&bytes).expect("reads back")
}

#[test]
fn prepare_turns_guards_into_branches() {
    let m = adder();
    let v = verify(&m, 0).expect("verifies");
    let slots = v.num_locals + v.max_stack + v.scope_limit;
    let lifted = lift_body(&m, 0, &v, 0x1000).expect("lifts");
    let add = v.instructions[4].offset;
    let pc = Site::Insn(add).address(0x1000);
    assert!(
        lifted[&pc]
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Guard(..)))
    );
    let blocks = prepare(lifted, slots, slots + 3, 0x1000).expect("prepares");
    for b in blocks.values() {
        assert!(
            !b.insts.iter().any(|i| matches!(i.op, Op::Guard(..))),
            "{b:?}"
        );
        assert_eq!(b.regs, regs::window(slots + 3));
    }
    match blocks[&pc].exit.next {
        Next::Select {
            taken, not_taken, ..
        } => {
            assert_eq!(taken, pc | SLOW);
            assert_eq!(not_taken, pc | BODY);
        }
        n => panic!("{n:?}"),
    }
    assert!(blocks.contains_key(&(pc | SLOW)));
    assert!(blocks.contains_key(&(pc | BODY)));
    let unwind = Site::Unwind.address(0x1000);
    assert_eq!(blocks[&unwind].exit.flow, Flow::Trap(TRAP_UNWIND));
    assert_eq!(Site::of(pc | SLOW, 0x1000), Some(Site::Slow(add)));
    assert_eq!(Site::of(pc | BODY, 0x1000), None);
}
