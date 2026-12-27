//! Executable `ref.func` coverage based on the WebAssembly core `ref_func.wast` cases.

mod support;

#[test]
fn ref_func_values_are_non_null_and_callable_through_a_table() {
    let bytes = b"\0asm\x01\0\0\0\x01\x05\x01\x60\0\x01\x7f\x03\x04\x03\0\0\0\x04\x04\x01\x70\0\x01\x09\x06\x01\x03\0\x02\0\x01\x0a\x22\x03\x04\0\x41\x0b\x0b\x04\0\x41\x2a\x0b\x16\0\x41\0\xd2\x01\x26\0\x41\0\x25\0\xd1\x04\x40\0\x0b\x41\0\x11\0\0\x0b";
    let built = relift_wasm::build(bytes, "m").expect("valid module lifts");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    assert_eq!(built.undefined, 0);
    if !support::have_clang() {
        return;
    }
    let dir = support::scratch("wasm-ref-func");
    let exe = support::build(
        &dir,
        &built,
        r#"
#include <assert.h>
#include <wasm.h>
extern const rl_wasm_module m_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&m_module, &mem);
    assert(c && !rl_wasm_instantiate(c, mem));
    uint64_t value;
    assert(!rl_wasm_call(c, mem, 2, NULL, &value) && value == 42);
    rl_wasm_free(c, mem);
}
"#,
    );
    let output = relift_proc::command(exe)
        .output()
        .expect("executes lifted C");
    assert!(output.status.success(), "{output:?}");
    std::fs::remove_dir_all(dir).expect("removes test scratch");
}
