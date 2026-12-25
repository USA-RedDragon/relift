use std::path::Path;

use relift_cpu_avm2::{EdgeKind, Module, Refusal, Verified, effect, verify};
use swf::avm2::types::{
    AbcFile, ConstantPool, Exception, Index, LookupSwitch, Method, MethodBody, MethodFlags,
    Multiname, Namespace, Op,
};
use swf::avm2::write::Writer;

fn code(ops: &[Op]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut w = Writer::new(&mut out);
    for op in ops {
        w.write_op(op).expect("write op");
    }
    out
}

struct Body {
    ops: Vec<Op>,
    max_stack: u32,
    num_locals: u32,
    max_scope: u32,
    exceptions: Vec<Exception>,
    flags: MethodFlags,
}

impl Body {
    fn new(ops: Vec<Op>) -> Body {
        Body {
            ops,
            max_stack: 8,
            num_locals: 1,
            max_scope: 4,
            exceptions: Vec::new(),
            flags: MethodFlags::empty(),
        }
    }
}

fn pool() -> ConstantPool {
    ConstantPool {
        ints: Vec::new(),
        uints: Vec::new(),
        doubles: Vec::new(),
        strings: vec![b"x".to_vec(), b"urn".to_vec()],
        namespaces: vec![Namespace::Package(Index::new(2))],
        namespace_sets: vec![vec![Index::new(1)]],
        multinames: vec![
            Multiname::QName {
                namespace: Index::new(1),
                name: Index::new(1),
            },
            Multiname::MultinameL {
                namespace_set: Index::new(1),
            },
            Multiname::RTQNameL,
            Multiname::RTQName {
                name: Index::new(1),
            },
        ],
    }
}

const QNAME: u32 = 1;
const MULTINAME_L: u32 = 2;
const RTQNAME_L: u32 = 3;
const RTQNAME: u32 = 4;

fn module(body: Body) -> Module {
    let abc = AbcFile {
        major_version: 46,
        minor_version: 16,
        constant_pool: pool(),
        methods: vec![Method {
            name: Index::new(0),
            params: Vec::new(),
            return_type: Index::new(0),
            flags: body.flags,
            body: None,
        }],
        metadata: Vec::new(),
        instances: Vec::new(),
        classes: Vec::new(),
        scripts: Vec::new(),
        method_bodies: vec![MethodBody {
            method: Index::new(0),
            max_stack: body.max_stack,
            num_locals: body.num_locals,
            init_scope_depth: 1,
            max_scope_depth: 1 + body.max_scope,
            code: code(&body.ops),
            exceptions: body.exceptions,
            traits: Vec::new(),
        }],
    };
    let mut bytes = Vec::new();
    Writer::new(&mut bytes).write(abc).expect("write abc");
    Module::read(&bytes).expect("read back")
}

fn run(body: Body) -> Result<Verified, Refusal> {
    verify(&module(body), 0).map_err(|e| e.refusal)
}

fn refusal(body: Body) -> Refusal {
    run(body).expect_err("refused")
}

fn heights(v: &Verified) -> Vec<(u32, u32, u32)> {
    v.instructions
        .iter()
        .map(|i| (i.offset, i.stack_in, i.scope_in))
        .collect()
}

fn mn(i: u32) -> Index<Multiname> {
    Index::new(i)
}

#[test]
fn straight_line_heights() {
    let v = run(Body::new(vec![
        Op::GetLocal { index: 0 },
        Op::PushScope,
        Op::PushTrue,
        Op::PushFalse,
        Op::Swap,
        Op::Pop,
        Op::Dup,
        Op::Add,
        Op::Pop,
        Op::PopScope,
        Op::ReturnVoid,
    ]))
    .expect("verifies");
    assert_eq!(
        heights(&v),
        vec![
            (0, 0, 0),
            (1, 1, 0),
            (2, 0, 1),
            (3, 1, 1),
            (4, 2, 1),
            (5, 2, 1),
            (6, 1, 1),
            (7, 2, 1),
            (8, 1, 1),
            (9, 0, 1),
            (10, 0, 0),
        ]
    );
    assert_eq!(v.blocks.len(), 1);
    assert!(v.blocks[0].successors.is_empty());
    assert_eq!(v.stack_slot(2), 3);
}

