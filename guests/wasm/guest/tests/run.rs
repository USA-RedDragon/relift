//! Modules lifted to C, built with the wasm runtime layer and run natively.

mod support;

#[test]
fn import_symbols_distinguish_pair_boundaries_and_utf8() {
    use relift_wasm::cgen::import_name;
    assert_eq!(import_name("a", "_b"), "rlw_a___b");
    assert_eq!(import_name("a_", "b"), "rlw0_615f_62");
    assert_eq!(import_name("env", "a.b"), "rlw0_656e76_612e62");
    assert_eq!(import_name("env.a", "b"), "rlw0_656e762e61_62");
    assert_eq!(import_name("env", "é"), "rlw0_656e76_c3a9");
    assert_eq!(
        import_name("wasi_snapshot_preview1", "fd_write"),
        "rlw_wasi_snapshot_preview1__fd_write"
    );
}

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

#[test]
fn vector_global_initializers_emit_both_words() {
    for (kind, body) in [
        (2, vec![1, 3, b'e', b'n', b'v', 1, b'g', 3, 0x7b, 0]),
        (6, {
            let mut body = vec![1, 0x7b, 0, 0xfd, 0x0c];
            body.extend([42; 16]);
            body.push(0x0b);
            body
        }),
    ] {
        let mut wasm = b"\0asm\x01\0\0\0".to_vec();
        wasm.extend(section(kind, &body));
        assert!(relift_wasm_formats::parse(&wasm).is_ok());
        let built = relift_wasm::build(&wasm, "t").expect("v128 globals lift");
        assert!(built.failed.is_empty());
        assert_eq!(built.undefined, 0);
        if kind == 6 {
            assert_eq!(built.module_c.matches("0x2a2a2a2a2a2a2a2a").count(), 2);
        }
    }
}

/// `(func (export "inc") (param i32) (result i32) local.get 0 i32.const 1 i32.add)`.
fn inc_module() -> Vec<u8> {
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(1, &[1, 0x60, 1, 0x7f, 1, 0x7f]));
    m.extend(section(3, &[1, 0]));
    m.extend(section(7, &[1, 3, b'i', b'n', b'c', 0, 0]));
    let body = [0, 0x20, 0, 0x41, 1, 0x6a, 0x0b];
    let mut code = vec![1, body.len() as u8];
    code.extend_from_slice(&body);
    m.extend(section(10, &code));
    m
}

const CALL_MAIN: &str = r#"
#include <stdio.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
int main(void)
{
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    if (!c || rl_wasm_instantiate(c, mem))
        return 2;
    int64_t f = rl_wasm_export_index(&t_module, "inc", RL_WASM_FUNC);
    uint64_t a[1] = {41}, r[1] = {0};
    int t = rl_wasm_call(c, mem, (uint32_t)f, a, r);
    printf("%d %llu\n", t, (unsigned long long)r[0]);
    a[0] = 0xffffffffu;
    t = rl_wasm_call(c, mem, (uint32_t)f, a, r);
    printf("%d %llu\n", t, (unsigned long long)r[0]);
    return 0;
}
"#;

#[test]
fn a_function_adds_one_as_emitted_c() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let built = relift_wasm::build(&inc_module(), "t").expect("lifts");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    let dir = support::scratch("wasm-inc");
    let exe = support::build(&dir, &built, CALL_MAIN);
    let out = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&out.stdout);
    assert_eq!(text, "0 42\n0 0\n");
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn lifted_result_becomes_the_process_exit_status() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let built = relift_wasm::build(&inc_module(), "t").expect("lifts");
    let dir = support::scratch("wasm-exit");
    let exe = support::build(
        &dir,
        &built,
        r#"
#include <relift/finish.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
int main(void)
{
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    uint64_t arg = 41, result = 0;
    if (!c || rl_wasm_instantiate(c, mem) || rl_wasm_call(c, mem, 0, &arg, &result))
        return 1;
    rl_wasm_free(c, mem);
    rl_finish_exit((uint32_t)result);
}
"#,
    );
    let status = relift_proc::command(&exe).status().expect("runs");
    assert_eq!(status.code(), Some(42));
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn direct_call_passes_values_and_keeps_the_callers_local() {
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(1, &[1, 0x60, 1, 0x7f, 1, 0x7f]));
    m.extend(section(3, &[2, 0, 0]));
    m.extend(section(7, &[1, 3, b'i', b'n', b'c', 0, 1]));
    let mut code = vec![2];
    for body in [
        &[0, 0x20, 0, 0x41, 1, 0x6a, 0x0b][..],
        &[0, 0x20, 0, 0x10, 0, 0x20, 0, 0x6a, 0x0b],
    ] {
        code.push(body.len() as u8);
        code.extend(body);
    }
    m.extend(section(10, &code));
    let built = relift_wasm::build(&m, "t").expect("lifts");
    let c = &built
        .files
        .iter()
        .find(|f| f.name.starts_with("shard"))
        .expect("shard")
        .text;
    assert!(c.contains("t_F0_direct(c, mem, slots[1])"), "{c}");
    assert!(!built.module_c.contains("RL_LIFTED(t_T"));
    if support::have_clang() {
        let dir = support::scratch("wasm-direct");
        let exe = support::build(&dir, &built, CALL_MAIN);
        let out = relift_proc::command(&exe).output().expect("runs");
        assert_eq!(String::from_utf8_lossy(&out.stdout), "0 83\n0 4294967295\n");
        let _ = std::fs::remove_dir_all(&dir);
    }
}

