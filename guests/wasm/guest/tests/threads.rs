//! Threads on host threads: one module instantiated once per host thread on
//! one shared memory (as a web worker instantiates a module with an imported
//! shared memory), with atomic read-modify-writes racing, a wait woken by a
//! notify from another thread, and a wait that times out. The module is the
//! text below, assembled by wabt's `wat2wasm`; skipped with a note without it
//! or without clang.

mod support;

#[test]
fn wasi_thread_spawn_links_to_the_native_bridge_and_runs_the_child() {
    if !support::have_clang() {
        return;
    }
    let dir = support::scratch("wasm-wasi-thread-spawn");
    let wat = dir.join("t.wat");
    let wasm = dir.join("t.wasm");
    relift_cache::write_if_changed(
        &wat,
        br#"(module
        (import "env" "memory" (memory 1 1 shared))
        (import "wasi" "thread-spawn" (func $spawn (param i32) (result i32)))
        (func (export "wasi_thread_start") (param $tid i32) (param $addr i32)
          (i32.atomic.store (local.get $addr) (local.get $tid))
          (drop (memory.atomic.notify (local.get $addr) (i32.const 1))))
        (func (export "run") (result i32) (local $tid i32)
          (local.set $tid (call $spawn (i32.const 4)))
          (drop (memory.atomic.wait32 (i32.const 4) (i32.const 0) (i64.const 2000000000)))
          (i32.and (i32.gt_s (local.get $tid) (i32.const 0))
            (i32.eq (local.get $tid) (i32.atomic.load (i32.const 4))))))"#,
    )
    .expect("writes module");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg("--enable-threads")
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
    let exe = support::build_with_sources(
        &dir,
        &built,
        &[],
        &["guests/wasm/run/threads.c"],
        r#"
#include <assert.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
int main(void) {
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new_import(&t_module, 1, 1, &mem);
    assert(c && !rl_wasm_instantiate(c, mem));
    int run = rl_wasm_export_index(&t_module, "run", RL_WASM_FUNC);
    uint64_t result = 0;
    assert(run >= 0 && !rl_wasm_call(c, mem, (uint32_t)run, NULL, &result));
    assert(result == 1);
    rl_wasm_free(c, mem);
}
"#,
    );
    let output = relift_proc::command(exe).output().expect("runs");
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    let _ = std::fs::remove_dir_all(dir);
}

const WAT: &str = r#"
(module
  (memory 1 1 shared)
  (func (export "add") (param $n i32)
    (block $done
      (loop $again
        (br_if $done (i32.eqz (local.get $n)))
        (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
        (drop (i64.atomic.rmw16.add_u (i32.const 16) (i64.const 1)))
        (local.set $n (i32.sub (local.get $n) (i32.const 1)))
        (br $again))))
  (func (export "count") (result i32) (i32.atomic.load (i32.const 0)))
  (func (export "count16") (result i64) (i64.atomic.load16_u (i32.const 16)))
  (func (export "wait") (result i32)
    (memory.atomic.wait32 (i32.const 8) (i32.const 0) (i64.const -1)))
  (func (export "poke") (result i32) (memory.atomic.notify (i32.const 8) (i32.const 1)))
  (func (export "nap") (result i32)
    (memory.atomic.wait64 (i32.const 24) (i64.const 0) (i64.const 2000000))))
"#;

const MAIN: &str = r#"
#include <pthread.h>
#include <stdio.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
static rl_ctx *root;
static uint8_t *mem;
static uint32_t fn(const char *n) { return (uint32_t)rl_wasm_export_index(&t_module, n, RL_WASM_FUNC); }
static rl_ctx *instance(void)
{
    rl_ctx *c = rl_wasm_new_sharing(&t_module, root);
    if (!c || rl_wasm_instantiate(c, mem))
        return NULL;
    return c;
}
static void *adder(void *arg)
{
    (void)arg;
    rl_ctx *c = instance();
    uint64_t a[1] = {100000};
    return (void *)(intptr_t)(c ? rl_wasm_call(c, mem, fn("add"), a, NULL) : 99);
}
static uint64_t woke = 77;
static void *waiter(void *arg)
{
    (void)arg;
    rl_ctx *c = instance();
    if (c)
        rl_wasm_call(c, mem, fn("wait"), NULL, &woke);
    return NULL;
}
int main(void)
{
    root = rl_wasm_new(&t_module, &mem);
    if (!root || rl_wasm_instantiate(root, mem))
        return 2;
    pthread_t t[4];
    for (int i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, adder, NULL);
    long bad = 0;
    for (int i = 0; i < 4; i++) {
        void *r;
        pthread_join(t[i], &r);
        bad |= (long)(intptr_t)r;
    }
    uint64_t r[1] = {0};
    rl_wasm_call(root, mem, fn("count"), NULL, r);
    printf("count %llu traps %ld\n", (unsigned long long)r[0], bad);
    rl_wasm_call(root, mem, fn("count16"), NULL, r);
    printf("count16 %llu\n", (unsigned long long)r[0]);
    pthread_t w;
    pthread_create(&w, NULL, waiter, NULL);
    uint64_t n[1] = {0};
    long polls = 0;
    do {
        rl_wasm_call(root, mem, fn("poke"), NULL, n);
        polls++;
    } while (n[0] == 0 && polls < 100000000);
    pthread_join(w, NULL);
    printf("notify woke %llu, wait gave %llu\n", (unsigned long long)n[0], (unsigned long long)woke);
    rl_wasm_call(root, mem, fn("nap"), NULL, r);
    printf("timed wait gave %llu\n", (unsigned long long)r[0]);
    return 0;
}
"#;

#[test]
fn threads_share_memory_atomics_and_wake_each_other() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let dir = support::scratch("wasm-threads");
    let wat = dir.join("t.wat");
    let wasm = dir.join("t.wasm");
    relift_cache::write_if_changed(&wat, WAT.as_bytes()).expect("writes");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg("--enable-threads")
        .arg(&wat)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        eprintln!("skipped: no wat2wasm");
        return;
    };
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let bytes = std::fs::read(&wasm).expect("reads the module");
    let built = relift_wasm::build(&bytes, "t").expect("lifts");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    let exe = support::build(&dir, &built, MAIN);
    let run = relift_proc::command(&exe).output().expect("runs");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "count 400000 traps 0\ncount16 6784\nnotify woke 1, wait gave 0\ntimed wait gave 2\n",
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = std::fs::remove_dir_all(&dir);
}

