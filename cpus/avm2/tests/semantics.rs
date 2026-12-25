//! The Sail semantics of `sail/avm2.sail` and `sail/es.sail` on the IR
//! interpreter: short method bodies are verified, lifted instruction by
//! instruction through the generated templates and run until they return,
//! and the value in slot 0 must be the one the case table gives. The table
//! is written from ECMA-262 3rd edition (9.3, 9.5, 9.6, 11.4 to 11.9) and
//! the AVM2 Overview, with the tags Ruffle's interpreter gives (`es.sail`).
//! Operands of other tags, and domain memory out of bounds, must leave
//! through the slow path with the primitive and slots of the instruction.
//! With `RELIFT_AVM2_CORPUS` naming Ruffle's playerglobal ABC, every body
//! is lifted (instructions, slow blocks and exception dispatch) and the
//! instructions with semantics and the primitives they call counted.

use std::collections::{BTreeSet, HashMap};

use relift_cpu_avm2::lift::regs;
use relift_cpu_avm2::{
    LiftError, Module, Op, TRAP_SLOW, Verified, has_template, lift, lift_body, verify,
};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Block, Flow};
use swf::avm2::types::{AbcFile, ConstantPool, Index, Method, MethodBody, MethodFlags};
use swf::avm2::write::Writer;

const BASE: u64 = 0x1000;
const DM_BASE: u64 = 0x10_0000;

const UNDEFINED: u8 = 0;
const NULL: u8 = 1;
const BOOLEAN: u8 = 2;
const NUMBER: u8 = 3;
const INT: u8 = 4;
const STRING: u8 = 5;

/// A value as the window holds it: tag and payload.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Val(u8, u64);

fn int(x: i32) -> Val {
    Val(INT, x as i64 as u64)
}

fn num(x: f64) -> Val {
    Val(NUMBER, x.to_bits())
}

fn boolean(b: bool) -> Val {
    Val(BOOLEAN, u64::from(b))
}

fn same(a: Val, b: Val) -> bool {
    let nan = |v: Val| v.0 == NUMBER && f64::from_bits(v.1).is_nan();
    a == b || (nan(a) && nan(b))
}

/// An operand to push.
#[derive(Clone, Copy, Debug)]
enum Lit {
    I(i32),
    U(u32),
    D(f64),
    B(bool),
    Null,
    Undef,
    Local(u32),
}

/// A piece of a body.
enum It {
    Op(Op),
    Push(Lit),
    Raw(Vec<u8>),
    Label(u32),
    Branch(u8, u32),
    Switch(u32, Vec<u32>),
}

struct Asm {
    ints: Vec<i32>,
    uints: Vec<u32>,
    doubles: Vec<f64>,
}

fn op_bytes(op: &Op) -> Vec<u8> {
    let mut out = Vec::new();
    Writer::new(&mut out).write_op(op).expect("write op");
    out
}

fn u30(mut x: u32) -> Vec<u8> {
    let mut out = Vec::new();
    loop {
        let b = (x & 0x7f) as u8;
        x >>= 7;
        if x == 0 {
            out.push(b);
            return out;
        }
        out.push(b | 0x80);
    }
}

fn s24(x: i64) -> [u8; 3] {
    let b = (x as i32).to_le_bytes();
    [b[0], b[1], b[2]]
}

impl Asm {
    fn pool<T: PartialEq + Copy>(v: &mut Vec<T>, x: T) -> u32 {
        match v.iter().position(|y| *y == x) {
            Some(i) => i as u32 + 1,
            None => {
                v.push(x);
                v.len() as u32
            }
        }
    }

    fn push(&mut self, l: Lit) -> Op {
        match l {
            Lit::I(x) => Op::PushInt {
                value: Index::new(Self::pool(&mut self.ints, x)),
            },
            Lit::U(x) => Op::PushUint {
                value: Index::new(Self::pool(&mut self.uints, x)),
            },
            Lit::D(x) => {
                let i = match self.doubles.iter().position(|y| y.to_bits() == x.to_bits()) {
                    Some(i) => i as u32 + 1,
                    None => {
                        self.doubles.push(x);
                        self.doubles.len() as u32
                    }
                };
                Op::PushDouble {
                    value: Index::new(i),
                }
            }
            Lit::B(true) => Op::PushTrue,
            Lit::B(false) => Op::PushFalse,
            Lit::Null => Op::PushNull,
            Lit::Undef => Op::PushUndefined,
            Lit::Local(i) => Op::GetLocal { index: i },
        }
    }

    fn size(&mut self, it: &It) -> usize {
        match it {
            It::Op(op) => op_bytes(op).len(),
            It::Push(l) => {
                let op = self.push(*l);
                op_bytes(&op).len()
            }
            It::Raw(b) => b.len(),
            It::Label(_) => 0,
            It::Branch(..) => 4,
            It::Switch(_, cases) => 4 + u30(cases.len() as u32 - 1).len() + 3 * cases.len(),
        }
    }

