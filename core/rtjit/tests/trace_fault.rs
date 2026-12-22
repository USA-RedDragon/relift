#![cfg(all(target_os = "linux", target_arch = "x86_64"))]

use std::io::Write;
use std::process::Stdio;

use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{
    BinOp, Block, Endian, Exit, Flow, Inst, Next, Op, Order, Reg, RegDecl, RegFile, Value, Width,
};
use relift_rtjit::{Backend, lower};

static REGS: [RegDecl; 3] = [
    RegDecl {
        name: "value",
        width: Width::W64,
    },
    RegDecl {
        name: "flags",
        width: Width::W64,
    },
    RegDecl {
        name: "faulted_write",
        width: Width::W64,
    },
];

fn trace() -> [Block; 2] {
    let v = |op| Inst {
        op,
        width: Some(Width::W64),
    };
    let e = |op| Inst { op, width: None };
    let block = |pc, insts| Block {
        regs: RegFile::new("trace", &REGS),
        addr_width: Width::W64,
        pc,
        len: 4,
        insts,
        exit: Exit {
            next: Next::Const(pc + 4),
            flow: Flow::Jump,
        },
        bank: None,
    };
    [
        block(
            0x1000,
            vec![
                v(Op::Get(Reg(0))),
                v(Op::konst(7)),
                v(Op::Bin(BinOp::Add, Value(0), Value(1))),
                v(Op::konst(0)),
                e(Op::Store {
                    addr: Value(3),
                    value: Value(2),
                    endian: Endian::Little,
                    order: Order::Plain,
                }),
                e(Op::Set(Reg(0), Value(2))),
                e(Op::Set(Reg(1), Value(1))),
            ],
        ),
        block(
            0x1004,
            vec![
                v(Op::konst(19)),
                e(Op::Set(Reg(2), Value(0))),
                v(Op::konst(4096)),
                v(Op::Load {
                    addr: Value(2),
                    endian: Endian::Little,
                    order: Order::Plain,
                }),
                e(Op::Set(Reg(1), Value(3))),
            ],
        ),
    ]
}

#[test]
fn compiled_fault_keeps_only_the_interpreters_committed_state() {
    let trace = trace();
    let mut state = State::new(REGS.len());
    state.regs[0] = 11;
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 4096],
    };
    let outcome =
        interp::run(&trace[0], &mut state, &mut mem, &mut NoIntrinsics).expect("first instruction");
    assert_eq!(outcome.next, trace[1].pc);
    assert!(
        matches!(interp::run(&trace[1], &mut state, &mut mem, &mut NoIntrinsics), Err(interp::Error::Fault(f)) if f.addr == 4096 && !f.write)
    );
    assert_eq!(state.regs, [18, 7, 0]);
    let expected = u64::from_le_bytes(mem.bytes[..8].try_into().expect("eight bytes"));
    assert_eq!(expected, 18);

    let backend = Backend::host().expect("host compiler");
    let compiled = lower::compile(&backend, &trace).expect("compile the two instructions");
    let scratch = std::env::temp_dir().join(format!("relift-rtjit-trace-{}", std::process::id()));
    std::fs::create_dir(&scratch).expect("new fixture directory");
    let run = scratch.join("run_trace");
    let fixture = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/run_trace.c");
    let status = relift_proc::command("cc")
        .args(["-std=c11", "-Werror", "-Wall", "-Wextra", "-o"])
        .arg(&run)
        .arg(fixture)
        .status()
        .expect("C compiler");
    assert!(status.success(), "build the W^X fixture");
    let mut child = relift_proc::command(&run)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .expect("run the W^X fixture");
    child
        .stdin
        .take()
        .expect("code input")
        .write_all(&compiled.code)
        .expect("write code bytes");
    let result = child
        .wait_with_output()
        .expect("collect emitted-code result");
    std::fs::remove_file(&run).expect("remove W^X fixture");
    std::fs::remove_dir(&scratch).expect("remove fixture directory");
    assert!(
        result.status.success(),
        "emitted code did not fault at the probe: {result:?}"
    );
    let out = String::from_utf8(result.stdout).expect("ASCII state");
    let values: Vec<u128> = out
        .split_whitespace()
        .map(|v| v.parse().expect("integer"))
        .collect();
    assert_eq!(values.len(), 5, "fault offset, three registers and memory");
    assert_eq!(
        compiled.insn_at(u32::try_from(values[0]).expect("fault offset")),
        Some(1)
    );
    assert_eq!(&values[1..4], state.regs);
    assert_eq!(values[4], u128::from(expected));
}