const WAT_IMPORTED: &str = r#"
(module
  (import "env" "memory" (memory 1 4 shared))
  (data $d "hello")
  (func (export "init")
    (if (i32.eqz (i32.atomic.rmw.cmpxchg (i32.const 64) (i32.const 0) (i32.const 1)))
      (then (memory.init $d (i32.const 100) (i32.const 0) (i32.const 5))))
    (data.drop $d))
  (func (export "peek") (result i64) (i64.load (i32.const 100)))
  (func (export "again") (memory.init $d (i32.const 0) (i32.const 0) (i32.const 1)))
  (func (export "grow") (result i32) (memory.grow (i32.const 1)))
  (func (export "size") (result i32) (memory.size)))
"#;

const MAIN_IMPORTED: &str = r#"
#include <stdio.h>
#include <wasm.h>
extern const rl_wasm_module t_module;
static uint32_t fn(const char *n) { return (uint32_t)rl_wasm_export_index(&t_module, n, RL_WASM_FUNC); }
int main(void)
{
    uint8_t *mem;
    printf("too big %s\n", rl_wasm_new_import(&t_module, 1, 8, &mem) ? "linked" : "refused");
    rl_ctx *a = rl_wasm_new_import(&t_module, 2, 4, &mem);
    if (!a || rl_wasm_instantiate(a, mem))
        return 2;
    rl_ctx *b = rl_wasm_new_sharing(&t_module, a);
    if (!b || rl_wasm_instantiate(b, mem))
        return 3;
    uint64_t r[1] = {0};
    int ta = rl_wasm_call(a, mem, fn("init"), NULL, NULL);
    int tb = rl_wasm_call(b, mem, fn("init"), NULL, NULL);
    rl_wasm_call(b, mem, fn("peek"), NULL, r);
    printf("init %d %d peek %.5s\n", ta, tb, (const char *)r);
    printf("again %s\n", rl_wasm_trap_message((uint32_t)rl_wasm_call(a, mem, fn("again"), NULL, NULL)));
    rl_wasm_call(b, mem, fn("grow"), NULL, r);
    printf("grow from %llu", (unsigned long long)r[0]);
    rl_wasm_call(a, mem, fn("size"), NULL, r);
    printf(", size seen by the other %llu\n", (unsigned long long)r[0]);
    return 0;
}
"#;

#[test]
fn an_imported_shared_memory_is_initialized_once_from_a_passive_segment() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let dir = support::scratch("wasm-imported");
    let wat = dir.join("t.wat");
    let wasm = dir.join("t.wasm");
    relift_cache::write_if_changed(&wat, WAT_IMPORTED.as_bytes()).expect("writes");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg("--enable-threads")
        .arg(&wat)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        eprintln!("skipped: no wat2wasm");
        return;
    };
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let bytes = std::fs::read(&wasm).expect("reads the module");
    let built = relift_wasm::build(&bytes, "t").expect("lifts");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    let exe = support::build(&dir, &built, MAIN_IMPORTED);
    let run = relift_proc::command(&exe).output().expect("runs");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "too big refused\ninit 0 0 peek hello\nagain out of bounds memory access\ngrow from 2, size seen by the other 3\n",
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = std::fs::remove_dir_all(&dir);
}
