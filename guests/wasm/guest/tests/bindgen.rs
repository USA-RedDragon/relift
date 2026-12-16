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
        .arg("--enable-threads")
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
#[test]
fn debug_strings_reach_guest_memory() {
    run(
        r#"(module
      (import "./t.js" "debug" (func (param i32 externref)))
      (func (export "allocate") (param i32 i32) (result i32) (i32.const 256))
      (memory 1))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        debug: function(arg0, arg1) {
            const ret = debugString(arg1);
            const ptr1 = passStringToWasm0(ret, wasm.allocate, wasm.resize);
            const len1 = WASM_VECTOR_LEN;
            getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 1, len1, true);
            getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    rlw_val error = rlw_instance(r,"Error"), obj = rlw_object(r), list = rlw_array(r);
    rlw_set(r,error,"name",rlw_string(r,"Error",5));
    rlw_set(r,error,"message",rlw_string(r,"bad",3));
    rlw_set(r,error,"stack",rlw_string(r,"at f",4));
    rlw_set(r,obj,"fail",rlw_string(r,"x\n\"\0",4));
    rlw_push(r,list,obj); rlw_push(r,list,RLW_FALSE); rlw_push(r,list,rlw_number(r,2.5));
    rlw_push(r,list,error);
    uint64_t args[]={16,list};
    assert(!rl_wasm_call(c,mem,0,args,NULL));
    const char expected[]="[Object({\"fail\":\"x\\n\\\"\\u0000\"}), false, 2.5, Error: bad\nat f]";
    assert(rl_ld32(mem,16)==256 && rl_ld32(mem,20)==sizeof expected-1);
    assert(!memcmp(mem+256,expected,sizeof expected-1));
    rlw_release(r,list); assert(!rlw_live(r));
    rlw_realm_free(r);
}
"#,
        "wasm-debug-string",
    );
}

