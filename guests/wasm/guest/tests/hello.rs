//! A C program compiled for wasm32-wasi (the module in `RELIFT_WASM_HELLO`,
//! built from the C below; never committed) lifted to C, linked with the
//! wasm layer's WASI imports and run natively: it must print what the C
//! prints and exit with its status. Skipped with a note without it.
//!
//! ```c
//! static unsigned fib(unsigned n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
//! int main(int argc, char **argv)
//! {
//!     char buf[64];
//!     snprintf(buf, sizeof buf, "fib(20) = %u", fib(20));
//!     printf("hello, relift wasm (%d args)\n%s\n", argc, buf);
//!     double x = 0;
//!     for (int i = 1; i <= 10; i++)
//!         x += 1.0 / i;
//!     printf("H10 = %.12f\n", x);
//!     char *p = malloc(100000);
//!     memset(p, 'a', 100000);
//!     printf("malloc ok %d\n", p[99999] == 'a');
//!     return 3;
//! }
//! ```

mod support;

const MAIN: &str = r#"
#include <stdio.h>
#include <wasm.h>
extern const rl_wasm_module h_module;
int main(int argc, char **argv)
{
    uint8_t *mem;
    rl_wasi_args(argc, argv);
    rl_ctx *c = rl_wasm_new(&h_module, &mem);
    if (!c)
        return 120;
    int t = rl_wasm_instantiate(c, mem);
    if (t)
        return 121;
    int64_t f = rl_wasm_export_index(&h_module, "_start", RL_WASM_FUNC);
    if (f < 0)
        return 122;
    t = rl_wasm_call(c, mem, (uint32_t)f, NULL, NULL);
    if (t == RL_WASM_TRAP_EXIT)
        return (int)c->exit_code;
    if (t) {
        fprintf(stderr, "trap: %s at %#llx\n", rl_wasm_trap_message((uint32_t)t), (unsigned long long)c->trap_pc);
        return 123;
    }
    return 0;
}
"#;

#[test]
fn hello_world_prints_as_emitted_c() {
    let Some(path) = std::env::var_os("RELIFT_WASM_HELLO") else {
        eprintln!("skipped: RELIFT_WASM_HELLO is not set");
        return;
    };
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let bytes = std::fs::read(path).expect("reads the module");
    let built = relift_wasm::build(&bytes, "h").expect("lifts");
    assert!(built.failed.is_empty(), "{:?}", built.failed);
    assert_eq!(built.undefined, 0);
    let dir = support::scratch("wasm-hello");
    let exe = support::build(&dir, &built, MAIN);
    let out = relift_proc::command(&exe)
        .args(["a", "b"])
        .output()
        .expect("runs");
    let text = String::from_utf8_lossy(&out.stdout);
    assert_eq!(
        text,
        "hello, relift wasm (3 args)\nfib(20) = 6765\nH10 = 2.928968253968\nmalloc ok 1\n",
        "stderr: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(out.status.code(), Some(3));
    let _ = std::fs::remove_dir_all(&dir);
}
