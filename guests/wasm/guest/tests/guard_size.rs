#[test]
fn terminal_guards_do_not_replicate_wide_windows() {
    use std::fmt::Write;
    let mut wat = String::from(
        "(module (memory 1) (global (mut i32) (i32.const 0)) (func (param i32) (local",
    );
    for _ in 0..220 {
        wat.push_str(" i32");
    }
    wat.push_str(") (global.set 0 (local.get 0))");
    for i in 1..=220 {
        let _ = write!(
            wat,
            "(local.set {i} (i32.load offset={} (local.get 0)))",
            i * 4
        );
    }
    for i in 1..=220 {
        let _ = write!(
            wat,
            "(i32.store offset={} (local.get 0) (local.get {i}))",
            i * 4
        );
    }
    wat.push_str("))");
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"));
    let source = dir.join("guard.wat");
    let wasm = dir.join("guard.wasm");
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
    let built = relift_wasm::build(&std::fs::read(wasm).expect("module"), "t").expect("lift");
    let text = built
        .files
        .iter()
        .find(|f| f.text.contains("rl_wasm_trap(c, mem"))
        .expect("shard")
        .text
        .as_str();
    assert_eq!(text.matches("rl_wasm_trap(c, mem").count(), 440);
    assert!(text.len() < 350_000, "{} bytes", text.len());
    assert!(!text.contains("switch (rl_k)"));
    assert!(text.matches("c->g[0] =").count() >= 440);
    assert!(text.matches("c->fp[").count() < 500);
}
