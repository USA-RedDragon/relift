//! The object-model instructions and exception routing on the IR
//! interpreter, over a small fake object model of our own that stands in
//! for the runtime: objects with a class name, named properties and
//! numbered slots, strings, and a pending exception.
//!
//! The fake implements every `rl_avm2_*` primitive the tests reach by the
//! primitive ABI (`cpus/avm2/README.md`): it reads and writes the register
//! window by slot number and returns `RL_OK` or `RL_PENDING`;
//! `rl_avm2_catch_match` matches the pending exception's class against the
//! handler's type (ArgumentError and TypeError are Errors, type 0 is any).
//!
//! The tests check the slots and pool indexes the lifter passes for
//! runtime multinames, run the try/catch methods of our `Catch.as` (asc
//! built) through whole lifted bodies (`lift_body`), and check that a
//! dispatch routed to the wrong handler gives a different result.

use std::collections::{BTreeMap, HashMap};
use std::path::Path;

use relift_cpu_avm2::lift::regs;
use relift_cpu_avm2::{
    Module, Op, RL_OK, RL_PENDING, SLOW, Site, TRAP_SLOW, Verified, lift, lift_body, verify,
};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Block, Flow};
use swf::avm2::types::{
    AbcFile, Class, ConstantPool, Exception, Index, Instance, Method, MethodBody, MethodFlags,
    Multiname, Namespace, TraitKind,
};
use swf::avm2::write::Writer;

const BASE: u64 = 0x1000;

const UNDEFINED: u8 = 0;
const NULL: u8 = 1;
const INT: u8 = 4;
const STRING: u8 = 5;
const OBJECT: u8 = 6;

/// A value as the window holds it: tag and payload.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Val(u8, u64);

#[derive(Clone, Debug, Default)]
struct Obj {
    class: String,
    props: HashMap<String, Val>,
    slots: HashMap<u32, Val>,
    raises: Option<String>,
}

/// The fake runtime.
struct Host {
    pool: ConstantPool,
    exceptions: Vec<Exception>,
    regs: Vec<u128>,
    objects: Vec<Obj>,
    strings: Vec<String>,
    pending: Option<Val>,
    calls: Vec<(&'static str, Vec<u128>)>,
    matched: Vec<(usize, bool)>,
    taken: Vec<u32>,
}

fn is_a(class: &str, ty: &str) -> bool {
    class == ty || (ty == "Error" && matches!(class, "ArgumentError" | "TypeError"))
}

impl Host {
    fn new(pool: ConstantPool, exceptions: Vec<Exception>) -> Host {
        Host {
            pool,
            exceptions,
            regs: Vec::new(),
            objects: vec![Obj {
                class: "global".into(),
                ..Obj::default()
            }],
            strings: Vec::new(),
            pending: None,
            calls: Vec::new(),
            matched: Vec::new(),
            taken: Vec::new(),
        }
    }

    fn object(&mut self, o: Obj) -> Val {
        self.objects.push(o);
        Val(OBJECT, (self.objects.len() - 1) as u64)
    }

    fn string(&mut self, s: &str) -> Val {
        self.strings.push(s.into());
        Val(STRING, (self.strings.len() - 1) as u64)
    }

    fn get(&self, n: u128) -> Val {
        let n = n as u32;
        Val(
            self.regs[regs::tag(n).index()] as u8,
            self.regs[regs::payload(n).index()] as u64,
        )
    }

    fn set(&mut self, n: u128, v: Val) {
        let n = n as u32;
        self.regs[regs::tag(n).index()] = u128::from(v.0);
        self.regs[regs::payload(n).index()] = u128::from(v.1);
    }

    fn pool_string(&self, i: u32) -> String {
        String::from_utf8_lossy(&self.pool.strings[i as usize - 1]).into_owned()
    }