#[test]
fn reflect_converts_the_page_options_at_startup() {
    run(
        r#"(module
      (import "./t.js" "cast" (func (param i32 i32) (result externref)))
      (import "./t.js" "read" (func (param externref externref) (result externref)))
      (import "./t.js" "missing" (func (param externref) (result i32)))
      (import "./t.js" "null" (func (param externref) (result i32)))
      (import "./t.js" "str" (func (param i32 externref)))
      (import "./t.js" "num" (func (param i32 externref)))
      (import "./t.js" "bool" (func (param externref) (result i32)))
      (import "./t.js" "done" (func (param externref) (result i32)))
      (func (export "allocate") (param i32 i32) (result i32) (i32.const 256))
      (memory 1) (data (i32.const 4) "key"))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        cast: function(arg0, arg1) {
            // Cast intrinsic for `Ref(String) -> Externref`.
            const ret = getStringFromWasm0(arg0, arg1);
            return ret;
        },
        read: function() { return handleError(function (arg0, arg1) {
            const ret = Reflect.get(arg0, arg1);
            return ret;
        }, arguments); },
        missing: function(arg0) {
            const ret = arg0 === undefined;
            return ret;
        },
        null: function(arg0) {
            const ret = arg0 === null;
            return ret;
        },
        str: function(arg0,arg1) {
            const obj = arg1;
            const ret = typeof(obj) === 'string' ? obj : undefined;
            var ptr1 = isLikeNone(ret) ? 0 : passStringToWasm0(ret, wasm.allocate, wasm.resize);
            var len1 = WASM_VECTOR_LEN;
            getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 1, len1, true);
            getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);
        },
        num: function(arg0,arg1) {
            const obj = arg1;
            const ret = typeof(obj) === 'number' ? obj : undefined;
            getDataViewMemory0().setFloat64((arg0 >>> 0) + 8 * 1, isLikeNone(ret) ? 0 : ret, true);
            getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, !isLikeNone(ret), true);
        },
        bool: function(arg0) {
            const v = arg0;
            const ret = typeof(v) === 'boolean' ? v : undefined;
            return isLikeNone(ret) ? 0xFFFFFF : ret ? 1 : 0;
        },
        done: function(arg0) {
            const ret = arg0.done;
            return isLikeNone(ret) ? 0xFFFFFF : ret ? 1 : 0;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[] = {4,3}, v;
    assert(!rl_wasm_call(c, mem, 0, a, &v));
    a[0] = rlw_object(r); a[1] = v;
    rlw_set(r, a[0], "key", rlw_number(r, 3.5));
    assert(!rl_wasm_call(c, mem, 1, a, &v) && rlw_num(r,v) == 3.5);
    uint64_t b[] = {24, v};
    assert(!rl_wasm_call(c, mem, 5, b, NULL));
    double d; memcpy(&d, mem + 32, 8);
    assert(d == 3.5 && rl_ld32(mem,24)==1);
    b[1] = a[1];
    assert(!rl_wasm_call(c, mem, 4, b, NULL));
    assert(rl_ld32(mem,24)==256 && rl_ld32(mem,28)==3 && !memcmp(mem+256,"key",3));
    for (unsigned i=0;i<4;i++) {
        a[0]=i;
        assert(!rl_wasm_call(c, mem, 2, a, &v) && v == (i==RLW_UNDEFINED));
        assert(!rl_wasm_call(c, mem, 3, a, &v) && v == (i==RLW_NULL));
        assert(!rl_wasm_call(c, mem, 6, a, &v) && v == (i<2 ? 0xffffff : i==RLW_TRUE));
        a[0] = rlw_object(r);
        rlw_set(r,a[0],"done",i);
        assert(!rl_wasm_call(c, mem, 7, a, &v) && v == (i<2 ? 0xffffff : i==RLW_TRUE));
        rlw_release(r,a[0]);
    }
    rlw_realm_free(r);
}
"#,
        "wasm-page-options",
    );
}
#[test]
fn callbacks_run_on_the_microtask_queue_and_drop_once() {
    run(
        r#"(module
      (import "./t.js" "make" (func (param i32 i32) (result externref)))
      (import "./t.js" "queue" (func (param externref)))
      (import "./t.js" "resolve" (func (param externref) (result externref)))
      (import "./t.js" "then" (func (param externref externref) (result externref)))
      (import "./t.js" "drop" (func (param externref)))
      (import "./t.js" "check" (func (param externref) (result i32)))
      (memory 1)
      (func (export "call_cb") (param i32 i32 externref)
          (i32.store (i32.const 0) (i32.add (local.get 0) (local.get 1)))
          (i32.store (i32.const 4) (i32.add (i32.load (i32.const 4)) (i32.const 1))))
      (func (export "drop_cb") (param i32 i32)
          (i32.store (i32.const 8) (i32.add (i32.load (i32.const 8)) (local.get 0)))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        make: function(arg0,arg1) {
            const ret = makeMutClosure(arg0, arg1, callback);
            return ret;
        },
        queue: function(arg0) {
            queueMicrotask(arg0);
        },
        resolve: function(arg0) {
            const ret = Promise.resolve(arg0);
            return ret;
        },
        then: function(arg0,arg1) {
            const ret = arg0.then(arg1);
            return ret;
        },
        drop: function(arg0) {
            arg0._wbg_cb_unref();
        },
        check: function(arg0) {
            const ret = typeof(arg0) === 'function';
            return ret;
        },
    };
}
function callback(arg0, arg1, arg2) {
    wasm.call_cb(arg0, arg1, arg2);
}
function makeMutClosure(arg0, arg1, f) {
    real._wbg_cb_unref = () => {
        if (--state.cnt === 0) {
            wasm.drop_cb(state.a, state.b);
        }
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={14, 8}, fn, p, q, check;
    assert(!rl_wasm_call(c, mem, 0, a, &fn));
    assert(!rl_wasm_call(c, mem, 5, &fn, &check) && check);
    host.global=rlw_object(r);
    host.loop=rlw_loop_new(r,NULL,NULL);
    rlw_val cb=fn;
    rlw_method(c,host.global,"queueMicrotask",&cb,1);
    assert(!c->trap && rl_ld32(mem,4)==0);
    rlw_run_microtasks(r);
    assert(rl_ld32(mem,4)==1);
    rl_st32(mem,4,0);
    rlw_loop_free(host.loop); rlw_release(r,host.global);
    assert(!rl_wasm_call(c, mem, 1, &fn, NULL));
    assert(!rl_wasm_call(c, mem, 2, &fn, &p));
    a[0]=p; a[1]=fn;
    assert(!rl_wasm_call(c, mem, 3, a, &q));
    assert(rlw_promise_state(r,q)==RLW_PENDING && rl_ld32(mem,4)==0);
    rlw_run_microtasks(r);
    assert(rlw_promise_state(r,q)==RLW_FULFILLED && rl_ld32(mem,4)==2 && rl_ld32(mem,0)==22);
    assert(!rl_wasm_call(c, mem, 4, &fn, NULL));
    assert(rl_ld32(mem,8)==14);
    rlw_release(r,fn); rlw_release(r,p); rlw_release(r,q);
    assert(!rlw_live(r) && rl_ld32(mem,8)==14);
    rlw_realm_free(r);
}
"#,
        "wasm-closures",
    );
}
#[test]
fn frames_and_timers_invoke_fallible_callbacks_with_balanced_stack() {
    run(
        r#"(module
      (import "./t.js" "make" (func (param i32 i32) (result externref)))
      (import "./t.js" "timeout" (func (param externref i32) (result i32)))
      (import "./t.js" "clear" (func (param i32)))
      (import "./t.js" "frame" (func (param externref externref) (result i32)))
      (memory 1)
      (func (export "__wbindgen_add_to_stack_pointer") (param i32) (result i32)
        (i32.store (i32.const 0) (i32.add (i32.load (i32.const 0)) (local.get 0)))
        (i32.const 64))
      (func (export "call_cb") (param i32 i32 i32 externref)
        (i32.store (local.get 0) (local.get 1))
        (i32.store (i32.const 4) (i32.add (i32.load (i32.const 4)) (local.get 2))))
      (func (export "drop_cb") (param i32 i32)))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        make: function(arg0,arg1) {
            const ret = makeMutClosure(arg0, arg1, callback);
            return ret;
        },
        timeout: function(arg0,arg1) {
            const ret = setTimeout(arg0, arg1);
            return ret;
        },
        clear: function(arg0) {
            const ret = clearTimeout(arg0);
            return ret;
        },
        frame: function(arg0,arg1) {
            const ret = arg0.requestAnimationFrame(arg1);
            return ret;
        },
    };
}
function callback(arg0, arg1, arg2) {
    try {
        const retptr = wasm.__wbindgen_add_to_stack_pointer(-16) >>> 0;
        wasm.call_cb(retptr, arg0, arg1, arg2);
        var r0 = getDataViewMemory0().getInt32(retptr + 4 * 0, true);
        var r1 = getDataViewMemory0().getInt32(retptr + 4 * 1, true);
        if (r1) {
            throw takeFromExternrefTable0(r0);
        }
    } finally {
        wasm.__wbindgen_add_to_stack_pointer(16);
    }
}
function makeMutClosure(arg0, arg1, f) {
    real._wbg_cb_unref = () => {
        if (--state.cnt === 0) {
            wasm.drop_cb(state.a, state.b);
        }
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
#include "loop.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r), .loop = rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={14, 8}, fn, id;
    assert(!rl_wasm_call(c, mem, 0, a, &fn));
    a[0]=fn; a[1]=0;
    assert(!rl_wasm_call(c,mem,1,a,&id) && id);
    assert(!rl_wasm_call(c,mem,2,&id,NULL));
    assert(!rl_wasm_call(c,mem,1,a,&id));
    rlw_loop_run_once(host.loop);
    assert(!c->trap && !rl_ld32(mem,0) && rl_ld32(mem,4)==8 && rl_ld32(mem,64)==14);
    a[0]=host.global; a[1]=fn;
    assert(!rl_wasm_call(c,mem,3,a,&id) && id);
    rlw_loop_frame(host.loop,123);
    assert(!c->trap && !rl_ld32(mem,0) && rl_ld32(mem,4)==16);
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-frame",
    );
}
#[test]
fn browser_objects_report_their_actual_class() {
    run(
        r#"(module
      (import "./t.js" "window" (func (param externref) (result i32)))
      (import "./t.js" "log" (func (param externref)))
      (import "./t.js" "array" (func (result externref)))
      (import "./t.js" "index" (func (param externref i32) (result externref))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        window: function(arg0) {
            let result;
            try {
                result = arg0 instanceof Window;
            } catch (_) {
                result = false;
            }
            const ret = result;
            return ret;
        },
        log: function(arg0) {
            console.info(arg0);
        },
        array: function() {
            const ret = new Array();
            return ret;
        },
        index: function(arg0, arg1) {
            const ret = arg0[arg1 >>> 0];
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={rlw_instance(r,"Window"),0}, v;
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==1);
    a[0]=rlw_string(r,"hello",5);
    assert(!rl_wasm_call(c,mem,0,a,&v) && !v);
    assert(!rl_wasm_call(c,mem,1,a,NULL));
    assert(!rl_wasm_call(c,mem,2,NULL,a));
    rlw_push(r,a[0],RLW_TRUE);
    assert(!rl_wasm_call(c,mem,3,a,&v) && v==RLW_TRUE);
    rlw_realm_free(r);
}
"#,
        "wasm-browser",
    );
}
#[test]
fn panic_hook_constructs_a_stack_and_releases_its_console_bytes() {
    run(
        r#"(module
      (import "./t.js" "new" (func (result externref)))
      (import "./t.js" "error" (func (param i32 i32)))
      (memory 1) (data (i32.const 32) "fail")
      (func (export "release") (param i32 i32 i32)
        (i32.store (i32.const 0) (local.get 0))
        (i32.store (i32.const 4) (local.get 1))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        new: function() {
            const ret = new Error();
            return ret;
        },
        error: function(arg0, arg1) {
            let deferred0_0;
            let deferred0_1;
            try {
                deferred0_0 = arg0;
                deferred0_1 = arg1;
                console.error(getStringFromWasm0(arg0, arg1));
            } finally {
                wasm.release(deferred0_0, deferred0_1, 1);
            }
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={32,4}, v;
    assert(!rl_wasm_call(c,mem,0,NULL,&v) && rlw_instanceof(r,v,"Error"));
    rlw_val stack=rlw_get(r,v,"stack");
    assert(rlw_str(r,stack,NULL));
    assert(!rl_wasm_call(c,mem,1,a,NULL));
    assert(rl_ld32(mem,0)==32 && rl_ld32(mem,4)==4);
    rlw_realm_free(r);
}
"#,
        "wasm-error",
    );
}
#[test]
fn random_and_reflection_prepare_worker_options() {
    run(
        r#"(module
      (import "./t.js" "random" (func (result f64)))
      (import "./t.js" "set" (func (param externref externref externref) (result i32)))
      (import "./t.js" "has" (func (param externref externref) (result i32))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        random: function() {
            const ret = Math.random();
            return ret;
        },
        set: function() { return handleError(function (arg0, arg1, arg2) {
            const ret = Reflect.set(arg0, arg1, arg2);
            return ret;
        }, arguments); },
        has: function() { return handleError(function (arg0, arg1) {
            const ret = Reflect.has(arg0, arg1);
            return ret;
        }, arguments); },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={rlw_object(r),rlw_string(r,"name",4),RLW_UNDEFINED}, v;
    double first, second;
    assert(!rl_wasm_call(c,mem,0,NULL,&v)); memcpy(&first,&v,8);
    assert(!rl_wasm_call(c,mem,0,NULL,&v)); memcpy(&second,&v,8);
    assert(first>=0 && first<1 && second>=0 && second<1 && first!=second);
    assert(!rl_wasm_call(c,mem,2,a,&v) && !v);
    assert(!rl_wasm_call(c,mem,1,a,&v) && v==1);
    assert(!rl_wasm_call(c,mem,2,a,&v) && v==1);
    rlw_realm_free(r);
}
"#,
        "wasm-worker-options",
    );
}
#[test]
fn worker_constructor_uses_the_configured_entry_point() {
    run(
        r#"(module
      (import "./t.js" "newWorker" (func (param i32 i32 externref) (result externref)))
      (memory 1) (data (i32.const 20) "worker.js"))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        newWorker: function() { return handleError(function (arg0, arg1, arg2) {
            const ret = new Worker(getStringFromWasm0(arg0, arg1), arg2);
            return ret;
        }, arguments); },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
static int boot(rlw_worker *w,const char *url,const char *name,void *data) {
    assert(!strcmp(name,"guest") && !strcmp(url,"worker.js"));
    *(int*)data = 1;
    return 1;
}
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    int started=0;
    rlw_bindgen host = {.realm=r,.worker_init=boot,.worker_data=&started};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={20,9,rlw_object(r)}, v;
    rlw_set(r,a[2],"name",rlw_string(r,"guest",5));
    assert(!rl_wasm_call(c,mem,0,a,&v) && rlw_instanceof(r,v,"Worker"));
    rlw_release(r,v);
    assert(started);
    rlw_realm_free(r);
}
"#,
        "wasm-worker-constructor",
    );
}
#[test]
fn worker_packets_keep_module_and_shared_memory_alive() {
    run(
        r#"(module
      (import "./t.js" "module" (func (result externref)))
      (import "./t.js" "memory" (func (result externref)))
      (import "env" "memory" (memory 1 3 shared))
      (func (export "read") (result i32) i32.const 8 i32.load))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        module: function() {
            const ret = wasmModule;
            return ret;
        },
        memory: function() {
            const ret = wasm.memory;
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem, *child_mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new(), *packet = rlw_realm_new(), *child = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t module, memory, word;
    assert(!rl_wasm_call(c,mem,0,NULL,&module));
    assert(!rl_wasm_call(c,mem,1,NULL,&memory));
    rlw_val msg = rlw_object(r), wire, copy;
    rlw_set(r,msg,"module",module);
    rlw_set(r,msg,"memory",memory);
    rlw_set(r,msg,"buffer",rlw_get(r,memory,"buffer"));
    rl_st32(mem,8,123);
    assert(rlw_clone(packet,r,msg,&wire));
    rlw_realm_free(r);
    rl_wasm_free(c,mem);
    assert(rlw_clone(child,packet,wire,&copy));
    rlw_realm_free(packet);
    rlw_val m=rlw_get(child,copy,"module"), a=rlw_get(child,copy,"memory"), b=rlw_get(child,copy,"buffer");
    assert(rlw_instanceof(child,m,"WebAssembly.Module"));
    assert(rlw_instanceof(child,a,"WebAssembly.Memory"));
    assert(rlw_instanceof(child,b,"SharedArrayBuffer") && b==rlw_get(child,a,"buffer"));
    assert(!rlw_new_sharing(child,m,b,&child_mem));
    rl_ctx *other=rlw_new_sharing(child,m,a,&child_mem);
    assert(other && other->mod==&t_module && child_mem==mem);
    rlw_bindgen h={.realm=child}; other->host=&h;
    assert(!rl_wasm_instantiate(other,child_mem));
    rlw_val view=rlw_buffer_view(other,child_mem,b,4,'i');
    const rlw_view *v=rlw_as_view(child,view);
    assert(v && v->data==child_mem && rl_ld32(v->data,8)==123);
    rl_st32(v->data,8,456);
    rlw_realm_free(child);
    assert(!rl_wasm_call(other,child_mem,2,NULL,&word) && word==456);
    assert(rl_wasm_grow(other,child_mem,0,1)==1 && rl_wasm_size(other)==131072);
    rl_wasm_free(other,child_mem);
}
"#,
        "wasm-worker-packet",
    );
}