#[test]
fn loop_with_label() {
    let v = run(Body::new(vec![
        Op::Jump { offset: 2 },
        Op::Label,
        Op::Nop,
        Op::PushTrue,
        Op::IfTrue { offset: -7 },
        Op::ReturnVoid,
    ]))
    .expect("verifies");
    assert_eq!(
        heights(&v),
        vec![
            (0, 0, 0),
            (4, 0, 0),
            (5, 0, 0),
            (6, 0, 0),
            (7, 1, 0),
            (11, 0, 0)
        ]
    );
    let offsets: Vec<u32> = v
        .blocks
        .iter()
        .map(|b| v.instructions[b.start].offset)
        .collect();
    assert_eq!(offsets, vec![0, 4, 6, 11]);
    assert_eq!(v.blocks[0].successors[0].kind, EdgeKind::Taken);
    assert_eq!(v.blocks[0].successors[0].block, 2);
    let back = &v.blocks[2].successors;
    assert_eq!(back.len(), 2);
    assert_eq!((back[0].kind, back[0].block), (EdgeKind::Fallthrough, 3));
    assert_eq!((back[1].kind, back[1].block), (EdgeKind::Taken, 1));
}

#[test]
fn dead_code_is_not_decoded() {
    let mut ops = vec![Op::ReturnVoid];
    ops.push(Op::Pop);
    let mut m = Body::new(ops);
    m.max_stack = 0;
    let v = run(m).expect("verifies");
    assert_eq!(v.instructions.len(), 1);
}

#[test]
fn handler_entry_has_one_value_and_no_scope() {
    let mut b = Body::new(vec![
        Op::GetLocal { index: 0 },
        Op::PushScope,
        Op::PushNull,
        Op::Throw,
        Op::GetLocal { index: 0 },
        Op::PushScope,
        Op::Pop,
        Op::ReturnVoid,
    ]);
    b.exceptions = vec![Exception {
        from_offset: 2,
        to_offset: 4,
        target_offset: 4,
        variable_name: Index::new(0),
        type_name: Index::new(0),
    }];
    let v = run(b).expect("verifies");
    let entry = v.index_of(4).expect("handler decoded");
    assert_eq!(v.instructions[entry].stack_in, 1);
    assert_eq!(v.instructions[entry].scope_in, 0);
    assert_eq!(v.handlers[0].entry, Some(entry));
    let throw = &v.blocks[v.instructions[v.index_of(3).unwrap()].block];
    assert!(
        throw
            .successors
            .iter()
            .any(|e| e.kind == EdgeKind::Exception(0) && v.blocks[e.block].start == entry)
    );
}

#[test]
fn unreached_handler_is_listed_without_entry() {
    let mut b = Body::new(vec![
        Op::PushNull,
        Op::Pop,
        Op::ReturnVoid,
        Op::Pop,
        Op::ReturnVoid,
    ]);
    b.exceptions = vec![Exception {
        from_offset: 0,
        to_offset: 2,
        target_offset: 3,
        variable_name: Index::new(0),
        type_name: Index::new(0),
    }];
    let v = run(b).expect("verifies");
    assert_eq!(v.instructions.len(), 3);
    assert_eq!(v.handlers[0].entry, None);
}

#[test]
fn lookupswitch_edges() {
    let v = run(Body::new(vec![
        Op::PushByte { value: 1 },
        Op::LookupSwitch(Box::new(LookupSwitch {
            default_offset: 11,
            case_offsets: vec![12, 13].into_boxed_slice(),
        })),
        Op::Nop,
        Op::Nop,
        Op::Nop,
        Op::ReturnVoid,
    ]))
    .expect("verifies");
    assert_eq!(v.instructions[1].offset, 2);
    assert_eq!(v.instructions[1].len, 11);
    let kinds: Vec<(EdgeKind, u32)> = v.blocks[0]
        .successors
        .iter()
        .map(|e| (e.kind, v.instructions[v.blocks[e.block].start].offset))
        .collect();
    assert_eq!(
        kinds,
        vec![
            (EdgeKind::Default, 13),
            (EdgeKind::Case(0), 14),
            (EdgeKind::Case(1), 15)
        ]
    );
}

#[test]
fn runtime_multinames_pop_their_parts() {
    let v = run(Body::new(vec![
        Op::GetLocal { index: 0 },
        Op::PushString {
            value: Index::new(1),
        },
        Op::GetProperty {
            index: mn(MULTINAME_L),
        },
        Op::GetLocal { index: 0 },
        Op::PushNull,
        Op::PushString {
            value: Index::new(1),
        },
        Op::GetProperty {
            index: mn(RTQNAME_L),
        },
        Op::PushNull,
        Op::FindPropStrict { index: mn(RTQNAME) },
        Op::GetLocal { index: 0 },
        Op::PushNull,
        Op::CallPropVoid {
            index: mn(QNAME),
            num_args: 1,
        },
        Op::NewObject { num_args: 1 },
        Op::Pop,
        Op::Pop,
        Op::ReturnVoid,
    ]))
    .expect("verifies");
    let stacks: Vec<u32> = v.instructions.iter().map(|i| i.stack_in).collect();
    assert_eq!(stacks, vec![0, 1, 2, 1, 2, 3, 4, 2, 3, 3, 4, 5, 3, 2, 1, 0]);
}