    /// The local name of multiname `mn`, from the pool or, for a runtime
    /// name, from its last runtime part at `first + parts - 1`.
    fn name(&self, mn: u128, first: u128, parts: u128) -> String {
        match &self.pool.multinames[mn as usize - 1] {
            Multiname::QName { name, .. }
            | Multiname::QNameA { name, .. }
            | Multiname::RTQName { name }
            | Multiname::RTQNameA { name }
            | Multiname::Multiname { name, .. }
            | Multiname::MultinameA { name, .. } => self.pool_string(name.0),
            _ => {
                let v = self.get(first + parts - 1);
                assert_eq!(v.0, STRING, "a runtime name that is not a string");
                self.strings[v.1 as usize].clone()
            }
        }
    }

    fn obj(&mut self, v: Val) -> &mut Obj {
        assert_eq!(v.0, OBJECT, "not an object: {v:?}");
        &mut self.objects[v.1 as usize]
    }

    fn raise(&mut self, class: &str) -> u128 {
        let e = self.object(Obj {
            class: class.into(),
            ..Obj::default()
        });
        self.pending = Some(e);
        u128::from(RL_PENDING)
    }

    fn call_prop(&mut self, recv: u128, name: &str) -> Result<Val, u128> {
        let o = self.get(recv);
        if o.0 == NULL || o.0 == UNDEFINED {
            return Err(self.raise("TypeError"));
        }
        if let Some(c) = self.obj(o).raises.clone()
            && name == "f"
        {
            return Err(self.raise(&c));
        }
        Ok(Val(INT, 7))
    }
}

impl Intrinsics for Host {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, a.to_vec()));
        let ok = u128::from(RL_OK);
        Ok(match name {
            "rl_avm2_pushstring" => {
                let s = self.pool_string(a[1] as u32);
                let v = self.string(&s);
                self.set(a[0], v);
                ok
            }
            "rl_avm2_findpropstrict" | "rl_avm2_findproperty" => {
                self.set(a[0], Val(OBJECT, 0));
                ok
            }
            "rl_avm2_getlex" => {
                let n = self.name(a[1], 0, 0);
                let v = self.object(Obj {
                    class: format!("class {n}"),
                    ..Obj::default()
                });
                self.set(a[0], v);
                ok
            }
            "rl_avm2_constructprop" => {
                let n = self.name(a[2], a[3], a[4]);
                let v = self.object(Obj {
                    class: n,
                    ..Obj::default()
                });
                self.set(a[0], v);
                ok
            }
            "rl_avm2_callproperty" => {
                let n = self.name(a[2], a[3], a[4]);
                match self.call_prop(a[1], &n) {
                    Ok(v) => {
                        self.set(a[0], v);
                        ok
                    }
                    Err(s) => s,
                }
            }
            "rl_avm2_callpropvoid" => {
                let n = self.name(a[1], a[2], a[3]);
                self.call_prop(a[0], &n).err().unwrap_or(ok)
            }
            "rl_avm2_getproperty" => {
                let n = self.name(a[2], a[3], a[4]);
                let o = self.get(a[1]);
                let v = self
                    .obj(o)
                    .props
                    .get(&n)
                    .copied()
                    .unwrap_or(Val(UNDEFINED, 0));
                self.set(a[0], v);
                ok
            }
            "rl_avm2_setproperty" | "rl_avm2_initproperty" => {
                let n = self.name(a[1], a[2], a[3]);
                let (o, v) = (self.get(a[0]), self.get(a[4]));
                self.obj(o).props.insert(n, v);
                ok
            }
            "rl_avm2_newcatch" | "rl_avm2_newactivation" => {
                let v = self.object(Obj {
                    class: name.trim_start_matches("rl_avm2_new").into(),
                    ..Obj::default()
                });
                self.set(a[0], v);
                ok
            }
            "rl_avm2_setslot" => {
                let (o, v) = (self.get(a[0]), self.get(a[2]));
                self.obj(o).slots.insert(a[1] as u32, v);
                ok
            }
            "rl_avm2_getslot" => {
                let o = self.get(a[1]);
                let v = self.obj(o).slots.get(&(a[2] as u32)).copied();
                self.set(a[0], v.unwrap_or(Val(UNDEFINED, 0)));
                ok
            }
            "rl_avm2_coerce" => ok,
            "rl_avm2_pushscope" | "rl_avm2_pushwith" | "rl_avm2_convert_o" => {
                self.raise("TypeError")
            }
            "rl_avm2_throw" => {
                self.pending = Some(self.get(a[0]));
                u128::from(RL_PENDING)
            }
            "rl_avm2_catch_match" => {
                let h = a[0] as usize;
                let e = self
                    .pending
                    .expect("a dispatch without a pending exception");
                let class = self.obj(e).class.clone();
                let ty = self.exceptions[h].type_name.0;
                let m = ty == 0 || is_a(&class, &self.name(u128::from(ty), 0, 0));
                self.matched.push((h, m));
                u128::from(m)
            }
            "rl_avm2_take_exception" => {
                let e = self.pending.take().expect("nothing to take");
                self.set(a[0], e);
                self.taken.push(a[0] as u32);
                ok
            }
            _ => return Err(Error::UnknownIntrinsic(name)),
        })
    }
}

