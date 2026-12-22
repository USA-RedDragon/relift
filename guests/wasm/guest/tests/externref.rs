mod support;

#[test]
fn table_fill_handles_both_reference_types_and_traps_before_writing() {
    if !support::have_clang() {
        return;
    }
    let dir = support::scratch("wasm-table-fill");
    let wat = dir.join("t.wat");
    let wasm = dir.join("t.wasm");
    relift_cache::write_if_changed(
        &wat,
        br#"(module
        (table $funcs 2 funcref)
        (table $refs 2 externref)
        (elem (table $funcs) (i32.const 0) func $target)
        (func (param i32 externref i32)
          (table.fill $refs (local.get 0) (local.get 1) (local.get 2)))
        (func (param i32) (result externref) (table.get $refs (local.get 0)))
        (func (param i32 i32)
          (table.fill $funcs (local.get 0) (table.get $funcs (i32.const 0)) (local.get 1)))
        (func (param i32) (result i32)
          (call_indirect $funcs (result i32) (local.get 0)))
        (func $target (result i32) (i32.const 42)))"#,
    )
    .expect("writes module");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg(&wat)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        return;
    };
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let built = relift_wasm::build(&std::fs::read(wasm).expect("module"), "t").expect("lift");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    let exe = support::build(
        &dir,
        &built,
        r#"
#include <assert.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    assert(c && !rl_wasm_instantiate(c, mem));
    const uint64_t handle = UINT64_C(0x123456789abcdef0);
    uint64_t a[] = {0, handle, 2}, v;
    assert(!rl_wasm_call(c, mem, 0, a, NULL));
    assert(!rl_wasm_call(c, mem, 1, a, &v) && v == handle);
    a[0] = 1;
    assert(!rl_wasm_call(c, mem, 1, a, &v) && v == handle);
    uint64_t overwrite[] = {1, 0, UINT32_MAX};
    assert(rl_wasm_call(c, mem, 0, overwrite, NULL) == RL_WASM_TRAP_TABLE);
    assert(!rl_wasm_call(c, mem, 1, a, &v) && v == handle);
    uint64_t fill[] = {1, 2};
    assert(rl_wasm_call(c, mem, 2, fill, NULL) == RL_WASM_TRAP_TABLE);
    assert(rl_wasm_call(c, mem, 3, fill, &v) == RL_WASM_TRAP_UNINITIALIZED_ELEMENT);
    fill[0] = 2;
    fill[1] = 0;
    assert(!rl_wasm_call(c, mem, 2, fill, NULL));
    fill[0] = 3;
    assert(rl_wasm_call(c, mem, 2, fill, NULL) == RL_WASM_TRAP_TABLE);
    fill[0] = 0;
    fill[1] = 2;
    assert(!rl_wasm_call(c, mem, 2, fill, NULL));
    assert(!rl_wasm_call(c, mem, 3, fill, &v) && v == 42);
    fill[0] = 1;
    assert(!rl_wasm_call(c, mem, 3, fill, &v) && v == 42);
    rl_wasm_free(c, mem);
}
"#,
    );
    let run = relift_proc::command(exe).output().expect("runs");
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = std::fs::remove_dir_all(dir);
}

#[test]
fn table_round_trip_does_not_treat_host_handles_as_function_indices() {
    if !support::have_clang() {
        return;
    }
    let dir = support::scratch("wasm-externref");
    let wat = dir.join("t.wat");
    let wasm = dir.join("t.wasm");
    relift_cache::write_if_changed(
        &wat,
        br#"(module
        (table 1 funcref)
        (table $refs 2 5 externref)
        (func (param i32 externref) (result externref)
          (table.set $refs (local.get 0) (local.get 1))
          (table.get $refs (local.get 0)))
        (func (param i32) (result externref) (table.get $refs (local.get 0)))
        (func (result i32)
          (table.set $refs (i32.const 1) (ref.null extern))
          (ref.is_null (table.get $refs (i32.const 1))))
        (func (param i32 externref) (result i32)
          (table.grow $refs (local.get 1) (local.get 0)))
        (func (result i32) (table.size $refs)))"#,
    )
    .expect("writes module");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg(&wat)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        return;
    };
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let built = relift_wasm::build(&std::fs::read(wasm).expect("module"), "t").expect("lift");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    let exe = support::build(
        &dir,
        &built,
        r#"
#include <assert.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    assert(c && !rl_wasm_instantiate(c, mem));
    uint64_t a[] = {1, 0x12345678}, v;
    assert(!rl_wasm_call(c, mem, 0, a, &v) && v == a[1]);
    assert(!rl_wasm_call(c, mem, 1, a, &v) && v == a[1]);
    assert(!rl_wasm_call(c, mem, 2, NULL, &v) && v == 1);
    assert(!rl_wasm_call(c, mem, 1, a, &v) && !v);
    a[0] = 0;
    assert(!rl_wasm_call(c, mem, 1, a, &v) && v == 0);
    a[0] = 2;
    assert(rl_wasm_call(c, mem, 0, a, &v) == RL_WASM_TRAP_TABLE);
    a[0] = 3;
    assert(!rl_wasm_call(c, mem, 3, a, &v) && v == 2);
    assert(!rl_wasm_call(c, mem, 4, NULL, &v) && v == 5);
    assert(!rl_wasm_call(c, mem, 1, a, &v) && v == a[1]);
    assert(!rl_wasm_call(c, mem, 3, a, &v) && v == UINT32_MAX);
    a[0] = UINT32_MAX;
    assert(rl_wasm_call(c, mem, 1, a, &v) == RL_WASM_TRAP_TABLE);
}
"#,
    );
    let run = relift_proc::command(exe).output().expect("runs");
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = std::fs::remove_dir_all(dir);
}
