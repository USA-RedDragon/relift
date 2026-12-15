mod support;

fn run(wat: &str, js: &str, main: &str, name: &str) {
    if !support::have_clang() {
        return;
    }
    let dir = support::scratch(name);
    let source = dir.join("test.wat");
    let wasm = dir.join("test.wasm");
    relift_cache::write_if_changed(&source, wat.as_bytes()).expect("writes");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg(source)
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
    let bytes = std::fs::read(wasm).expect("reads");
    let mut built = relift_wasm::build(&bytes, "t").expect("lifts");
    let shims = relift_wasm::bindgen::generate(&bytes, js).expect("descriptors");
    assert!(shims.unsupported.is_empty(), "{:?}", shims.unsupported);
    built.module_c.push_str(&shims.c);
    let exe = support::build(&dir, &built, main);
    let out = relift_proc::command(exe).output().expect("runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let _ = std::fs::remove_dir_all(dir);
}

#[test]
fn cli_bodies_not_import_hashes_control_the_host_operations() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_a" (func $new (result externref)))
      (import "./test_bg.js" "__wbg_b" (func $set (param externref i32)))
      (import "./test_bg.js" "__wbg_c" (func $get (param externref) (result f64)))
      (func (export "test") (result f64) (local externref)
        (local.set 0 (call $new))
        (call $set (local.get 0) (i32.const -1))
        (call $get (local.get 0))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __proto__: null,
        __wbg_a: function() {
            const ret = new Object();
            return ret;
        },
        __wbg_b: function(arg0, arg1) {
            arg0.width = arg1 >>> 0;
        },
        __wbg_c: function(arg0) {
            const ret = arg0.width;
            return ret;
        },
    };
    return { './test_bg.js': import0 };
}"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t v;
    assert(!rl_wasm_call(c, mem, 3, NULL, &v));
    double n;
    memcpy(&n, &v, sizeof(n));
    assert(n == 4294967295.0);
    rlw_realm_free(r);
}
"#,
        "wasm-bindgen",
    );
}
#[test]
fn adapters_convert_strings_views_and_enums_before_calling_a_method() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_upload" (func $upload (param externref i32 i32 i32 i32 i32) (result i32)))
      (memory 1)
      (data (i32.const 14) "abc\00\43\00\44\00")
      (func (param externref i32) (result i32)
        (call $upload (local.get 0) (i32.const 14) (i32.const 3) (local.get 1) (i32.const 2) (i32.const 1))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_upload: function() { return handleError(function (arg0, arg1, arg2, arg3, arg4, arg5) {
            const ret = arg0.upload(getStringFromWasm0(arg1, arg2), getArrayU16FromWasm0(arg3, arg4), __wbindgen_enum_Test[arg5]);
            return ret;
        }, arguments); },
    };
    return { './test_bg.js': import0 };
}
const __wbindgen_enum_Test = ["a", "b-c"];
"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
static rlw_val upload(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n) {
    size_t len;
    assert(self && n == 3);
    assert(!memcmp(rlw_str(r, a[0], &len), "abc", 3) && len == 3);
    assert(!memcmp(rlw_str(r, a[2], &len), "b-c", 3) && len == 3);
    const rlw_view *v = rlw_as_view(r, a[1]);
    assert(v && v->bytes == 4 && v->width == 2 && v->data == data && v->data[2] == 68);
    return rlw_number(r, 27);
}
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    rlw_val obj = rlw_object(r);
    rlw_set(r, obj, "upload", rlw_function(r, upload, mem + 18));
    uint64_t a[] = {obj, 18}, result;
    assert(!rl_wasm_call(c, mem, 1, a, &result) && result == 27);
    a[1] = 65534;
    assert(rl_wasm_call(c, mem, 1, a, &result) == RL_WASM_TRAP_MEMORY);
    rlw_release(r, obj);
    assert(!rlw_live(r));
    rlw_realm_free(r);
}
"#,
        "wasm-bindgen-views",
    );
}
#[test]
fn startup_seeds_the_exported_table_and_preserves_the_callers_window() {
    run(
        r#"(module
      (import "./test_bg.js" "init" (func $init))
      (import "./test_bg.js" "win" (func $win (result i32)))
      (table 1 funcref)
      (table $refs (export "__wbindgen_externrefs") 1030 externref)
      (func (export "__wbindgen_export5") (result i32) (local i32 i32 i32 i32 i32 i32) (i32.const 1029))
      (func (param i32) (result externref i32)
        (call $init)
        (table.get $refs (call $win)) (local.get 0)))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        init: function() {
            const table = wasm.__wbindgen_externrefs;
            table.set(0, undefined);
            table.set(1024, undefined);
            table.set(1025, null);
            table.set(1026, true);
            table.set(1027, false);
        },
        win: function() {
            const ret = typeof window === 'undefined' ? undefined : window;
            return isLikeNone(ret) ? 0 : addToExternrefTable0(ret);
        },
    };
}
function addToExternrefTable0(obj) {
    const idx = wasm.__wbindgen_export5();
    wasm.__wbindgen_externrefs.set(idx, obj);
    return idx;
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a = 76, result[2];
    assert(!rl_wasm_call(c, mem, 3, &a, result));
    assert(result[0] == host.global && result[1] == a);
    for (unsigned i = 0; i < 4; i++) assert(c->tables[1].e[1024+i].value == i);
    rlw_realm_free(r);
}
"#,
        "wasm-startup",
    );
}