#[test]
fn effect_counts() {
    let p = pool();
    let call = |op: Op| {
        let e = effect(&op, &p).expect("effect");
        (e.pops, e.pushes)
    };
    assert_eq!(call(Op::Call { num_args: 3 }), (5, 1));
    assert_eq!(call(Op::Construct { num_args: 2 }), (3, 1));
    assert_eq!(call(Op::ConstructSuper { num_args: 2 }), (3, 0));
    assert_eq!(call(Op::NewArray { num_args: 4 }), (4, 1));
    assert_eq!(call(Op::NewObject { num_args: 3 }), (6, 1));
    assert_eq!(call(Op::ApplyType { num_types: 1 }), (2, 1));
    assert_eq!(
        call(Op::NewClass {
            index: Index::new(0)
        }),
        (1, 1)
    );
    assert_eq!(
        call(Op::SetProperty {
            index: mn(RTQNAME_L)
        }),
        (4, 0)
    );
    assert_eq!(
        call(Op::CallSuper {
            index: mn(RTQNAME),
            num_args: 2
        }),
        (4, 1)
    );
    assert_eq!(
        call(Op::DeleteProperty {
            index: mn(MULTINAME_L)
        }),
        (2, 1)
    );
    assert_eq!(
        call(Op::HasNext2 {
            object_register: 1,
            index_register: 2
        }),
        (0, 1)
    );
    assert!(effect(&Op::GetProperty { index: mn(0) }, &p).is_err());
    assert!(effect(&Op::GetProperty { index: mn(99) }, &p).is_err());
}

#[test]
fn bad_branch_target() {
    assert_eq!(
        refusal(Body::new(vec![Op::Jump { offset: 100 }])),
        Refusal::BranchOutOfRange {
            offset: 0,
            target: 104
        }
    );
    assert_eq!(
        refusal(Body::new(vec![
            Op::PushByte { value: 0 },
            Op::Jump { offset: -5 },
        ])),
        Refusal::BranchIntoInstruction {
            offset: 2,
            target: 1
        }
    );
}

#[test]
fn backward_jump_must_land_on_label() {
    assert_eq!(
        refusal(Body::new(vec![
            Op::Nop,
            Op::Jump { offset: -5 },
            Op::ReturnVoid
        ])),
        Refusal::BackwardBranchNotLabel {
            offset: 1,
            target: 0
        }
    );
}

#[test]
fn stack_underflow() {
    assert_eq!(
        refusal(Body::new(vec![Op::Pop, Op::ReturnVoid])),
        Refusal::StackUnderflow {
            offset: 0,
            height: 0,
            pops: 1
        }
    );
}

#[test]
fn height_mismatch_at_merge() {
    assert_eq!(
        refusal(Body::new(vec![
            Op::PushTrue,
            Op::IfTrue { offset: 1 },
            Op::PushNull,
            Op::ReturnVoid,
        ])),
        Refusal::StackMismatch {
            offset: 6,
            expected: 0,
            found: 1
        }
    );
}

#[test]
fn scope_mismatch_at_merge() {
    let r = refusal(Body::new(vec![
        Op::PushTrue,
        Op::IfTrue { offset: 2 },
        Op::GetLocal { index: 0 },
        Op::PushScope,
        Op::ReturnVoid,
    ]));
    assert!(
        matches!(r, Refusal::ScopeMismatch { offset: 7, .. }),
        "{r:?}"
    );
}

#[test]
fn max_stack_overflow() {
    let mut b = Body::new(vec![Op::PushNull, Op::PushNull, Op::ReturnVoid]);
    b.max_stack = 1;
    assert_eq!(
        refusal(b),
        Refusal::StackOverflow {
            offset: 1,
            height: 2,
            max: 1
        }
    );
}

#[test]
fn scope_limits() {
    let mut b = Body::new(vec![
        Op::GetLocal { index: 0 },
        Op::PushScope,
        Op::ReturnVoid,
    ]);
    b.max_scope = 0;
    assert_eq!(refusal(b), Refusal::ScopeOverflow { offset: 1, max: 0 });
    assert_eq!(
        refusal(Body::new(vec![Op::PopScope, Op::ReturnVoid])),
        Refusal::ScopeUnderflow { offset: 0 }
    );
    assert_eq!(
        refusal(Body::new(vec![
            Op::GetScopeObject { index: 0 },
            Op::ReturnValue
        ])),
        Refusal::ScopeIndex {
            offset: 0,
            index: 0,
            height: 0
        }
    );
}