/// A return leaves the frame: only the result slots are written back, not the
/// locals and temporaries that nothing can read afterwards.
#[test]
fn a_return_stores_only_the_results() {
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(1, &[1, 0x60, 2, 0x7f, 0x7f, 1, 0x7f]));
    m.extend(section(3, &[1, 0]));
    m.extend(section(7, &[1, 1, b'f', 0, 0]));
    let body = [
        1, 2, 0x7f, 0x20, 0, 0x20, 1, 0x6a, 0x21, 2, 0x20, 0, 0x20, 1, 0x6b, 0x21, 3, 0x20, 2,
        0x20, 3, 0x6c, 0x0b,
    ];
    let mut code = vec![1, body.len() as u8];
    code.extend(body);
    m.extend(section(10, &code));
    let built = relift_wasm::build(&m, "t").expect("lifts");
    let c = &built
        .files
        .iter()
        .find(|f| f.name.starts_with("shard"))
        .expect("shard")
        .text;
    assert!(c.contains("return RL_OK"), "{c}");
    for line in c
        .lines()
        .filter(|l| l.contains("slots[2] =") || l.contains("slots[3] ="))
    {
        assert!(!line.contains("return"), "{c}");
    }
    assert!(
        !c.contains("slots[2] = r") && !c.contains("slots[3] = r"),
        "{c}"
    );
}

/// A product that only feeds more arithmetic needs no strict-FP guard: the
/// next operation quiets a signaling NaN itself. One that is returned does.
#[test]
fn only_observable_float_results_keep_strict_fp() {
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(
        1,
        &[
            2, 0x60, 3, 0x7c, 0x7c, 0x7c, 1, 0x7c, 0x60, 2, 0x7c, 0x7c, 1, 0x7c,
        ],
    ));
    m.extend(section(3, &[2, 0, 1]));
    m.extend(section(7, &[2, 2, b'f', b'0', 0, 0, 2, b'f', b'1', 0, 1]));
    let mut code = vec![2];
    for body in [
        &[0, 0x20, 0, 0x20, 1, 0xa2, 0x20, 2, 0xa0, 0x0b][..],
        &[0, 0x20, 0, 0x20, 1, 0xa2, 0x0b],
    ] {
        code.push(body.len() as u8);
        code.extend(body);
    }
    m.extend(section(10, &code));
    let built = relift_wasm::build(&m, "t").expect("lifts");
    let c = &built
        .files
        .iter()
        .find(|f| f.name.starts_with("shard"))
        .expect("shard")
        .text;
    assert_eq!(c.matches("rl_wasm_lazy_f64_mul(").count(), 1, "{c}");
    assert_eq!(c.matches("rl_wasm_f64_mul(").count(), 1, "{c}");
    assert_eq!(c.matches("rl_wasm_f64_add(").count(), 1, "{c}");
}

/// For each width return x, x * 1 and x - 0. Only the first result may
/// still be signaling, even when the optimizer folds both identities.
#[test]
fn arithmetic_but_not_moves_quiets_signaling_nans() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend(section(
        1,
        &[
            1, 0x60, 2, 0x7d, 0x7c, 6, 0x7d, 0x7d, 0x7d, 0x7c, 0x7c, 0x7c,
        ],
    ));
    m.extend(section(3, &[1, 0]));
    m.extend(section(7, &[1, 1, b'f', 0, 0]));
    let mut body = vec![0, 0x20, 0, 0x20, 0, 0x43];
    body.extend(1.0_f32.to_le_bytes());
    body.extend([0x94, 0x20, 0, 0x43]);
    body.extend(0.0_f32.to_le_bytes());
    body.extend([0x93, 0x20, 1, 0x20, 1, 0x44]);
    body.extend(1.0_f64.to_le_bytes());
    body.extend([0xa2, 0x20, 1, 0x44]);
    body.extend(0.0_f64.to_le_bytes());
    body.extend([0xa1, 0x0b]);
    let mut code = vec![1, body.len() as u8];
    code.extend(body);
    m.extend(section(10, &code));
    let built = relift_wasm::build(&m, "t").expect("lifts");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    let dir = support::scratch("wasm-nan");
    let main = r#"
#include <wasm.h>
extern const rl_wasm_module t_module;
int main(void)
{
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    if (!c || rl_wasm_instantiate(c, mem))
        return 1;
    uint64_t a[] = {0xff800123, UINT64_C(0xfff0000000000123)}, r[6] = {0};
    if (rl_wasm_call(c, mem, 0, a, r))
        return 2;
    if (r[0] != a[0] || r[3] != a[1])
        return 3;
    for (int i = 1; i <= 2; i++) {
        if ((r[i] & 0x7fc00000) != 0x7fc00000)
            return 4;
        if ((r[i + 3] & UINT64_C(0x7ff8000000000000)) != UINT64_C(0x7ff8000000000000))
            return 5;
    }
    return 0;
}
"#;
    let exe = support::build(&dir, &built, main);
    let out = relift_proc::command(&exe).output().expect("runs");
    assert!(
        out.status.success(),
        "{}: {}",
        out.status,
        String::from_utf8_lossy(&out.stderr)
    );
    let _ = std::fs::remove_dir_all(&dir);
}