#[test]
fn uint8_views_copy_between_guest_and_host_ranges() {
    run(
        r#"(module
      (import "./t.js" "view" (func (param externref i32 i32) (result externref)))
      (import "./t.js" "store" (func (param externref i32 i32)))
      (import "./t.js" "read" (func (param i32 i32 externref)))
      (import "./t.js" "own" (func (param i32) (result externref)))
      (import "./t.js" "slice" (func (param i32 i32) (result externref)))
      (import "./t.js" "copy" (func (param externref) (result externref)))
      (memory 1) (data (i32.const 8) "data"))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        view: function(arg0, arg1, arg2) {
            const ret = new Uint8Array(arg0, arg1 >>> 0, arg2 >>> 0);
            return ret;
        },
        store: function(arg0, arg1, arg2) {
            arg0.set(getArrayU8FromWasm0(arg1, arg2));
        },
        read: function(arg0, arg1, arg2) {
            Uint8Array.prototype.set.call(getArrayU8FromWasm0(arg0, arg1), arg2);
        },
        own: function(arg0) {
            const ret = new Uint8Array(arg0 >>> 0);
            return ret;
        },
        slice: function(arg0, arg1) {
            const ret = new Uint8Array(getArrayU8FromWasm0(arg0, arg1));
            return ret;
        },
        copy: function(arg0) {
            const ret = new Uint8Array(arg0);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c=rl_wasm_new(&t_module,&mem);
    rlw_realm *r=rlw_realm_new();
    rlw_bindgen h={.realm=r}; c->host=&h;
    assert(!rl_wasm_instantiate(c,mem));
    rlw_val span=rlw_span(c,mem,8,4,1,'u');
    size_t len;
    assert(rlw_bytes(r,span,&len)==mem+8 && len==4);
    rlw_release(r,span);
    uint64_t size=8, array, view, copy, slice;
    assert(!rl_wasm_call(c,mem,3,&size,&array));
    uint64_t args[]={rlw_get(r,array,"buffer"),2,4};
    assert(!rl_wasm_call(c,mem,0,args,&view));
    uint64_t put[]={view,8,4};
    assert(!rl_wasm_call(c,mem,1,put,NULL));
    assert(!rl_wasm_call(c,mem,5,&view,&copy));
    assert(!rl_wasm_call(c,mem,4,put+1,&slice));
    rlw_val range[]={rlw_number(r,1),rlw_number(r,3)};
    rlw_val middle=rlw_method(c,view,"slice",range,2);
    assert(rlw_instanceof(r,middle,"Uint8Array"));
    rlw_val tails=rlw_array(r);
    rlw_push(r,tails,RLW_FALSE); rlw_push(r,tails,rlw_retain(r,middle));
    rlw_val tail=rlw_method(c,tails,"slice",range,2);
    assert(rlw_length(r,tail)==1 && rlw_index(r,tail,0)==middle);
    rlw_val alias=rlw_method(c,view,"subarray",range,2);
    assert(rlw_instanceof(r,alias,"Uint8Array"));
    uint64_t read[]={32,8,array};
    assert(!rl_wasm_call(c,mem,2,read,NULL) && !memcmp(mem+32,"\0\0data\0\0",8));
    memset(mem+8,0,4);
    assert(!rl_wasm_call(c,mem,1,put,NULL));
    read[2]=copy;
    uint8_t *piece=rlw_bytes(r,middle,&len);
    assert(piece && len==2 && !memcmp(piece,"at",2));
    assert(!memcmp(rlw_bytes(r,alias,&len),"\0\0",2) && len==2);
    assert(!rl_wasm_call(c,mem,2,read,NULL) && !memcmp(mem+32,"data",4));
    read[2]=slice;
    assert(!rl_wasm_call(c,mem,2,read,NULL) && !memcmp(mem+32,"data",4));
    args[1]=5;
    assert(rl_wasm_call(c,mem,0,args,&view)==RL_WASM_TRAP_MEMORY);
    rlw_realm_free(r);
    rl_wasm_free(c,mem);
}
"#,
        "wasm-byte-copy",
    );
}
#[test]
fn a_memory_buffer_view_aliases_guest_bytes() {
    run(
        r#"(module
      (import "./t.js" "memory" (func (result externref)))
      (import "./t.js" "buffer" (func (param externref) (result externref)))
      (import "./t.js" "view" (func (param externref) (result externref)))
      (memory 1))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        memory: function() {
            const ret = wasm.memory;
            return ret;
        },
        buffer: function(arg0) {
            const ret = arg0.buffer;
            return ret;
        },
        view: function(arg0) {
            const ret = new Int32Array(arg0);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t memory,buffer,view;
    assert(!rl_wasm_call(c,mem,0,NULL,&memory));
    assert(!rl_wasm_call(c,mem,1,&memory,&buffer));
    assert(rlw_num(r,rlw_get(r,buffer,"byteLength")) == 65536);
    assert(!rl_wasm_call(c,mem,2,&buffer,&view));
    const rlw_view *v = rlw_as_view(r,view);
    assert(v && v->data==mem && v->width==4 && v->bytes==65536 && v->kind=='i');
    rlw_realm_free(r);
}
"#,
        "wasm-bindgen-memory",
    );
}
#[test]
fn dates_keep_their_timestamp() {
    run(
        r#"(module
      (import "./t.js" "now" (func (result f64)))
      (import "./t.js" "newDate" (func (result externref)))
      (import "./t.js" "fromDate" (func (param externref) (result externref)))
      (import "./t.js" "time" (func (param externref) (result f64)))
      (import "./t.js" "tz" (func (param externref) (result f64)))
)"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        now: function() {
            const ret = Date.now();
            return ret;
        },
        newDate: function() {
            const ret = new Date();
            return ret;
        },
        fromDate: function(arg0) {
            const ret = new Date(arg0);
            return ret;
        },
        time: function(arg0) {
            const ret = arg0.getTime();
            return ret;
        },
        tz: function(arg0) {
            const ret = arg0.getTimezoneOffset();
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"

extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r,.loop=rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t before,obj,bits,epoch=rlw_number(r,0),date;
    double a,b;
    assert(!rl_wasm_call(c,mem,0,NULL,&before));
    assert(!rl_wasm_call(c,mem,1,NULL,&obj));
    assert(!rl_wasm_call(c,mem,3,&obj,&bits));
    memcpy(&a,&before,8); memcpy(&b,&bits,8);
    assert(a>0 && a<=b && b-a<5000);
    assert(!rl_wasm_call(c,mem,2,&epoch,&date));
    assert(!rl_wasm_call(c,mem,3,&date,&bits) && bits==0);
    assert(!rl_wasm_call(c,mem,4,&date,&bits));
    memcpy(&a,&bits,8); assert(a>=-840 && a<=840);
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-dates-keep-their-timestamp",
    );
}
#[test]
fn message_channels_deliver_on_a_later_task() {
    run(
        r#"(module
      (import "./t.js" "channel" (func (result externref)))
)"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        channel: function() {
            const ret = new MessageChannel();
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
static int received;
static rlw_val recv(rlw_realm *r,void *data,rlw_val self,const rlw_val *a,unsigned n) {
    assert(n==1 && rlw_instanceof(r,a[0],"MessageEvent"));
    rlw_val msg=rlw_get(r,a[0],"data");
    assert(rlw_get(r,msg,"ok")==RLW_TRUE);
    rlw_release(r,msg);
    received++;
    return RLW_UNDEFINED;
}
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r,.loop=rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t channel;
    assert(!rl_wasm_call(c,mem,0,NULL,&channel));
    rlw_val a=rlw_get(r,channel,"port1"), b=rlw_get(r,channel,"port2");
    assert(rlw_instanceof(r,a,"MessagePort") && rlw_instanceof(r,b,"MessagePort"));
    rlw_set(r,b,"onmessage",rlw_function(r,recv,NULL));
    rlw_val post=rlw_get(r,a,"postMessage"), msg=rlw_object(r);
    rlw_set(r,msg,"ok",RLW_TRUE);
    rlw_call(r,post,a,&msg,1);
    rlw_set(r,msg,"ok",RLW_FALSE);
    assert(!received);
    rlw_loop_run_once(host.loop);
    assert(received==1);
    rlw_val close=rlw_get(r,b,"close");
    rlw_call(r,close,b,NULL,0);
    rlw_call(r,post,a,&msg,1);
    rlw_loop_run_once(host.loop);
    assert(received==1);
    rlw_release(r,a); rlw_release(r,b); rlw_release(r,channel);
    rlw_release(r,close); rlw_release(r,post); rlw_release(r,msg);
    assert(!rlw_live(r));
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-message-channels-deliver-on-a-later-task",
    );
}
#[test]
fn datetime_options_report_the_requested_zone() {
    run(
        r#"(module
      (import "./t.js" "fmt" (func (param externref externref) (result externref)))
      (import "./t.js" "resolved" (func (param externref) (result externref)))
)"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        fmt: function(arg0, arg1) {
            const ret = new Intl.DateTimeFormat(arg0, arg1);
            return ret;
        },
        resolved: function(arg0) {
            const ret = arg0.resolvedOptions();
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"

extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r,.loop=rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={RLW_UNDEFINED,rlw_object(r)},fmt,options;
    rlw_set(r,a[1],"timeZone",rlw_string(r,"Asia/Tokyo",10));
    assert(!rl_wasm_call(c,mem,0,a,&fmt));
    assert(!rl_wasm_call(c,mem,1,&fmt,&options));
    rlw_val tz=rlw_get(r,options,"timeZone");
    assert(!strcmp(rlw_str(r,tz,NULL),"Asia/Tokyo"));
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-datetime-options-report-the-requested-zone",
    );
}
#[test]
fn identity_distinguishes_negative_zero() {
    run(
        r#"(module
      (import "./t.js" "is" (func (param externref externref) (result i32)))
)"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        is: function(arg0, arg1) {
            const ret = Object.is(arg0, arg1);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
#include <math.h>
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r,.loop=rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={rlw_number(r,-0.0),rlw_number(r,0.0)},v;
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==0);
    a[0]=rlw_number(r,NAN);a[1]=rlw_number(r,NAN);
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==1);
    a[0]=rlw_string(r,"one",3);a[1]=rlw_string(r,"one",3);
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==1);
    a[0]=rlw_object(r);a[1]=rlw_object(r);
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==0);
    a[1]=a[0];assert(!rl_wasm_call(c,mem,0,a,&v) && v==1);
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-identity-distinguishes-negative-zero",
    );
}
#[test]
fn observers_resolve_host_constructors() {
    run(
        r#"(module
      (import "./t.js" "resize" (func (param externref) (result externref)))
      (import "./t.js" "intersect" (func (param externref) (result externref)))
      (import "./t.js" "prototype" (func (result externref)))
      (import "./t.js" "descriptor" (func (param externref externref) (result externref)))
      (import "./t.js" "offscreen" (func (param i32 i32) (result externref)))
      (import "./t.js" "socket" (func (param i32 i32) (result externref)))
      (memory 1) (data (i32.const 16) "wss://test")
)"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        offscreen: function() { return handleError(function (arg0, arg1) {
            const ret = new OffscreenCanvas(arg0 >>> 0, arg1 >>> 0);
            return ret;
        }, arguments); },
        socket: function() { return handleError(function (arg0, arg1) {
            const ret = new WebSocket(getStringFromWasm0(arg0, arg1));
            return ret;
        }, arguments); },
        resize: function(arg0) {
            const ret = new ResizeObserver(arg0);
            return ret;
        },
        intersect: function(arg0) {
            const ret = new IntersectionObserver(arg0);
            return ret;
        },
        prototype: function() {
            const ret = ResizeObserverEntry.prototype;
            return ret;
        },
        descriptor: function(arg0, arg1) {
            const ret = Object.getOwnPropertyDescriptor(arg0, arg1);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
static rlw_val ctor(rlw_realm *r,void *data,rlw_val self,const rlw_val *a,unsigned n) {
    if (n==2) {
        assert(rlw_num(r,a[0])==31 && rlw_num(r,a[1])==47);
        return rlw_instance(r,"OffscreenCanvas");
    }
    assert(n==1);return rlw_retain(r,a[0]);
}
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r,.loop=rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    host.global=rlw_object(r);
    rlw_set(r,host.global,"ResizeObserver",rlw_function(r,ctor,NULL));
    rlw_set(r,host.global,"IntersectionObserver",rlw_function(r,ctor,NULL));
    rlw_set(r,host.global,"OffscreenCanvas",rlw_function(r,ctor,NULL));
    uint64_t dims[]={31,47}, canvas;
    assert(!rl_wasm_call(c,mem,4,dims,&canvas) && rlw_instanceof(r,canvas,"OffscreenCanvas"));
    rlw_set(r,host.global,"WebSocket",rlw_function(r,ctor,NULL));
    uint64_t url[]={16,10}, socket;
    assert(!rl_wasm_call(c,mem,5,url,&socket) && !strcmp(rlw_str(r,socket,NULL),"wss://test"));
    uint64_t fn=rlw_function(r,ctor,NULL),obj;
    for(int i=0;i<2;i++)assert(!rl_wasm_call(c,mem,i,&fn,&obj) && obj==fn);
    uint64_t a[]={0,rlw_string(r,"devicePixelContentBoxSize",25)};
    assert(!rl_wasm_call(c,mem,2,NULL,a));
    assert(!rl_wasm_call(c,mem,3,a,&obj) && obj==RLW_UNDEFINED);
    rlw_set(r,a[0],"devicePixelContentBoxSize",RLW_TRUE);
    assert(!rl_wasm_call(c,mem,3,a,&obj) && rlw_get(r,obj,"value")==RLW_TRUE);
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-observers-resolve-host-constructors",
    );
}
#[test]
fn asynchronous_waiters_share_the_guest_notify_queue() {
    run(
        r#"(module
      (import "./t.js" "available" (func (result externref)))
      (import "./t.js" "wait" (func (param externref i32 i32) (result externref)))
      (memory 1 2 shared))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        available: function() {
            const ret = Atomics.waitAsync;
            return ret;
        },
        wait: function(arg0, arg1, arg2) {
            const ret = Atomics.waitAsync(arg0, arg1 >>> 0, arg2);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r,.loop=rlw_loop_new(r,NULL,NULL)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={rlw_span(c,mem,0,16,4,'i'),3,1}, result;
    assert(!rl_wasm_call(c,mem,0,NULL,&result) && rlw_kind(r,result)==RLW_K_FUNCTION);
    assert(!rl_wasm_call(c,mem,1,a,&result) && rlw_get(r,result,"async")==RLW_FALSE);
    assert(!strcmp(rlw_str(r,rlw_get(r,result,"value"),NULL),"not-equal"));
    a[2]=0;
    assert(!rl_wasm_call(c,mem,1,a,&result) && rlw_get(r,result,"async")==RLW_TRUE);
    rlw_val p = rlw_get(r,result,"value");
    assert(rlw_promise_state(r,p)==RLW_PENDING);
    assert(rl_wasm_notify(c,mem,12,1)==1);
    assert(rlw_loop_wait(host.loop,50));
    rlw_loop_run_once(host.loop);
    assert(rlw_promise_state(r,p)==RLW_FULFILLED);
    assert(!strcmp(rlw_str(r,rlw_promise_value(r,p),NULL),"ok"));
    assert(!rl_wasm_call(c,mem,1,a,&result));
    rlw_loop_free(host.loop);
    assert(!rl_wasm_notify(c,mem,12,1));
    rlw_realm_free(r);
}
"#,
        "wasm-async-notify",
    );
}
#[test]
fn descriptor_arrays_read_indices_from_the_externref_table() {
    run(
        r#"(module
      (import "./t.js" "entries" (func (param externref i32 i32)))
      (memory 1)
      (table (export "__wbindgen_externrefs") 8 externref))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        entries: function(arg0, arg1, arg2) {
            arg0.entries = getArrayJsValueViewFromWasm0(arg1, arg2);
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module,&mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t a[]={rlw_object(r),32,2};
    c->tables[0].e[5].value=RLW_TRUE;
    c->tables[0].e[7].value=RLW_NULL;
    rl_st32(mem,32,7); rl_st32(mem,36,5);
    assert(!rl_wasm_call(c,mem,0,a,NULL));
    rlw_val entries=rlw_get(r,a[0],"entries");
    assert(rlw_length(r,entries)==2 && rlw_index(r,entries,0)==RLW_NULL && rlw_index(r,entries,1)==RLW_TRUE);
    rl_st32(mem,36,8);
    assert(rl_wasm_call(c,mem,0,a,NULL)==RL_WASM_TRAP_TABLE);
    a[1]=65532;
    assert(rl_wasm_call(c,mem,0,a,NULL)==RL_WASM_TRAP_MEMORY);
    rlw_realm_free(r);
}
"#,
        "wasm-descriptor-array",
    );
}
#[test]
fn cli_enum_results_follow_the_glue_order_and_missing_sentinel() {
    run(
        r#"(module
      (import "./t.js" "visibility" (func (param externref) (result i32))))"#,
        r#"const __wbindgen_enum_State = ["pending", "done"];
function __wbg_get_imports() {
    const import0 = {
        visibility: function(arg0) {
            const ret = arg0.readyState;
            return (__wbindgen_enum_State.indexOf(ret) + 1 || 3) - 1;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module,&mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t a[]={rlw_object(r)},v;
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==2);
    rlw_set(r,a[0],"readyState",rlw_string(r,"done",4));
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==1);
    rlw_realm_free(r);
}
"#,
        "wasm-enum-result",
    );
}
#[test]
fn reflected_functions_receive_explicit_this() {
    run(
        r#"(module (import "./t.js" "invoke" (func (param externref externref externref) (result externref))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        invoke: function(arg0, arg1, arg2) {
            const ret = arg0.call(arg1, arg2);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
static rlw_val method(rlw_realm *r,void *data,rlw_val self,const rlw_val *a,unsigned n) {
    assert(self==RLW_FALSE && n==1); return rlw_retain(r,a[0]);
}
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module,&mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t a[]={rlw_function(r,method,NULL),RLW_FALSE,RLW_TRUE},v;
    assert(!rl_wasm_call(c,mem,0,a,&v) && v==RLW_TRUE);
    rlw_realm_free(r);
}
"#,
        "wasm-reflected-method",
    );
}
#[test]
fn cli_optional_string_assignment_and_type_checks() {
    run(
        r#"(module
      (import "./t.js" "set" (func (param externref i32 i32)))
      (import "./t.js" "string" (func (param externref) (result i32)))
      (import "./t.js" "object" (func (param externref) (result i32)))
      (memory 1) (data (i32.const 16) "hello"))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        set: function(arg0, arg1, arg2) {
            arg0.textContent = arg1 === 0 ? undefined : getStringFromWasm0(arg1, arg2);
        },
        string: function(arg0) {
            const ret = typeof(arg0) === 'string';
            return ret;
        },
        object: function(arg0) {
            const val = arg0;
            const ret = typeof(val) === 'object' && val !== null;
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module,&mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t a[]={rlw_object(r),16,5},v;
    assert(!rl_wasm_call(c,mem,0,a,&v));
    uint64_t s=rlw_get(r,a[0],"textContent");
    assert(!rl_wasm_call(c,mem,1,&s,&v) && v==1);
    assert(!rl_wasm_call(c,mem,2,&s,&v) && v==0);
    assert(!rl_wasm_call(c,mem,2,a,&v) && v==1);
    a[1]=0;
    assert(!rl_wasm_call(c,mem,0,a,&v));
    assert(rlw_get(r,a[0],"textContent")==RLW_UNDEFINED);
    rlw_realm_free(r);
}
"#,
        "wasm-optional-string",
    );
}
#[test]
fn cli_arrays_copy_elements_without_aliasing_the_container() {
    run(
        r#"(module
      (import "./t.js" "create" (func (param externref externref) (result externref)))
      (import "./t.js" "copy" (func (param externref) (result externref)))
      (import "./t.js" "is" (func (param externref) (result i32)))
      (import "./t.js" "push" (func (param externref externref) (result i32))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        create: function(arg0, arg1) {
            const ret = Array.of(arg0, arg1);
            return ret;
        },
        copy: function(arg0) {
            const ret = Array.from(arg0);
            return ret;
        },
        push: function(arg0, arg1) {
            const ret = arg0.push(arg1);
            return ret;
        },
        is: function(arg0) {
            const ret = Array.isArray(arg0);
            return ret;
        },
    };
}"#,
        r#"
#include <assert.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module,&mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm=r};
    c->host = &host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t args[]={rlw_object(r),RLW_TRUE},a,b,v;
    assert(!rl_wasm_call(c,mem,0,args,&a));
    assert(!rl_wasm_call(c,mem,1,&a,&b) && a!=b);
    assert(!rl_wasm_call(c,mem,2,&b,&v) && v==1);
    assert(!rl_wasm_call(c,mem,2,args,&v) && v==0);
    uint64_t append[]={a,args[0]};
    assert(!rl_wasm_call(c,mem,3,append,&v) && v==3);
    assert(rlw_index(r,a,2)==args[0]);
    rlw_release(r,a);
    assert(rlw_length(r,b)==2 && rlw_index(r,b,0)==args[0] && rlw_index(r,b,1)==RLW_TRUE);
    rlw_realm_free(r);
}
"#,
        "wasm-array-copy",
    );
}
#[test]
fn optional_numeric_properties() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param i32 externref)))
      (memory 1)
      (func (export "noop"))
      )"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = arg1.quota; getDataViewMemory0().setFloat64((arg0 >>> 0) + 8 * 1, isLikeNone(ret) ? 0 : ret, true); getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, !isLikeNone(ret), true);
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[] = {16, host.global};
    assert(!rl_wasm_call(c,mem,0,a,NULL));
    assert(!rl_ld32(mem,16));
    rlw_set(r,host.global,"quota",rlw_number(r,42.5));
    assert(!rl_wasm_call(c,mem,0,a,NULL));
    double v;
    memcpy(&v,mem+24,8);
    assert(rl_ld32(mem,16)==1 && v==42.5);
    rlw_realm_free(r);
}
"#,
        "wasm-optional-numeric-properties",
    );
}
#[test]
fn error_construction_and_logging() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param i32 i32) (result externref)))
      (import "./test_bg.js" "__wbg_1" (func (param externref externref)))
      (import "./test_bg.js" "__wbg_2" (func (result i32)))
      (memory 1)
      (func (export "noop"))
      )"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = new Error(getStringFromWasm0(arg0, arg1)); return ret;
        },
        __wbg_1: function() {
            console.error(arg0, arg1);
        },
        __wbg_2: function() {
            const ret = typeof global === 'undefined' ? undefined : global; return isLikeNone(ret) ? 0 : addToExternrefTable0(ret);
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={16,4}, v;
    memcpy(mem+16,"boom",4);
    assert(!rl_wasm_call(c,mem,0,a,&v));
    assert(rlw_instanceof(r,v,"Error"));
    rlw_val message=rlw_get(r,v,"message");
    assert(!strcmp(rlw_str(r,message,NULL),"boom"));
    a[0]=message; a[1]=v;
    assert(!rl_wasm_call(c,mem,1,a,NULL));
    assert(!rl_wasm_call(c,mem,2,NULL,&v) && v==0);
    rlw_realm_free(r);
}
"#,
        "wasm-error-construction-and-logging",
    );
}
#[test]
fn uncaught_guest_exceptions() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param i32 i32)))
      (import "./test_bg.js" "__wbg_1" (func (param externref)))
      (memory 1)
      (func (export "noop"))
      )"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            throw new Error(getStringFromWasm0(arg0, arg1));
        },
        __wbg_1: function() {
            throw arg0;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={16,4};
    memcpy(mem+16,"boom",4);
    assert(rl_wasm_call(c,mem,0,a,NULL)==RL_WASM_TRAP_EXCEPTION);
    assert(rlw_instanceof(r,host.exception,"Error"));
    rlw_val message=rlw_get(r,host.exception,"message");
    assert(!strcmp(rlw_str(r,message,NULL),"boom"));
    a[0]=message;
    assert(rl_wasm_call(c,mem,1,a,NULL)==RL_WASM_TRAP_EXCEPTION);
    assert(host.exception==message);
    rlw_realm_free(r);
}
"#,
        "wasm-uncaught-guest-exceptions",
    );
}
#[test]
fn promise_executor_is_synchronous() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param i32 i32) (result externref)))
      (import "./test_bg.js" "__wbg_1" (func (param externref externref externref) (result externref)))
      (memory 1)
      (func (export "noop"))
      (func (export "exec") (param i32 i32 externref externref)
       (i32.store (i32.const 0) (i32.add (local.get 0) (local.get 1)))
       (drop (call 1 (local.get 2) (ref.null extern) (local.get 3)))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            try { var state0 = {a: arg0, b: arg1}; var cb0 = (arg0, arg1) => { const a = state0.a; state0.a = 0; try { return executor(a, state0.b, arg0, arg1); } finally { state0.a = a; } }; const ret = new Promise(cb0); return ret; } finally { state0.a = 0; }
        },
        __wbg_1: function() {
            const ret = arg0.call(arg1, arg2); return ret;
        },
    };
}
function executor(arg0, arg1, arg2, arg3) {
    wasm.exec(arg0, arg1, arg2, arg3);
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
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={33,44},v;
    assert(!rl_wasm_call(c,mem,0,a,&v));
    assert(rl_ld32(mem,0)==77);
    assert(rlw_promise_state(r,v)==RLW_FULFILLED);
    assert(rlw_kind(r,rlw_promise_value(r,v))==RLW_K_FUNCTION);
    rlw_realm_free(r);
}
"#,
        "wasm-promise-executor-is-synchronous",
    );
}
#[test]
fn inclusive_key_range() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param externref externref) (result externref)))
      (memory 1)
      (func (export "noop"))
      )"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = IDBKeyRange.bound(arg0, arg1); return ret;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={rlw_string(r,"a",1),rlw_string(r,"c",1)},v;
    assert(!rl_wasm_call(c,mem,0,a,&v));
    assert(rlw_instanceof(r,v,"IDBKeyRange"));
    assert(rlw_get(r,v,"lower")==a[0] && rlw_get(r,v,"upper")==a[1]);
    assert(rlw_get(r,v,"lowerOpen")==RLW_FALSE);
    rlw_realm_free(r);
}
"#,
        "wasm-inclusive-key-range",
    );
}
#[test]
fn clamped_image_data_round_trip() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param externref) (result externref)))
      (import "./test_bg.js" "__wbg_1" (func (param externref i32) (result externref)))
      (import "./test_bg.js" "__wbg_2" (func (param i32 externref)))
      (memory 1)
      (func (export "noop"))
      (func (export "alloc") (param i32 i32) (result i32) i32.const 64))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = new Uint8ClampedArray(arg0); return ret;
        },
        __wbg_1: function() {
            const ret = new ImageData(arg0, arg1 >>> 0); return ret;
        },
        __wbg_2: function() {
            const ret = arg1.data; const ptr1 = passArray8ToWasm0(ret, wasm.alloc); const len1 = WASM_VECTOR_LEN; getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 1, len1, true); getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint8_t px[]={255,0,0,255,0,0,255,125};
    uint64_t a[]={rlw_u8_copy(r,px,8),1},view,image;
    assert(!rl_wasm_call(c,mem,0,a,&view) && rlw_instanceof(r,view,"Uint8ClampedArray"));
    size_t n;
    rlw_bytes(r,a[0],&n)[0]=0;
    a[0]=view;
    assert(!rl_wasm_call(c,mem,1,a,&image) && rlw_instanceof(r,image,"ImageData"));
    assert(rlw_num(r,rlw_get(r,image,"height"))==2);
    a[0]=16;a[1]=image;
    assert(!rl_wasm_call(c,mem,2,a,NULL));
    assert(rl_ld32(mem,16)==64 && rl_ld32(mem,20)==8 && !memcmp(mem+64,px,8));
    a[0]=view;a[1]=3;
    assert(rl_wasm_call(c,mem,1,a,&image)==RL_WASM_TRAP_EXCEPTION);
    rlw_realm_free(r);
}
"#,
        "wasm-clamped-image-data-round-trip",
    );
}
#[test]
fn blob_snapshot_and_revocation() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param externref externref) (result externref)))
      (import "./test_bg.js" "__wbg_1" (func (param externref) (result externref)))
      (import "./test_bg.js" "__wbg_2" (func (param i32 externref)))
      (import "./test_bg.js" "__wbg_3" (func (param i32 i32)))
      (import "./test_bg.js" "__wbg_4" (func (result externref)))
      (memory 1)
      (func (export "noop"))
      (func (export "alloc") (param i32 i32) (result i32) i32.const 256))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = new Blob(arg0, arg1); return ret;
        },
        __wbg_1: function() {
            const ret = new Blob(arg0); return ret;
        },
        __wbg_2: function() {
            const ret = URL.createObjectURL(arg1); const ptr1 = passStringToWasm0(ret, wasm.alloc, wasm.realloc); const len1 = WASM_VECTOR_LEN; getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 1, len1, true); getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);
        },
        __wbg_3: function() {
            URL.revokeObjectURL(getStringFromWasm0(arg0, arg1));
        },
        __wbg_4: function() {
            const ret = import.meta.url; return ret;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    rlw_val parts=rlw_array(r),opts=rlw_object(r),bytes=rlw_u8_copy(r,(uint8_t[]){0,254},2);
    rlw_push(r,parts,rlw_string(r,"hi",2));rlw_push(r,parts,bytes);
    rlw_set(r,opts,"type",rlw_string(r,"Text/Plain",10));
    uint64_t a[]={parts,opts},blob,second,url;
    assert(!rl_wasm_call(c,mem,0,a,&blob));
    size_t n;
    rlw_bytes(r,bytes,&n)[1]=0;
    assert(rlw_instanceof(r,blob,"Blob"));
    assert(!strcmp(rlw_str(r,rlw_get(r,blob,"type"),NULL),"text/plain"));
    assert(rlw_num(r,rlw_get(r,blob,"size"))==4);
    rlw_val list=rlw_array(r);rlw_push(r,list,blob);a[0]=list;
    assert(!rl_wasm_call(c,mem,1,a,&second));
    const char *s=rlw_str(r,rlw_get(r,second,"\001body"),&n);
    assert(n==4 && !memcmp(s,"hi\0\xfe",4));
    a[0]=16;a[1]=second;
    assert(!rl_wasm_call(c,mem,2,a,NULL));
    a[0]=rl_ld32(mem,16);a[1]=rl_ld32(mem,20);
    assert(a[1]>5 && !memcmp(mem+a[0],"blob:",5));
    rlw_val key=rlw_string(r,(char *)mem+a[0],a[1]);
    assert(rlw_object_url_lookup(&host,key)==second);
    assert(!rl_wasm_call(c,mem,3,a,NULL));
    assert(rlw_object_url_lookup(&host,key)==RLW_UNDEFINED);
    host.module_url="https://localhost/pkg/app.js";
    assert(!rl_wasm_call(c,mem,4,NULL,&url));
    assert(!strcmp(rlw_str(r,url,NULL),host.module_url));
    rlw_realm_free(r);
}
"#,
        "wasm-blob-snapshot-and-revocation",
    );
}
#[test]
fn optional_externref_callback() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param i32 i32) (result externref)))
      (memory 1)
      (func (export "noop"))
      (table (export "__wbindgen_externrefs") 8 externref)
      (func (export "__externref_table_alloc") (result i32) i32.const 6)
      (func (export "cb") (param i32 i32 i32) (i32.store (i32.const 0) (local.get 2)))
      (func (export "freecb") (param i32 i32)))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = makeMutClosure(arg0, arg1, callback); return ret;
        },
    };
}
function addToExternrefTable0(obj) {
    const idx = wasm.__externref_table_alloc();
    wasm.__wbindgen_externrefs.set(idx, obj);
    return idx;
}
function callback(arg0, arg1, arg2) {
    wasm.cb(arg0, arg1, isLikeNone(arg2) ? 0 : addToExternrefTable0(arg2));
}
function makeMutClosure(arg0, arg1, f) {
    real._wbg_cb_unref = () => {
        wasm.freecb(state.a, state.b);
    };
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
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={1,2},fn;
    assert(!rl_wasm_call(c,mem,0,a,&fn));
    rlw_val arg=rlw_instance(r,"Blob");
    rlw_call(r,fn,0,&arg,1);
    assert(!c->trap && rl_ld32(mem,0)==6 && c->tables[0].e[6].value==arg);
    arg=RLW_NULL;
    rlw_call(r,fn,0,&arg,1);
    assert(!c->trap && rl_ld32(mem,0)==0);
    rlw_realm_free(r);
}
"#,
        "wasm-optional-externref-callback",
    );
}
#[test]
fn reader_copies_blob_asynchronously() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (result externref)))
      (import "./test_bg.js" "__wbg_1" (func (param externref externref)))
      (import "./test_bg.js" "__wbg_2" (func (result externref)))
      (memory 1)
      (func (export "noop"))
      )"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = new FileReader(); return ret;
        },
        __wbg_1: function() {
            arg0.readAsArrayBuffer(arg1);
        },
        __wbg_2: function() {
            const ret = new Image(); return ret;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t reader,image;
    assert(!rl_wasm_call(c,mem,0,NULL,&reader));
    assert(rlw_instanceof(r,reader,"FileReader") && rlw_get(r,reader,"result")==RLW_NULL);
    rlw_val blob=rlw_instance(r,"Blob");
    rlw_set(r,blob,"\001body",rlw_string(r,"abc",3));
    uint64_t a[]={reader,blob};
    assert(!rl_wasm_call(c,mem,1,a,NULL));
    assert(rlw_num(r,rlw_get(r,reader,"readyState"))==1);
    rlw_run_microtasks(r);
    rlw_val result=rlw_get(r,reader,"result");
    assert(rlw_instanceof(r,result,"ArrayBuffer"));
    size_t n;
    assert(!memcmp(rlw_bytes(r,result,&n),"abc",3) && n==3);
    assert(rlw_num(r,rlw_get(r,reader,"readyState"))==2);
    assert(!rl_wasm_call(c,mem,2,NULL,&image));
    assert(rlw_instanceof(r,image,"HTMLImageElement") && rlw_get(r,image,"complete")==RLW_TRUE);
    assert(rlw_num(r,rlw_get(r,image,"naturalWidth"))==0);
    rlw_realm_free(r);
}
"#,
        "wasm-reader-copies-blob-asynchronously",
    );
}
#[test]
fn wait_worker_link() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param i32)))
      (import "./test_bg.js" "__wbg_1" (func (param i32 i32) (result externref)))
      (memory 1 2 shared)
      (func (export "noop"))
      (func (export "alloc") (param i32 i32) (result i32) i32.const 256))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const val = `onmessage = function (ev) { let [ia, index, value] = ev.data; ia = new Int32Array(ia.buffer); let result = Atomics.wait(ia, index, value); postMessage(result); }; `; const ret = typeof URL.createObjectURL === 'undefined' ? "data:application/javascript," + encodeURIComponent(val) : URL.createObjectURL(new Blob([val], { type: "text/javascript" })); const ptr1 = passStringToWasm0(ret, wasm.alloc, wasm.realloc); const len1 = WASM_VECTOR_LEN; getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 1, len1, true); getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);
        },
        __wbg_1: function() {
            const ret = new Worker(getStringFromWasm0(arg0, arg1)); return ret;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
static rlw_val reply(rlw_realm *r,void *d,rlw_val self,const rlw_val *args,unsigned n) {
    (void)self;
    assert(n==1);
    *(int *)d=!strcmp(rlw_str(r,rlw_get(r,args[0],"data"),NULL),"not-equal");
    return RLW_UNDEFINED;
}
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t a[]={16,0},worker;
    assert(!rl_wasm_call(c,mem,0,a,NULL));
    a[0]=rl_ld32(mem,16);a[1]=rl_ld32(mem,20);
    assert(a[1]>5 && !memcmp(mem+a[0],"blob:",5));
    assert(!rl_wasm_call(c,mem,1,a,&worker));
    assert(rlw_instanceof(r,worker,"Worker"));
    assert(rlw_kind(r,rlw_get(r,worker,"postMessage"))==RLW_K_FUNCTION);
    int replied=0;
    host.loop=rlw_loop_new(r,NULL,NULL);
    rlw_set(r,worker,"onmessage",rlw_function(r,reply,&replied));
    rlw_val msg=rlw_array(r);
    rlw_push(r,msg,rlw_span(c,mem,0,8,4,'i'));
    rlw_push(r,msg,rlw_number(r,0));
    rlw_push(r,msg,rlw_number(r,1));
    rlw_method(c,worker,"postMessage",&msg,1);
    assert(!replied);
    rlw_run_microtasks(r);
    assert(replied);
    rlw_loop_free(host.loop);
    rlw_realm_free(r);
}
"#,
        "wasm-wait-worker-link",
    );
}
#[test]
fn video_encoder_config_returns_a_capability_promise() {
    run(
        r#"(module
      (import "./test_bg.js" "__wbg_0" (func (param externref) (result externref)))
      (memory 1)
      (func (export "noop"))
      )"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        __wbg_0: function() {
            const ret = VideoEncoder.isConfigSupported(arg0); return ret;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t config=rlw_object(r), promise;
    rlw_set(r,config,"codec",rlw_string(r,"vp09.00.10.08",13));
    rlw_set(r,config,"width",rlw_number(r,640));
    rlw_set(r,config,"height",rlw_number(r,480));
    assert(!rl_wasm_call(c,mem,0,&config,&promise));
    assert(rlw_promise_state(r,promise)==RLW_FULFILLED);
    rlw_val result=rlw_promise_value(r,promise);
    assert(rlw_get(r,result,"supported")==RLW_FALSE);
    rlw_val actual=rlw_get(r,result,"config");
    assert(actual!=config && rlw_num(r,rlw_get(r,actual,"width"))==640);
    rlw_set(r,config,"width",rlw_number(r,0));
    assert(!rl_wasm_call(c,mem,0,&config,&promise));
    assert(rlw_promise_state(r,promise)==RLW_REJECTED);
    rlw_realm_free(r);
}
"#,
        "wasm-video-encoder-config-returns-a-capability-promise",
    );
}
#[test]
fn video_constructors_require_host_codecs_and_forward_arguments() {
    run(
        r#"(module
      (import "./test_bg.js" "enc" (func (param externref) (result externref)))
      (import "./test_bg.js" "frame" (func (param externref externref) (result externref)))
      (memory 1))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        enc: function() { return handleError(function (arg0) {
            const ret = new VideoEncoder(arg0);
            return ret;
        }, arguments); },
        frame: function() { return handleError(function (arg0, arg1) {
            const ret = new VideoFrame(arg0, arg1);
            return ret;
        }, arguments); },
    };
}
"#,
        r#"