    fn assemble(&mut self, items: &[It]) -> Vec<u8> {
        let mut at = HashMap::new();
        let mut p = 0usize;
        for it in items {
            if let It::Label(l) = it {
                at.insert(*l, p as i64);
            }
            p += self.size(it);
        }
        let mut out = Vec::new();
        for it in items {
            let here = out.len() as i64;
            match it {
                It::Op(op) => out.extend(op_bytes(op)),
                It::Push(l) => {
                    let op = self.push(*l);
                    out.extend(op_bytes(&op));
                }
                It::Raw(b) => out.extend(b),
                It::Label(_) => {}
                It::Branch(opc, l) => {
                    out.push(*opc);
                    out.extend(s24(at[l] - here - 4));
                }
                It::Switch(d, cases) => {
                    out.push(0x1b);
                    out.extend(s24(at[d] - here));
                    out.extend(u30(cases.len() as u32 - 1));
                    for c in cases {
                        out.extend(s24(at[c] - here));
                    }
                }
            }
        }
        out
    }
}

fn module(code: Vec<u8>, num_locals: u32, asm: Asm) -> Module {
    let abc = AbcFile {
        major_version: 46,
        minor_version: 16,
        constant_pool: ConstantPool {
            ints: asm.ints,
            uints: asm.uints,
            doubles: asm.doubles,
            strings: vec![b"s".to_vec()],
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
            max_stack: 8,
            num_locals,
            init_scope_depth: 1,
            max_scope_depth: 2,
            code,
            exceptions: Vec::new(),
            traits: Vec::new(),
        }],
    };
    let mut bytes = Vec::new();
    Writer::new(&mut bytes).write(abc).expect("write abc");
    Module::read(&bytes).expect("read back")
}