/// How a method ended.
#[derive(Clone, Debug, PartialEq, Eq)]
enum End {
    /// It returned this value.
    Value(Val),
    /// It left with this exception pending.
    Threw(String),
}

/// Runs the lifted `blocks` of a body from offset 0 with locals `locals`.
fn run(blocks: &BTreeMap<u64, Block>, v: &Verified, locals: &[Val], host: &mut Host) -> End {
    let slots = v.num_locals + v.max_stack + v.scope_limit;
    let mut st = State::new(regs::window(slots).len());
    for (i, l) in locals.iter().enumerate() {
        st.regs[regs::tag(i as u32).index()] = u128::from(l.0);
        st.regs[regs::payload(i as u32).index()] = u128::from(l.1);
    }
    let mut mem = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let unwind = Site::Unwind.address(BASE);
    let mut pc = Site::Insn(0).address(BASE);
    for _ in 0..10_000 {
        let block = blocks
            .get(&pc)
            .unwrap_or_else(|| panic!("no block at {pc:#x}"));
        host.regs = st.regs.clone();
        let before = host.regs.clone();
        let out = interp::run(block, &mut st, &mut mem, host)
            .unwrap_or_else(|e| panic!("run at {pc:#x}: {e}"));
        for (i, x) in host.regs.iter().enumerate() {
            if *x != before[i] {
                st.regs[i] = *x;
            }
        }
        match out.flow {
            Flow::Return if pc == unwind => {
                let e = host.pending.expect("an unwind without an exception");
                return End::Threw(host.obj(e).class.clone());
            }
            Flow::Return => {
                assert!(host.pending.is_none(), "a return with an exception pending");
                return End::Value(Val(
                    st.regs[regs::tag(0).index()] as u8,
                    st.regs[regs::payload(0).index()] as u64,
                ));
            }
            Flow::Trap(TRAP_SLOW) => pc |= SLOW,
            Flow::Trap(c) => panic!("trap {c} at {pc:#x}"),
            _ => pc = out.next,
        }
    }
    panic!("no return after 10000 blocks");
}

/// A method of `Catch.abc`: the module, its body index and verification.
struct Fixture {
    module: Module,
    body: usize,
    v: Verified,
}

fn method(name: &str) -> Fixture {
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/Catch.abc");
    let module = Module::read(&std::fs::read(path).expect("fixture")).expect("parses");
    let abc = module.abc();
    let pool = &abc.constant_pool;
    let m = abc.instances[0]
        .traits
        .iter()
        .find_map(
            |t| match (&t.kind, &pool.multinames[t.name.0 as usize - 1]) {
                (TraitKind::Method { method, .. }, Multiname::QName { name: n, .. })
                    if pool.strings[n.0 as usize - 1] == name.as_bytes() =>
                {
                    Some(method.0)
                }
                _ => None,
            },
        )
        .unwrap_or_else(|| panic!("no method {name}"));
    let body = abc
        .method_bodies
        .iter()
        .position(|b| b.method.0 == m)
        .expect("a body");
    let v = verify(&module, body).expect("verifies");
    Fixture { module, body, v }
}

impl Fixture {
    fn host(&self) -> Host {
        Host::new(
            self.module.abc().constant_pool.clone(),
            self.module.bodies()[self.body].exceptions.clone(),
        )
    }

