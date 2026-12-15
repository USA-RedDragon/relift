//! Small modules built by hand: what [`parse`] keeps of each section.

use relift_wasm_formats::{ConstExpr, DataMode, ExportKind, ImportKind, ValType, parse};

fn leb(mut v: u32) -> Vec<u8> {
    let mut out = Vec::new();
    loop {
        let b = (v & 0x7f) as u8;
        v >>= 7;
        if v == 0 {
            out.push(b);
            return out;
        }
        out.push(b | 0x80);
    }
}

fn section(id: u8, body: &[u8]) -> Vec<u8> {
    let mut s = vec![id];
    s.extend(leb(body.len() as u32));
    s.extend_from_slice(body);
    s
}

/// A module importing `wasi_snapshot_preview1.proc_exit`, with one memory,
/// a mutable global, a function `(i32) -> i32` that adds 1 to its parameter,
/// exported as `inc`, and a data segment at 16.
fn sample() -> (Vec<u8>, usize) {
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(1, &[2, 0x60, 1, 0x7f, 0, 0x60, 1, 0x7f, 1, 0x7f]));
    let mut imp = vec![1, 22];
    imp.extend_from_slice(b"wasi_snapshot_preview1");
    imp.push(9);
    imp.extend_from_slice(b"proc_exit");
    imp.extend([0, 0]);
    m.extend(section(2, &imp));
    m.extend(section(3, &[1, 1]));
    m.extend(section(5, &[1, 1, 1, 2]));
    m.extend(section(6, &[1, 0x7f, 1, 0x41, 7, 0x0b]));
    m.extend(section(7, &[1, 3, b'i', b'n', b'c', 0, 1]));
    let body = [0, 0x20, 0, 0x41, 1, 0x6a, 0x0b];
    let mut code = vec![1, body.len() as u8];
    code.extend_from_slice(&body);
    let code_at = m.len() + 2 + 2;
    m.extend(section(10, &code));
    m.extend(section(11, &[1, 0, 0x41, 16, 0x0b, 2, b'h', b'i']));
    (m, code_at)
}

#[test]
fn a_module_keeps_its_sections() {
    let (bytes, code_at) = sample();
    let m = parse(&bytes).expect("valid");
    assert_eq!(m.types.len(), 2);
    assert_eq!(m.types[1].params, vec![ValType::I32]);
    assert_eq!(m.types[1].results, vec![ValType::I32]);
    assert_eq!(m.imports.len(), 1);
    assert_eq!(m.imports[0].module, "wasi_snapshot_preview1");
    assert_eq!(m.imports[0].name, "proc_exit");
    assert_eq!(m.imports[0].kind, ImportKind::Func(0));
    assert_eq!(m.funcs.len(), 1);
    assert_eq!(m.funcs[0].ty, 1);
    assert_eq!(m.funcs[0].body.start, code_at);
    assert_eq!(m.funcs[0].body.ops.start, code_at + 1);
    assert_eq!(m.funcs[0].body.ops.end, code_at + 7);
    assert!(m.funcs[0].body.locals.is_empty());
    assert_eq!(m.memories.len(), 1);
    assert_eq!((m.memories[0].min, m.memories[0].max), (1, Some(2)));
    assert_eq!(m.globals.len(), 1);
    assert!(m.globals[0].mutable);
    assert_eq!(m.globals[0].init, ConstExpr::I32(7));
    assert_eq!(m.exports[0].name, "inc");
    assert_eq!(
        (m.exports[0].kind, m.exports[0].index),
        (ExportKind::Func, 1)
    );
    assert_eq!(m.data[0].bytes, b"hi");
    assert_eq!(
        m.data[0].mode,
        DataMode::Active {
            memory: 0,
            offset: ConstExpr::I32(16)
        }
    );
    assert_eq!(m.func_type(0).params, vec![ValType::I32]);
    assert_eq!(m.func_type(1).results, vec![ValType::I32]);
    assert_eq!(m.imported_funcs(), 1);
}

#[test]
fn a_type_error_is_refused_with_its_offset() {
    let (mut bytes, code_at) = sample();
    bytes[code_at + 3] = 0x42;
    let e = parse(&bytes).expect_err("i32.add of an i64");
    assert!(e.offset >= code_at, "{e:?}");
}

#[test]
fn tail_calls_are_refused() {
    let (mut bytes, code_at) = sample();
    bytes[code_at + 3] = 0x12;
    bytes[code_at + 4] = 1;
    bytes[code_at + 5] = 0x01;
    assert!(parse(&bytes).is_err(), "return_call is a Wasm 3.0 feature");
}

#[test]
fn a_shared_memory_is_kept_as_shared() {
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(5, &[1, 3, 1, 2]));
    let m = parse(&m).expect("threads are in scope");
    assert_eq!(m.memories[0].min, 1);
    assert_eq!(m.memories[0].max, Some(2));
    assert!(m.memories[0].shared);
}