/// The slow path of a lifted instruction: its primitive and slots.
type Slow = Option<(&'static str, Vec<u32>)>;

/// How a body ended.
#[derive(Clone, Debug, PartialEq)]
enum End {
    Value(Val),
    Slow(&'static str, Vec<u32>),
}

/// The runtime functions the templates call: C fmod, and the record of
/// every unconditional primitive.
#[derive(Default)]
struct Host {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Host {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            "rl_es_fmod" => Ok(u128::from(
                (f64::from_bits(a[0] as u64) % f64::from_bits(a[1] as u64)).to_bits(),
            )),
            n if n.starts_with("rl_avm2_") => {
                self.calls.push((n, a.to_vec()));
                Ok(0)
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

struct Run {
    end: End,
    host: Host,
    mem: Vec<u8>,
}

/// Runs a body of `num_locals` locals (local `i` starts as `locals[i]`)
/// over a domain memory `mem`.
fn run(items: &[It], num_locals: u32, locals: &[Val], mem: &[u8]) -> Run {
    let mut asm = Asm {
        ints: Vec::new(),
        uints: Vec::new(),
        doubles: Vec::new(),
    };
    let code = asm.assemble(items);
    let m = module(code, num_locals, asm);
    let v: Verified = verify(&m, 0).unwrap_or_else(|e| panic!("verify: {e:?}"));
    let slots = v.num_locals + v.max_stack + v.scope_limit;
    let file = regs::window(slots);
    let mut st = State::new(file.len());
    for (i, l) in locals.iter().enumerate() {
        st.regs[regs::tag(i as u32).index()] = u128::from(l.0);
        st.regs[regs::payload(i as u32).index()] = u128::from(l.1);
    }
    st.regs[regs::domain_base(slots).index()] = u128::from(DM_BASE);
    st.regs[regs::domain_len(slots).index()] = mem.len() as u128;
    let mut fm = FlatMemory {
        base: DM_BASE,
        bytes: mem.to_vec(),
    };
    let mut host = Host::default();
    let mut blocks: HashMap<u64, (Block, Slow)> = HashMap::new();
    let mut pc = BASE;
    for _ in 0..10_000 {
        let i = v
            .index_of((pc - BASE) as u32)
            .unwrap_or_else(|| panic!("no instruction at {pc:#x}"));
        let (block, slow) = blocks.entry(pc).or_insert_with(|| {
            let l = lift(&m, 0, &v, i, BASE).unwrap_or_else(|e| panic!("lift {i}: {e}"));
            (l.block, l.slow)
        });
        let out = interp::run(block, &mut st, &mut fm, &mut host)
            .unwrap_or_else(|e| panic!("run at {pc:#x}: {e}"));
        let end = match out.flow {
            Flow::Return => Some(End::Value(Val(
                st.regs[regs::tag(0).index()] as u8,
                st.regs[regs::payload(0).index()] as u64,
            ))),
            Flow::Trap(TRAP_SLOW) => {
                let (n, s) = slow.clone().expect("a slow trap without a primitive");
                Some(End::Slow(n, s))
            }
            Flow::Trap(c) => panic!("trap {c} at {pc:#x}"),
            _ => None,
        };
        if let Some(end) = end {
            return Run {
                end,
                host,
                mem: fm.bytes,
            };
        }
        pc = out.next;
    }
    panic!("no return after 10000 blocks");
}

/// `op` on the operands pushed in order, its result returned.
fn calc(args: &[Lit], op: Op) -> End {
    let mut items: Vec<It> = args.iter().map(|a| It::Push(*a)).collect();
    items.push(It::Op(op));
    items.push(It::Op(Op::ReturnValue));
    run(&items, 1, &[], &[]).end
}

/// A conditional branch `opc` on `a` and `b`: 1 when taken, 0 when not.
fn branch(opc: u8, args: &[Lit]) -> End {
    let mut items: Vec<It> = args.iter().map(|a| It::Push(*a)).collect();
    items.extend([
        It::Branch(opc, 1),
        It::Op(Op::PushByte { value: 0 }),
        It::Op(Op::ReturnValue),
        It::Label(1),
        It::Op(Op::PushByte { value: 1 }),
        It::Op(Op::ReturnValue),
    ]);
    run(&items, 1, &[], &[]).end
}

fn switch(index: Lit) -> End {
    let items = vec![
        It::Push(index),
        It::Switch(9, vec![10, 11, 12]),
        It::Label(10),
        It::Op(Op::PushByte { value: 10 }),
        It::Op(Op::ReturnValue),
        It::Label(11),
        It::Op(Op::PushByte { value: 11 }),
        It::Op(Op::ReturnValue),
        It::Label(12),
        It::Op(Op::PushByte { value: 12 }),
        It::Op(Op::ReturnValue),
        It::Label(9),
        It::Op(Op::PushByte { value: 99 }),
        It::Op(Op::ReturnValue),
    ];
    run(&items, 1, &[], &[]).end
}

const DOMAIN: [u8; 16] = [
    0xff, 0x80, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e,
];

fn load(op: Op, addr: i32) -> End {
    let items = vec![It::Push(Lit::I(addr)), It::Op(op), It::Op(Op::ReturnValue)];
    run(&items, 1, &[], &DOMAIN).end
}

/// Stores `v` at `addr` with `st`, loads it back with `ld`.
fn roundtrip(st: Op, ld: Op, v: Lit, addr: i32) -> End {
    let items = vec![
        It::Push(v),
        It::Push(Lit::I(addr)),
        It::Op(st),
        It::Push(Lit::I(addr)),
        It::Op(ld),
        It::Op(Op::ReturnValue),
    ];
    run(&items, 1, &[], &DOMAIN).end
}

fn v(x: Val) -> End {
    End::Value(x)
}

/// The case table: what ran, and what ECMA-262 and the AVM2 give.
fn table() -> Vec<(String, End, End)> {
    use Lit::{B, D, I, Null, U, Undef};
    let inf = f64::INFINITY;
    let mut t: Vec<(String, End, End)> = Vec::new();
    let mut c = |name: &str, got: End, want: End| t.push((name.to_string(), got, want));

    c(
        "pushbyte 0xff is -1",
        calc(&[], Op::PushByte { value: 0xff }),
        v(int(-1)),
    );
    c(
        "pushshort -2",
        calc(&[], Op::PushShort { value: -2 }),
        v(int(-2)),
    );
    c("pushint", calc(&[I(-123456)], Op::Nop), v(int(-123456)));
    c(
        "pushuint below 2^31 is an int",
        calc(&[U(7)], Op::Nop),
        v(int(7)),
    );
    c(
        "pushuint 2^32-1 is a Number",
        calc(&[U(u32::MAX)], Op::Nop),
        v(num(4294967295.0)),
    );
    c("pushdouble", calc(&[D(-1.5)], Op::Nop), v(num(-1.5)));
    c("pushnan", calc(&[], Op::PushNaN), v(num(f64::NAN)));
    c("pushtrue", calc(&[B(true)], Op::Nop), v(boolean(true)));
    c("pushnull", calc(&[Null], Op::Nop), v(Val(NULL, 0)));
    c(
        "pushundefined",
        calc(&[Undef], Op::Nop),
        v(Val(UNDEFINED, 0)),
    );
    c("dup then add_i", calc(&[I(21)], Op::Dup), v(int(21)));
    c("swap", calc(&[I(1), I(2)], Op::Swap), v(int(1)));
    c("pop", calc(&[I(1), I(2)], Op::Pop), v(int(1)));

    c(
        "add_i wraps 0x7fffffff + 1",
        calc(&[I(i32::MAX), I(1)], Op::AddI),
        v(int(i32::MIN)),
    );
    c(
        "subtract_i wraps",
        calc(&[I(i32::MIN), I(1)], Op::SubtractI),
        v(int(i32::MAX)),
    );
    c(
        "multiply_i wraps",
        calc(&[I(0x10000), I(0x10000)], Op::MultiplyI),
        v(int(0)),
    );
    c(
        "add_i of doubles takes ToInt32",
        calc(&[D(1.9), D(-2.9)], Op::AddI),
        v(int(-1)),
    );
    c(
        "add of ints overflowing is a Number",
        calc(&[I(i32::MAX), I(1)], Op::Add),
        v(num(2147483648.0)),
    );
    c("add of ints", calc(&[I(2), I(3)], Op::Add), v(int(5)));
    c(
        "add int and Number",
        calc(&[I(1), D(0.5)], Op::Add),
        v(num(1.5)),
    );
    c("add true + 1", calc(&[B(true), I(1)], Op::Add), v(num(2.0)));
    c(
        "subtract",
        calc(&[D(0.5), D(2.0)], Op::Subtract),
        v(num(-1.5)),
    );
    c(
        "multiply ints",
        calc(&[I(-3), I(7)], Op::Multiply),
        v(int(-21)),
    );
    c(
        "multiply ints overflowing",
        calc(&[I(0x10000), I(0x10000)], Op::Multiply),
        v(num(4294967296.0)),
    );
    c(
        "divide 1/0 is +Infinity",
        calc(&[I(1), I(0)], Op::Divide),
        v(num(inf)),
    );
    c(
        "divide -1/0 is -Infinity",
        calc(&[I(-1), I(0)], Op::Divide),
        v(num(-inf)),
    );
    c(
        "divide 1/-0 is -Infinity",
        calc(&[I(1), D(-0.0)], Op::Divide),
        v(num(-inf)),
    );
    c(
        "divide 0/0 is NaN",
        calc(&[I(0), I(0)], Op::Divide),
        v(num(f64::NAN)),
    );
    c(
        "divide 6/3 is the int 2",
        calc(&[I(6), I(3)], Op::Divide),
        v(int(2)),
    );
    c("divide 1/2", calc(&[I(1), I(2)], Op::Divide), v(num(0.5)));
    c(
        "modulo -5 % 3 is -2",
        calc(&[I(-5), I(3)], Op::Modulo),
        v(num(-2.0)),
    );
    c(
        "modulo 5 % -3 is 2",
        calc(&[I(5), I(-3)], Op::Modulo),
        v(num(2.0)),
    );
    c(
        "modulo 5.5 % 2 is 1.5",
        calc(&[D(5.5), I(2)], Op::Modulo),
        v(num(1.5)),
    );
    c(
        "modulo -4 % 2 is -0",
        calc(&[I(-4), I(2)], Op::Modulo),
        v(num(-0.0)),
    );
    c(
        "modulo by 0 is NaN",
        calc(&[I(5), I(0)], Op::Modulo),
        v(num(f64::NAN)),
    );
    c(
        "modulo Infinity % 2 is NaN",
        calc(&[D(inf), I(2)], Op::Modulo),
        v(num(f64::NAN)),
    );
    c(
        "modulo 3 % Infinity is 3",
        calc(&[I(3), D(inf)], Op::Modulo),
        v(num(3.0)),
    );

    c(
        "increment_i wraps int max",
        calc(&[I(i32::MAX)], Op::IncrementI),
        v(int(i32::MIN)),
    );
    c(
        "decrement_i wraps int min",
        calc(&[I(i32::MIN)], Op::DecrementI),
        v(int(i32::MAX)),
    );
    c(
        "increment of int max is a Number",
        calc(&[I(i32::MAX)], Op::Increment),
        v(num(2147483648.0)),
    );
    c(
        "increment of 1.5",
        calc(&[D(1.5)], Op::Increment),
        v(num(2.5)),
    );
    c(
        "decrement of 1 is the int 0",
        calc(&[I(1)], Op::Decrement),
        v(int(0)),
    );
    c(
        "negate of int 0 is -0",
        calc(&[I(0)], Op::Negate),
        v(num(-0.0)),
    );
    c("negate of 5", calc(&[I(5)], Op::Negate), v(num(-5.0)));
    c(
        "negate_i of int min",
        calc(&[I(i32::MIN)], Op::NegateI),
        v(int(i32::MIN)),
    );
    c("bitnot 0 is -1", calc(&[I(0)], Op::BitNot), v(int(-1)));
    c(
        "bitnot 0x0f0f0f0f",
        calc(&[I(0x0f0f0f0f)], Op::BitNot),
        v(int(!0x0f0f0f0f)),
    );
    c(
        "bitand",
        calc(&[I(0x0ff0), I(0x00ff)], Op::BitAnd),
        v(int(0x00f0)),
    );
    c(
        "bitor",
        calc(&[I(0x0f00), I(0x00f0)], Op::BitOr),
        v(int(0x0ff0)),
    );
    c(
        "bitxor of a double",
        calc(&[D(4294967295.0), I(1)], Op::BitXor),
        v(int(-2)),
    );
    c(
        "lshift by 32 is by 0",
        calc(&[I(1), I(32)], Op::LShift),
        v(int(1)),
    );
    c(
        "lshift by 33 is by 1",
        calc(&[I(1), I(33)], Op::LShift),
        v(int(2)),
    );
    c(
        "lshift into the sign",
        calc(&[I(1), I(31)], Op::LShift),
        v(int(i32::MIN)),
    );
    c(
        "rshift keeps the sign",
        calc(&[I(-8), I(1)], Op::RShift),
        v(int(-4)),
    );
    c(
        "rshift by 33 is by 1",
        calc(&[I(-8), I(33)], Op::RShift),
        v(int(-4)),
    );
    c(
        "urshift -1 by 0 is 4294967295",
        calc(&[I(-1), I(0)], Op::URShift),
        v(num(4294967295.0)),
    );
    c(
        "urshift -1 by 1 is an int",
        calc(&[I(-1), I(1)], Op::URShift),
        v(int(i32::MAX)),
    );
    c(
        "urshift -1 by 32 is by 0",
        calc(&[I(-1), I(32)], Op::URShift),
        v(num(4294967295.0)),
    );
    c(
        "urshift by -1 is by 31",
        calc(&[I(-1), I(-1)], Op::URShift),
        v(int(1)),
    );

    c(
        "ToInt32 of NaN",
        calc(&[D(f64::NAN)], Op::ConvertI),
        v(int(0)),
    );
    c(
        "ToInt32 of +Infinity",
        calc(&[D(inf)], Op::ConvertI),
        v(int(0)),
    );
    c(
        "ToInt32 of -Infinity",
        calc(&[D(-inf)], Op::ConvertI),
        v(int(0)),
    );
    c("ToInt32 of -0", calc(&[D(-0.0)], Op::ConvertI), v(int(0)));
    c(
        "ToInt32 of 2^32 + 5",
        calc(&[D(4294967301.0)], Op::ConvertI),
        v(int(5)),
    );
    c(
        "ToInt32 of -1.5",
        calc(&[D(-1.5)], Op::ConvertI),
        v(int(-1)),
    );
    c(
        "ToInt32 of 2^31",
        calc(&[D(2147483648.0)], Op::ConvertI),
        v(int(i32::MIN)),
    );
    c(
        "ToInt32 of -(2^32) - 1",
        calc(&[D(-4294967297.0)], Op::ConvertI),
        v(int(-1)),
    );
    let big = 1e20f64;
    c(
        "ToInt32 of 1e20",
        calc(&[D(big)], Op::ConvertI),
        v(int(big as i128 as u32 as i32)),
    );
    c(
        "ToInt32 of -1e20",
        calc(&[D(-big)], Op::ConvertI),
        v(int((-big) as i128 as u32 as i32)),
    );
    c(
        "ToInt32 of 2^53 + 2",
        calc(&[D(9007199254740994.0)], Op::ConvertI),
        v(int(2)),
    );
    c("ToInt32 of true", calc(&[B(true)], Op::CoerceI), v(int(1)));
    c("coerce_i of 3.99", calc(&[D(3.99)], Op::CoerceI), v(int(3)));
    c(
        "convert_u of -1 is 4294967295",
        calc(&[I(-1)], Op::ConvertU),
        v(num(4294967295.0)),
    );
    c("coerce_u of 5.5", calc(&[D(5.5)], Op::CoerceU), v(int(5)));
    c(
        "convert_u of -2^32 - 2",
        calc(&[D(-4294967298.0)], Op::ConvertU),
        v(num(4294967294.0)),
    );
    c(
        "convert_d of int",
        calc(&[I(-7)], Op::ConvertD),
        v(num(-7.0)),
    );
    c(
        "coerce_d of false",
        calc(&[B(false)], Op::CoerceD),
        v(num(0.0)),
    );
    c(
        "convert_b of NaN",
        calc(&[D(f64::NAN)], Op::ConvertB),
        v(boolean(false)),
    );
    c(
        "convert_b of -0",
        calc(&[D(-0.0)], Op::ConvertB),
        v(boolean(false)),
    );
    c(
        "convert_b of 0.5",
        calc(&[D(0.5)], Op::ConvertB),
        v(boolean(true)),
    );
    c(
        "coerce_b of null",
        calc(&[Null], Op::CoerceB),
        v(boolean(false)),
    );
    c(
        "coerce_b of int -1",
        calc(&[I(-1)], Op::CoerceB),
        v(boolean(true)),
    );
    c(
        "not of undefined",
        calc(&[Undef], Op::Not),
        v(boolean(true)),
    );
    c("not of 1", calc(&[I(1)], Op::Not), v(boolean(false)));
    c("sxi1 of 1", calc(&[I(1)], Op::Sxi1), v(int(-1)));
    c("sxi8 of 0x80", calc(&[I(0x80)], Op::Sxi8), v(int(-128)));
    c(
        "sxi16 of 0x17fff",
        calc(&[I(0x17fff)], Op::Sxi16),
        v(int(0x7fff)),
    );

    c(
        "lessthan 1 < 2",
        calc(&[I(1), I(2)], Op::LessThan),
        v(boolean(true)),
    );
    c(
        "lessthan NaN < 1 is false",
        calc(&[D(f64::NAN), I(1)], Op::LessThan),
        v(boolean(false)),
    );
    c(
        "lessthan 1 < NaN is false",
        calc(&[I(1), D(f64::NAN)], Op::LessThan),
        v(boolean(false)),
    );
    c(
        "lessthan -0 < 0 is false",
        calc(&[D(-0.0), I(0)], Op::LessThan),
        v(boolean(false)),
    );
    c(
        "lessthan -1 < -0.5",
        calc(&[I(-1), D(-0.5)], Op::LessThan),
        v(boolean(true)),
    );
    c(
        "lessthan -Infinity < -1e308",
        calc(&[D(-inf), D(-1e308)], Op::LessThan),
        v(boolean(true)),
    );
    c(
        "lessequals 0 <= -0",
        calc(&[I(0), D(-0.0)], Op::LessEquals),
        v(boolean(true)),
    );
    c(
        "lessequals NaN <= NaN is false",
        calc(&[D(f64::NAN), D(f64::NAN)], Op::LessEquals),
        v(boolean(false)),
    );
    c(
        "greaterthan 2 > 1",
        calc(&[I(2), I(1)], Op::GreaterThan),
        v(boolean(true)),
    );
    c(
        "greaterthan NaN > 1 is false",
        calc(&[D(f64::NAN), I(1)], Op::GreaterThan),
        v(boolean(false)),
    );
    c(
        "greaterequals 1 >= 1.0",
        calc(&[I(1), D(1.0)], Op::GreaterEquals),
        v(boolean(true)),
    );
    c(
        "greaterequals NaN >= 1 is false",
        calc(&[D(f64::NAN), I(1)], Op::GreaterEquals),
        v(boolean(false)),
    );
    c(
        "greaterthan true > false",
        calc(&[B(true), B(false)], Op::GreaterThan),
        v(boolean(true)),
    );
    c(
        "strictequals int 1 === Number 1.0",
        calc(&[I(1), D(1.0)], Op::StrictEquals),
        v(boolean(true)),
    );
    c(
        "strictequals NaN === NaN is false",
        calc(&[D(f64::NAN), D(f64::NAN)], Op::StrictEquals),
        v(boolean(false)),
    );
    c(
        "strictequals 0 === -0",
        calc(&[I(0), D(-0.0)], Op::StrictEquals),
        v(boolean(true)),
    );
    c(
        "strictequals null === undefined is false",
        calc(&[Null, Undef], Op::StrictEquals),
        v(boolean(false)),
    );
    c(
        "strictequals true === 1 is false",
        calc(&[B(true), I(1)], Op::StrictEquals),
        v(boolean(false)),
    );
    c(
        "strictequals null === null",
        calc(&[Null, Null], Op::StrictEquals),
        v(boolean(true)),
    );
    c(
        "equals null == undefined",
        calc(&[Null, Undef], Op::Equals),
        v(boolean(true)),
    );
    c(
        "equals undefined == 0 is false",
        calc(&[Undef, I(0)], Op::Equals),
        v(boolean(false)),
    );
    c(
        "equals true == 1",
        calc(&[B(true), I(1)], Op::Equals),
        v(boolean(true)),
    );
    c(
        "equals NaN == NaN is false",
        calc(&[D(f64::NAN), D(f64::NAN)], Op::Equals),
        v(boolean(false)),
    );
    c(
        "equals 2 == 2.0",
        calc(&[I(2), D(2.0)], Op::Equals),
        v(boolean(true)),
    );

    c(
        "iflt NaN not taken",
        branch(0x15, &[D(f64::NAN), I(1)]),
        v(int(0)),
    );
    c(
        "ifnlt NaN taken",
        branch(0x0c, &[D(f64::NAN), I(1)]),
        v(int(1)),
    );
    c("iflt 1 < 2 taken", branch(0x15, &[I(1), I(2)]), v(int(1)));
    c(
        "ifnlt 1 < 2 not taken",
        branch(0x0c, &[I(1), I(2)]),
        v(int(0)),
    );
    c(
        "ifle NaN not taken",
        branch(0x16, &[I(1), D(f64::NAN)]),
        v(int(0)),
    );
    c(
        "ifnle NaN taken",
        branch(0x0d, &[I(1), D(f64::NAN)]),
        v(int(1)),
    );
    c("ifgt 2 > 1 taken", branch(0x17, &[I(2), I(1)]), v(int(1)));
    c(
        "ifngt NaN taken",
        branch(0x0e, &[D(f64::NAN), I(0)]),
        v(int(1)),
    );
    c(
        "ifge -0 >= 0 taken",
        branch(0x18, &[D(-0.0), I(0)]),
        v(int(1)),
    );
    c(
        "ifnge NaN taken",
        branch(0x0f, &[D(f64::NAN), D(f64::NAN)]),
        v(int(1)),
    );
    c(
        "ifeq null undefined taken",
        branch(0x13, &[Null, Undef]),
        v(int(1)),
    );
    c(
        "ifne NaN NaN taken",
        branch(0x14, &[D(f64::NAN), D(f64::NAN)]),
        v(int(1)),
    );
    c(
        "ifstricteq 1 1.0 taken",
        branch(0x19, &[I(1), D(1.0)]),
        v(int(1)),
    );
    c(
        "ifstrictne true 1 taken",
        branch(0x1a, &[B(true), I(1)]),
        v(int(1)),
    );
    c(
        "iftrue NaN not taken",
        branch(0x11, &[D(f64::NAN)]),
        v(int(0)),
    );
    c("iftrue 0.1 taken", branch(0x11, &[D(0.1)]), v(int(1)));
    c("iffalse null taken", branch(0x12, &[Null]), v(int(1)));
    c(
        "iffalse true not taken",
        branch(0x12, &[B(true)]),
        v(int(0)),
    );
    c("jump", branch(0x10, &[]), v(int(1)));

    c("lookupswitch 0", switch(I(0)), v(int(10)));
    c("lookupswitch 2", switch(I(2)), v(int(12)));
    c("lookupswitch 3 is the default", switch(I(3)), v(int(99)));
    c("lookupswitch -1 is the default", switch(I(-1)), v(int(99)));
    c("lookupswitch 1.7 is case 1", switch(D(1.7)), v(int(11)));
    c(
        "lookupswitch NaN is case 0",
        switch(D(f64::NAN)),
        v(int(10)),
    );

    let locals = |ops: Vec<It>, init: Val| run(&ops, 2, &[Val(UNDEFINED, 0), init], &[]).end;
    let back = |op: Op| {
        vec![
            It::Op(op),
            It::Op(Op::GetLocal { index: 1 }),
            It::Op(Op::ReturnValue),
        ]
    };
    c("getlocal_1", locals(back(Op::Nop), int(42)), v(int(42)));
    c(
        "inclocal_i wraps",
        locals(back(Op::IncLocalI { index: 1 }), int(i32::MAX)),
        v(int(i32::MIN)),
    );
    c(
        "declocal_i",
        locals(back(Op::DecLocalI { index: 1 }), num(0.5)),
        v(int(-1)),
    );
    c(
        "inclocal is a Number",
        locals(back(Op::IncLocal { index: 1 }), int(1)),
        v(num(2.0)),
    );
    c(
        "declocal of NaN",
        locals(back(Op::DecLocal { index: 1 }), num(f64::NAN)),
        v(num(f64::NAN)),
    );
    c(
        "kill",
        locals(back(Op::Kill { index: 1 }), int(3)),
        v(Val(UNDEFINED, 0)),
    );
    c(
        "setlocal then getlocal",
        locals(
            vec![
                It::Push(I(-9)),
                It::Op(Op::SetLocal { index: 1 }),
                It::Op(Op::Label),
                It::Op(Op::GetLocal { index: 1 }),
                It::Op(Op::ReturnValue),
            ],
            int(0),
        ),
        v(int(-9)),
    );
    c(
        "returnvoid",
        run(&[It::Op(Op::ReturnVoid)], 1, &[int(5)], &[]).end,
        v(Val(UNDEFINED, 0)),
    );

    c("li8 of 0xff is 255", load(Op::Li8, 0), v(int(255)));
    c("li16 little-endian", load(Op::Li16, 0), v(int(0x80ff)));
    c("li32 at 12", load(Op::Li32, 12), v(int(0x0e0d0c0b)));
    let range = |n: &'static str, s: Vec<u32>| End::Slow(n, s);
    c(
        "li32 at 13 is out of bounds",
        load(Op::Li32, 13),
        range("rl_avm2_li32", vec![1]),
    );
    c(
        "li8 at 16 is out of bounds",
        load(Op::Li8, 16),
        range("rl_avm2_li8", vec![1]),
    );
    c(
        "li8 at -1 is out of bounds",
        load(Op::Li8, -1),
        range("rl_avm2_li8", vec![1]),
    );
    c(
        "lf64 at 9 is out of bounds",
        load(Op::Lf64, 9),
        range("rl_avm2_lf64", vec![1]),
    );
    c(
        "si32 then li32",
        roundtrip(Op::Si32, Op::Li32, I(-2), 4),
        v(int(-2)),
    );
    c(
        "si8 keeps the low byte",
        roundtrip(Op::Si8, Op::Li8, I(0x1234), 3),
        v(int(0x34)),
    );
    c(
        "si16 then li16",
        roundtrip(Op::Si16, Op::Li16, I(-1), 14),
        v(int(0xffff)),
    );
    c(
        "sf64 then lf64",
        roundtrip(Op::Sf64, Op::Lf64, D(-1.25), 8),
        v(num(-1.25)),
    );
    c(
        "sf32 rounds to single",
        roundtrip(Op::Sf32, Op::Lf32, D(0.1), 0),
        v(num(0.1f32 as f64)),
    );
    c(
        "si32 at 13 is out of bounds",
        roundtrip(Op::Si32, Op::Li32, I(1), 13),
        range("rl_avm2_si32", vec![1, 2]),
    );
    t
}

#[test]
fn case_table_holds() {
    let t = table();
    let bad: Vec<String> = t
        .iter()
        .filter(|(_, got, want)| match (got, want) {
            (End::Value(g), End::Value(w)) => !same(*g, *w),
            _ => got != want,
        })
        .map(|(n, got, want)| format!("{n}: got {got:?}, want {want:?}"))
        .collect();
    eprintln!("case table: {} cases, {} differ", t.len(), bad.len());
    assert!(t.len() >= 150, "control: only {} cases", t.len());
    assert!(bad.is_empty(), "{}", bad.join("\n"));
}

#[test]
fn a_wrong_table_fails() {
    let t = table();
    let mut caught = 0;
    for (_, got, want) in &t {
        let wrong = match want {
            End::Value(Val(tag, p)) if *tag == NUMBER && f64::from_bits(*p).is_nan() => {
                End::Value(num(0.0))
            }
            End::Value(Val(tag, p)) => End::Value(Val(*tag, p ^ 1)),
            End::Slow(n, s) => End::Slow(n, s.iter().map(|x| x + 1).collect()),
        };
        let holds = match (got, &wrong) {
            (End::Value(g), End::Value(w)) => same(*g, *w),
            _ => *got == wrong,
        };
        caught += usize::from(!holds);
    }
    assert_eq!(caught, t.len(), "a mutated expectation still held");
}

#[test]
fn other_tags_take_the_slow_path() {
    let s = Val(STRING, 0x1234);
    let two = |op: Op| {
        run(
            &[
                It::Push(Lit::Local(1)),
                It::Push(Lit::I(1)),
                It::Op(op),
                It::Op(Op::ReturnValue),
            ],
            2,
            &[Val(UNDEFINED, 0), s],
            &[],
        )
        .end
    };
    assert_eq!(two(Op::Add), End::Slow("rl_avm2_add", vec![2, 3]));
    assert_eq!(two(Op::AddI), End::Slow("rl_avm2_add_i", vec![2, 3]));
    assert_eq!(two(Op::Modulo), End::Slow("rl_avm2_modulo", vec![2, 3]));
    assert_eq!(two(Op::URShift), End::Slow("rl_avm2_urshift", vec![2, 3]));
    assert_eq!(two(Op::LessThan), End::Slow("rl_avm2_lessthan", vec![2, 3]));
    assert_eq!(two(Op::Equals), End::Slow("rl_avm2_equals", vec![2, 3]));
    assert_eq!(
        two(Op::StrictEquals),
        End::Slow("rl_avm2_strictequals", vec![2, 3])
    );
    let obj = Val(6, 0x99);
    let one = |op: Op, x: Val| {
        run(
            &[It::Push(Lit::Local(1)), It::Op(op), It::Op(Op::ReturnValue)],
            2,
            &[Val(UNDEFINED, 0), x],
            &[],
        )
        .end
    };
    assert_eq!(one(Op::Negate, obj), End::Slow("rl_avm2_negate", vec![2]));
    assert_eq!(
        one(Op::ConvertU, s),
        End::Slow("rl_avm2_convert_u", vec![2])
    );
    assert_eq!(one(Op::Not, s), End::Slow("rl_avm2_not", vec![2]));
    assert_eq!(one(Op::Not, obj), End::Value(boolean(false)));
    assert_eq!(one(Op::Li8, obj), End::Slow("rl_avm2_li8", vec![2]));
    assert_eq!(
        one(Op::IncLocal { index: 1 }, s),
        End::Slow("rl_avm2_inclocal", vec![1])
    );
    assert_eq!(
        run(
            &[It::Op(Op::IncLocalI { index: 1 }), It::Op(Op::ReturnVoid)],
            2,
            &[Val(UNDEFINED, 0), obj],
            &[],
        )
        .end,
        End::Slow("rl_avm2_inclocal_i", vec![1])
    );
    let r = run(
        &[
            It::Op(Op::PushString {
                value: Index::new(1),
            }),
            It::Op(Op::ReturnValue),
        ],
        1,
        &[],
        &[],
    );
    assert_eq!(r.host.calls, vec![("rl_avm2_pushstring", vec![1, 1])]);
    let r = run(
        &[
            It::Push(Lit::I(0x01020304)),
            It::Push(Lit::I(0)),
            It::Op(Op::Si32),
            It::Op(Op::ReturnVoid),
        ],
        1,
        &[],
        &DOMAIN,
    );
    assert_eq!(&r.mem[..4], &[4, 3, 2, 1]);
    assert_eq!(r.end, End::Value(Val(UNDEFINED, 0)));
}

#[test]
fn object_model_ops_lift() {
    let mut asm = Asm {
        ints: Vec::new(),
        uints: Vec::new(),
        doubles: Vec::new(),
    };
    let code = asm.assemble(&[
        It::Op(Op::GetLocal { index: 0 }),
        It::Raw(vec![0x30]),
        It::Op(Op::ReturnVoid),
    ]);
    let m = module(code, 1, asm);
    let v = verify(&m, 0).unwrap();
    assert!(lift(&m, 0, &v, 0, BASE).is_ok());
    let l = lift(&m, 0, &v, 1, BASE).unwrap();
    assert_eq!(l.slow, Some(("rl_avm2_pushscope", vec![9, 1])));
    assert!(l.slow_block.is_some());
}

#[test]
fn playerglobal_lifts() {
    let Some(path) = std::env::var_os("RELIFT_AVM2_CORPUS") else {
        println!("RELIFT_AVM2_CORPUS is unset: skipping the playerglobal corpus");
        return;
    };
    let bytes = std::fs::read(&path).unwrap();
    let module = Module::read(&bytes).unwrap();
    let (mut bodies, mut lifted, mut not_yet, mut blocks) = (0usize, 0usize, 0usize, 0usize);
    let mut failed = Vec::new();
    let mut ops: HashMap<&'static str, (usize, bool)> = HashMap::new();
    let mut prims: BTreeSet<&'static str> = BTreeSet::new();
    for b in 0..module.bodies().len() {
        let Ok(v) = verify(&module, b) else {
            continue;
        };
        bodies += 1;
        for i in 0..v.instructions.len() {
            match lift(&module, b, &v, i, BASE) {
                Ok(l) => {
                    lifted += 1;
                    let n = relift_cpu_avm2::decode(
                        &module.bodies()[b].code,
                        v.instructions[i].offset as usize,
                    )
                    .unwrap()
                    .name;
                    ops.entry(n).or_insert((0, true)).0 += 1;
                    prims.extend(l.prim.iter().chain(l.slow.iter()).map(|(n, _)| *n));
                }
                Err(LiftError::NotYet(n)) => {
                    not_yet += 1;
                    ops.entry(n).or_insert((0, false)).0 += 1;
                }
                Err(e) => failed.push(format!("body {b} instruction {i}: {e}")),
            }
        }
        match lift_body(&module, b, &v, BASE) {
            Ok(m) => {
                blocks += m.len();
                for blk in m.values() {
                    for ins in &blk.insts {
                        if let relift_ir::Op::Intrinsic(c) = &ins.op {
                            prims.insert(c.name);
                        }
                    }
                }
            }
            Err((i, e)) => failed.push(format!("body {b} at {i:?}: {e}")),
        }
    }
    let with: usize = ops.values().filter(|(_, s)| *s).count();
    println!(
        "playerglobal: {bodies} bodies, {} instructions: {lifted} with semantics, {not_yet} decode-only, {} failed; {with} of {} opcodes seen have semantics; {blocks} blocks",
        lifted + not_yet + failed.len(),
        failed.len(),
        ops.len()
    );
    let avm2: Vec<&str> = prims
        .iter()
        .copied()
        .filter(|p| p.starts_with("rl_avm2_"))
        .collect();
    println!(
        "playerglobal primitives: {} rl_avm2_*: {}",
        avm2.len(),
        avm2.join(" ")
    );
    assert!(lifted > 1000, "control: only {lifted} lifted");
    assert_eq!(not_yet, 0, "decode-only instructions");
    assert!(
        failed.is_empty(),
        "{}",
        failed[..failed.len().min(20)].join("\n")
    );
    let defined = (0..=255u8).filter(|o| has_template(*o)).count();
    assert_eq!(defined, 167);
}