    fn blocks(&self, v: &Verified) -> BTreeMap<u64, Block> {
        lift_body(&self.module, self.body, v, BASE).unwrap_or_else(|(i, e)| panic!("{i:?}: {e}"))
    }

    /// Runs the method on `this` and an object whose `f` raises `raises`.
    fn call(&self, v: &Verified, raises: Option<&str>) -> (End, Host) {
        let mut host = self.host();
        let this = host.object(Obj {
            class: "Catch".into(),
            ..Obj::default()
        });
        let o = host.object(Obj {
            class: "Object".into(),
            raises: raises.map(String::from),
            ..Obj::default()
        });
        let end = run(&self.blocks(v), v, &[this, o], &mut host);
        (end, host)
    }

    fn int(&self, raises: Option<&str>) -> End {
        self.call(&self.v, raises).0
    }
}

fn int(x: i32) -> End {
    End::Value(Val(INT, x as i64 as u64))
}

#[test]
fn handler_entries_hold_the_exception_alone() {
    for name in ["nested", "typed", "raise", "which", "rethrow"] {
        let f = method(name);
        assert!(f.v.handlers.iter().any(|h| h.entry.is_some()), "{name}");
        for h in f.v.handlers.iter().filter(|h| h.entry.is_some()) {
            let i = f.v.index_of(h.target).expect("a lifted handler");
            assert_eq!(f.v.instructions[i].stack_in, 1, "{name}");
            assert_eq!(f.v.instructions[i].scope_in, 0, "{name}");
        }
    }
}

#[test]
fn nested_try_routes_to_the_first_match() {
    let f = method("nested");
    assert_eq!(f.int(None), int(1));
    let (end, host) = f.call(&f.v, Some("ArgumentError"));
    assert_eq!(end, int(2), "the inner handler catches its own type");
    assert_eq!(host.matched.first(), Some(&(0, true)));
    assert_eq!(host.taken, vec![f.v.num_locals], "stack slot 0");
    let (end, host) = f.call(&f.v, Some("Error"));
    assert_eq!(end, int(3), "a non-matching type falls to the next handler");
    assert_eq!(&host.matched[..2], &[(0, false), (1, true)]);
    assert_eq!(f.int(Some("Foo")), int(4), "catch (x:*) takes any type");
}

#[test]
fn no_match_leaves_with_the_exception_pending() {
    let f = method("typed");
    assert_eq!(f.int(None), int(1));
    assert_eq!(f.int(Some("ArgumentError")), int(2));
    let (end, host) = f.call(&f.v, Some("Foo"));
    assert_eq!(end, End::Threw("Foo".into()));
    assert_eq!(host.matched, vec![(0, false)]);
    assert!(host.taken.is_empty());
}

#[test]
fn a_raise_outside_any_try_leaves_the_method() {
    let f = method("bare");
    assert!(f.v.handlers.is_empty());
    assert_eq!(f.int(None), int(1));
    let (end, host) = f.call(&f.v, Some("ArgumentError"));
    assert_eq!(end, End::Threw("ArgumentError".into()));
    assert!(host.matched.is_empty());
}

#[test]
fn throw_goes_to_the_handler() {
    let f = method("raise");
    let run = |n: i32| {
        let mut host = f.host();
        let this = host.object(Obj::default());
        run(
            &f.blocks(&f.v),
            &f.v,
            &[this, Val(INT, n as i64 as u64)],
            &mut host,
        )
    };
    assert_eq!(run(0), int(0));
    assert_eq!(run(1), int(5));
}

#[test]
fn the_caught_value_is_the_exception() {
    let f = method("which");
    let (end, host) = f.call(&f.v, Some("TypeError"));
    let End::Value(v) = end else {
        panic!("{end:?}");
    };
    assert_eq!(v.0, OBJECT);
    assert_eq!(host.objects[v.1 as usize].class, "TypeError");
    assert_eq!(f.int(None), End::Value(Val(NULL, 0)));
}

#[test]
fn finally_runs_and_rethrows() {
    let f = method("rethrow");
    assert_eq!(f.int(None), int(11));
    assert_eq!(f.int(Some("Error")), End::Threw("Error".into()));
}

