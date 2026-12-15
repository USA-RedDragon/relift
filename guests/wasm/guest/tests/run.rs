//! Modules lifted to C, built with the wasm runtime layer and run natively.

mod support;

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
