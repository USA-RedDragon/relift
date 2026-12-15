//! Threads on host threads: one module instantiated once per host thread on
//! one shared memory (as a web worker instantiates a module with an imported
//! shared memory), with atomic read-modify-writes racing, a wait woken by a
//! notify from another thread, and a wait that times out. The module is the
//! text below, assembled by wabt's `wat2wasm`; skipped with a note without it
//! or without clang.

mod support;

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