#[test]
fn a_wrong_handler_is_detected() {
    let f = method("nested");
    let mut wrong = f.v.clone();
    let (a, b) = (wrong.handlers[0].target, wrong.handlers[1].target);
    wrong.handlers[0].target = b;
    wrong.handlers[1].target = a;
    let (end, _) = f.call(&wrong, Some("ArgumentError"));
    assert_ne!(end, int(2), "routing to the wrong handler went unseen");
    assert_eq!(f.int(Some("ArgumentError")), int(2));
}

const MN_Q: u32 = 1;
const MN_L: u32 = 2;
const MN_RT: u32 = 3;
const MN_RTL: u32 = 4;

/// A one-body module whose pool has a QName `p`, a MultinameL, an RTQName
/// `p` and an RTQNameL (multinames 1 to 4), and one class.
fn module(code: Vec<u8>, num_locals: u32) -> Module {
    let abc = AbcFile {
        major_version: 46,
        minor_version: 16,
        constant_pool: ConstantPool {
            ints: Vec::new(),
            uints: Vec::new(),
            doubles: Vec::new(),
            strings: vec![b"".to_vec(), b"p".to_vec(), b"k".to_vec()],
            namespaces: vec![Namespace::Package(Index::new(1))],
            namespace_sets: vec![vec![Index::new(1)]],
            multinames: vec![
                Multiname::QName {
                    namespace: Index::new(1),
                    name: Index::new(2),
                },
                Multiname::MultinameL {
                    namespace_set: Index::new(1),
                },
                Multiname::RTQName {
                    name: Index::new(2),
                },
                Multiname::RTQNameL,
            ],
        },
        methods: vec![Method {
            name: Index::new(0),
            params: Vec::new(),
            return_type: Index::new(0),
            flags: MethodFlags::empty(),
            body: None,
        }],
        metadata: Vec::new(),
        instances: vec![Instance {
            name: Index::new(MN_Q),
            super_name: Index::new(0),
            is_sealed: false,
            is_final: false,
            is_interface: false,
            protected_namespace: None,
            interfaces: Vec::new(),
            init_method: Index::new(0),
            traits: Vec::new(),
        }],
        classes: vec![Class {
            init_method: Index::new(0),
            traits: Vec::new(),
        }],
        scripts: Vec::new(),
        method_bodies: vec![MethodBody {
            method: Index::new(0),
            max_stack: 8,
            num_locals,
            init_scope_depth: 1,
            max_scope_depth: 3,
            code,
            exceptions: Vec::new(),
            traits: Vec::new(),
        }],
    };
    let mut bytes = Vec::new();
    Writer::new(&mut bytes).write(abc).expect("write abc");
    Module::read(&bytes).expect("read back")
}

fn assemble(ops: &[Op]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut w = Writer::new(&mut out);
    for op in ops {
        w.write_op(op).expect("write op");
    }
    out
}

/// The primitive call of the last instruction of `ops` (locals 0 to 2).
fn prim_of(ops: &[Op]) -> (&'static str, Vec<u32>) {
    let mut all = ops.to_vec();
    all.push(Op::ReturnVoid);
    let m = module(assemble(&all), 3);
    let v = verify(&m, 0).unwrap_or_else(|e| panic!("verify: {e:?}"));
    let l = lift(&m, 0, &v, ops.len() - 1, BASE).unwrap_or_else(|e| panic!("lift: {e}"));
    l.prim.expect("a primitive call")
}

fn get(i: u32) -> Op {
    Op::GetLocal { index: i }
}