#[test]
fn local_index_out_of_range() {
    assert_eq!(
        refusal(Body::new(vec![Op::GetLocal { index: 1 }, Op::ReturnValue])),
        Refusal::LocalOutOfRange {
            offset: 0,
            index: 1,
            num_locals: 1
        }
    );
    let mut b = Body::new(vec![
        Op::HasNext2 {
            object_register: 1,
            index_register: 1,
        },
        Op::ReturnValue,
    ]);
    b.num_locals = 2;
    assert_eq!(refusal(b), Refusal::SameHasNextRegisters { offset: 0 });
}

#[test]
fn flow_past_end_and_flags() {
    assert_eq!(
        refusal(Body::new(vec![Op::Nop])),
        Refusal::FlowPastEnd { offset: 1 }
    );
    assert_eq!(
        refusal(Body::new(vec![Op::NewActivation, Op::ReturnValue])),
        Refusal::ActivationWithoutFlag { offset: 0 }
    );
    let mut b = Body::new(vec![Op::NewActivation, Op::ReturnValue]);
    b.flags = MethodFlags::NEED_ACTIVATION;
    assert!(run(b).is_ok());
    assert_eq!(
        refusal(Body::new(vec![
            Op::GetLex {
                index: mn(MULTINAME_L)
            },
            Op::ReturnValue
        ])),
        Refusal::RuntimeName {
            offset: 0,
            index: MULTINAME_L
        }
    );
}

#[test]
fn handler_target_before_range_is_refused() {
    let mut b = Body::new(vec![Op::PushNull, Op::Throw]);
    b.exceptions = vec![Exception {
        from_offset: 1,
        to_offset: 2,
        target_offset: 0,
        variable_name: Index::new(0),
        type_name: Index::new(0),
    }];
    assert_eq!(refusal(b), Refusal::BadHandler { handler: 0 });
}

fn fixture(name: &str) -> Module {
    let path = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/fixtures")
        .join(name);
    Module::read(&std::fs::read(path).expect("fixture")).expect("parses")
}

fn verify_all(m: &Module) -> (usize, usize, Vec<String>) {
    let mut instructions = 0;
    let mut refused = Vec::new();
    for i in 0..m.bodies().len() {
        match verify(m, i) {
            Ok(v) => {
                instructions += v.instructions.len();
                check(m, i, &v);
            }
            Err(e) => refused.push(e.to_string()),
        }
    }
    (m.bodies().len(), instructions, refused)
}

fn check(m: &Module, body: usize, v: &Verified) {
    let b = &m.bodies()[body];
    for ins in &v.instructions {
        assert!(ins.stack_in <= b.max_stack, "body {body} at {}", ins.offset);
        assert!(
            ins.scope_in <= v.scope_limit,
            "body {body} at {}",
            ins.offset
        );
    }
    let mut covered = 0;
    for (n, block) in v.blocks.iter().enumerate() {
        assert_eq!(block.start, covered);
        covered = block.end;
        for ins in &v.instructions[block.start..block.end] {
            assert_eq!(ins.block, n);
        }
    }
    assert_eq!(covered, v.instructions.len());
}

#[test]
fn fixtures_verify() {
    for name in ["Hello.abc", "Flow.abc", "Catch.abc"] {
        let m = fixture(name);
        let (bodies, instructions, refused) = verify_all(&m);
        assert!(refused.is_empty(), "{name}: {refused:?}");
        assert!(bodies >= 2 && instructions > 20, "{name}");
    }
}

#[test]
fn fixtures_have_reached_handlers() {
    for name in ["Hello.abc", "Flow.abc", "Catch.abc"] {
        let m = fixture(name);
        let mut reached = 0;
        for i in 0..m.bodies().len() {
            let v = verify(&m, i).expect("verifies");
            for h in &v.handlers {
                if let Some(entry) = h.entry {
                    assert_eq!(v.instructions[entry].stack_in, 1);
                    assert_eq!(v.instructions[entry].scope_in, 0);
                    reached += 1;
                }
            }
        }
        assert!(reached >= 1, "{name}");
    }
}

#[test]
fn flow_fixture_has_a_switch() {
    let m = fixture("Flow.abc");
    let any = (0..m.bodies().len()).any(|i| {
        verify(&m, i)
            .expect("verifies")
            .instructions
            .iter()
            .any(|ins| matches!(ins.op, Op::LookupSwitch(_)))
    });
    assert!(any);
}

#[test]
fn corpus() {
    let Some(path) = std::env::var_os("RELIFT_AVM2_CORPUS") else {
        println!("RELIFT_AVM2_CORPUS is unset: skipping the playerglobal corpus");
        return;
    };
    let m = Module::read(&std::fs::read(&path).expect("corpus")).expect("corpus parses");
    let (bodies, instructions, refused) = verify_all(&m);
    println!(
        "corpus: {bodies} bodies, {instructions} instructions, {} refused",
        refused.len()
    );
    for r in &refused {
        println!("refused: {r}");
    }
    assert!(refused.is_empty());
}