#include <assert.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
static rlw_val create(rlw_realm *r,void *data,rlw_val self,const rlw_val *args,unsigned n) {
    assert(rlw_instanceof(r,args[0],"Source"));
    assert(n==(data ? 2 : 1));
    if (data) assert(rlw_get(r,args[1],"flip")==RLW_TRUE);
    return rlw_instance(r,data ? "VideoFrame" : "VideoEncoder");
}
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&t_module, &mem);
    rlw_realm *r = rlw_realm_new();
    rlw_bindgen host = {.realm = r, .global = rlw_object(r)};
    c->host = &host;
    assert(!rl_wasm_instantiate(c, mem));
    uint64_t args[]={rlw_instance(r,"Source"),rlw_object(r)}, v;
    rlw_set(r,args[1],"flip",RLW_TRUE);
    assert(rl_wasm_call(c,mem,0,args,&v)==RL_WASM_TRAP_EXCEPTION);
    c->trap=0;
    rlw_set(r,host.global,"VideoEncoder",rlw_function(r,create,NULL));
    rlw_set(r,host.global,"VideoFrame",rlw_function(r,create,c));
    assert(!rl_wasm_call(c,mem,0,args,&v) && rlw_instanceof(r,v,"VideoEncoder"));
    assert(!rl_wasm_call(c,mem,1,args,&v) && rlw_instanceof(r,v,"VideoFrame"));
    rlw_realm_free(r);
}
"#,
        "wasm-video-constructors",
    );
}
#[test]
fn rayon_pool_uses_shared_memory_and_the_builder_receiver() {
    run(
        r#"(module
      (import "./test_bg.js" "pool" (func (param externref externref i32) (result externref)))
      (memory 1 2 shared)
      (func (export "__wbindgen_start") (param i32)
        (drop (i32.atomic.rmw.add (i32.const 16) (i32.const 1))))
      (func (export "wbg_rayon_poolbuilder_numThreads") (param i32) (result i32) local.get 0)
      (func (export "wbg_rayon_poolbuilder_receiver") (param i32) (result i32) i32.const 13)
      (func (export "wbg_rayon_start_worker") (param i32)
        (drop (i32.atomic.rmw.add (i32.const 20) (local.get 0))))
      (func (export "wbg_rayon_poolbuilder_build") (param i32)
        (i32.store (i32.const 24) (i32.atomic.load (i32.const 16)))))"#,
        r#"function __wbg_get_imports() {
    const import0 = {
        pool: function(arg0, arg1, arg2) {
            const ret = startWorkers(arg0, arg1, wbg_rayon_PoolBuilder.__wrap(arg2));
            return ret;
        },
    };
}
"#,
        r#"
#include <assert.h>
#include <time.h>
#include <wasm.h>
#include "bindgen.h"
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c=rl_wasm_new(&t_module,&mem);
    rlw_realm *r=rlw_realm_new();
    rlw_bindgen host={.realm=r,.global=rlw_object(r)};
    c->host=&host;
    assert(!rl_wasm_instantiate(c,mem));
    uint64_t args[]={rlw_module(c),rlw_memory(c,mem),2}, promise;
    assert(!rl_wasm_call(c,mem,0,args,&promise));
    assert(rlw_promise_state(r,promise)==RLW_FULFILLED);
    assert(rl_ld32(mem,24)==2);
    for(int i=0;i<1000 && __atomic_load_n((uint32_t *)(mem+20),__ATOMIC_SEQ_CST)!=26;i++)
        nanosleep(&(struct timespec){0,1000000},NULL);
    assert(__atomic_load_n((uint32_t *)(mem+20),__ATOMIC_SEQ_CST)==26);
    args[2]=0;
    assert(!rl_wasm_call(c,mem,0,args,&promise));
    assert(rlw_promise_state(r,promise)==RLW_REJECTED);
    rlw_realm_free(r);
    rl_wasm_free(c,mem);
}
"#,
        "wasm-rayon-pool",
    );
}