#[test]
fn runtime_multinames_pass_their_slots() {
    let mn = |i: u32| Index::new(i);
    assert_eq!(
        prim_of(&[get(0), Op::GetProperty { index: mn(MN_Q) }]),
        ("rl_avm2_getproperty", vec![3, 3, MN_Q, 4, 0])
    );
    assert_eq!(
        prim_of(&[get(0), get(1), Op::GetProperty { index: mn(MN_L) }]),
        ("rl_avm2_getproperty", vec![3, 3, MN_L, 4, 1])
    );
    assert_eq!(
        prim_of(&[
            get(0),
            get(1),
            get(2),
            get(2),
            Op::SetProperty { index: mn(MN_RTL) }
        ]),
        ("rl_avm2_setproperty", vec![3, MN_RTL, 4, 2, 6])
    );
    assert_eq!(
        prim_of(&[
            get(0),
            get(1),
            get(2),
            get(2),
            Op::CallProperty {
                index: mn(MN_RT),
                num_args: 2
            }
        ]),
        ("rl_avm2_callproperty", vec![3, 3, MN_RT, 4, 1, 5, 2])
    );
    assert_eq!(
        prim_of(&[
            get(0),
            get(1),
            get(2),
            Op::CallPropVoid {
                index: mn(MN_L),
                num_args: 1
            }
        ]),
        ("rl_avm2_callpropvoid", vec![3, MN_L, 4, 1, 5, 1])
    );
    assert_eq!(
        prim_of(&[
            get(0),
            get(1),
            Op::ConstructProp {
                index: mn(MN_Q),
                num_args: 1
            }
        ]),
        ("rl_avm2_constructprop", vec![3, 3, MN_Q, 4, 0, 4, 1])
    );
    assert_eq!(
        prim_of(&[get(0), get(1), Op::FindPropStrict { index: mn(MN_L) }]),
        ("rl_avm2_findpropstrict", vec![4, MN_L, 4, 1, 11, 0])
    );
    assert_eq!(
        prim_of(&[
            get(0),
            Op::NewClass {
                index: Index::new(0)
            }
        ]),
        ("rl_avm2_newclass", vec![3, 3, 0, 11, 0])
    );
    assert_eq!(
        prim_of(&[
            get(0),
            Op::PushScope,
            get(0),
            Op::NewClass {
                index: Index::new(0)
            }
        ]),
        ("rl_avm2_newclass", vec![3, 3, 0, 11, 1])
    );
}

#[test]
fn a_runtime_name_reaches_the_object_model() {
    let code = assemble(&[
        get(1),
        get(2),
        get(0),
        Op::SetProperty {
            index: Index::new(MN_L),
        },
        get(1),
        get(2),
        Op::GetProperty {
            index: Index::new(MN_L),
        },
        Op::ReturnValue,
    ]);
    let m = module(code, 3);
    let v = verify(&m, 0).unwrap();
    let blocks = lift_body(&m, 0, &v, BASE).unwrap();
    let mut host = Host::new(m.abc().constant_pool.clone(), Vec::new());
    let o = host.object(Obj::default());
    let k = host.string("k");
    let end = run(&blocks, &v, &[Val(INT, 42), o, k], &mut host);
    assert_eq!(end, End::Value(Val(INT, 42)));
    assert_eq!(
        host.objects[o.1 as usize].props.get("k"),
        Some(&Val(INT, 42))
    );
}

#[test]
fn pushscope_moves_the_object_and_marks_with() {
    let code = assemble(&[
        get(1),
        Op::PushScope,
        get(1),
        Op::PushWith,
        Op::GetScopeObject { index: 1 },
        Op::ReturnValue,
    ]);
    let m = module(code, 3);
    let v = verify(&m, 0).unwrap();
    let blocks = lift_body(&m, 0, &v, BASE).unwrap();
    let mut host = Host::new(m.abc().constant_pool.clone(), Vec::new());
    let o = host.object(Obj::default());
    let end = run(&blocks, &v, &[Val(UNDEFINED, 0), o], &mut host);
    assert_eq!(end, End::Value(o), "getscopeobject clears the with flag");
    assert!(
        host.calls.is_empty(),
        "pure data movement: {:?}",
        host.calls
    );
    let scope = v.num_locals + v.max_stack;
    let l = lift(&m, 0, &v, 3, BASE).unwrap();
    assert_eq!(l.slow, Some(("rl_avm2_pushwith", vec![scope + 1, 3])));
    let mut host = Host::new(m.abc().constant_pool.clone(), Vec::new());
    let end = run(&blocks, &v, &[Val(UNDEFINED, 0), Val(NULL, 0)], &mut host);
    assert_eq!(end, End::Threw("TypeError".into()));
}
