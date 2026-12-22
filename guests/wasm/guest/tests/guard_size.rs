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
    let first_guard = text.find("rl_wasm_trap(c, mem").expect("guard");
    assert!(text[..first_guard].contains("c->g[0] ="));
    assert!(text.matches("c->fp[").count() < 500);
}
#[test]
fn bulk_call_sites_are_not_compiled_in_the_module_table() {
    let wat = format!(
        "(module (import \"env\" \"f\" (func $f)) (func (export \"call\") {}))",
        "(call $f)".repeat(4097)
    );
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"));
    let source = dir.join("thunks.wat");
    let wasm = dir.join("thunks.wasm");
    relift_cache::write_if_changed(&source, wat.as_bytes()).expect("writes");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg(source)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        return;
    };
    assert!(out.status.success());
    let built = relift_wasm::build(&std::fs::read(wasm).expect("module"), "t").expect("lift");
    assert!(!built.module_c.contains("RL_LIFTED(t_T"));
    let mut total = 0;
    for file in built.files.iter().filter(|f| f.name.starts_with("thunk")) {
        let n = file.text.matches("RL_LIFTED(t_T").count();
        assert!((1..=4096).contains(&n));
        total += n;
    }
    assert_eq!(total, 4097);
}
#[test]
fn byte_segments_use_literal_chunks_instead_of_per_byte_expressions() {
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"));
    let source = dir.join("bytes.wat");
    let wasm = dir.join("bytes.wasm");
    let wat = format!(
        r#"(module (memory 1) (data (i32.const 0) "{}"))"#,
        r"\00\22\ff\3f".repeat(1024)
    );
    relift_cache::write_if_changed(&source, wat.as_bytes()).expect("writes");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg(source)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        return;
    };
    assert!(out.status.success());
    let built = relift_wasm::build(&std::fs::read(wasm).expect("module"), "t").expect("lift");
    assert_eq!(built.module_c.matches(r"\000\042\377\077").count(), 1024);
    assert!(built.module_c.lines().all(|line| line.len() < 4096));
}
#[test]
fn wasm_shards_bound_the_number_of_call_heavy_functions_per_job() {
    let wat = format!(
        "(module (func $f) {})",
        format!("(func {})", "(call $f)".repeat(100)).repeat(200)
    );
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"));
    let source = dir.join("budget.wat");
    let wasm = dir.join("budget.wasm");
    relift_cache::write_if_changed(&source, wat.as_bytes()).expect("writes");
    let Ok(out) = relift_proc::command("wat2wasm")
        .arg(source)
        .arg("-o")
        .arg(&wasm)
        .output()
    else {
        return;
    };
    assert!(out.status.success());
    let built = relift_wasm::build(&std::fs::read(wasm).expect("module"), "t").expect("lift");
    let max = built
        .files
        .iter()
        .filter(|f| f.name.starts_with("shard"))
        .map(|f| f.text.len())
        .max()
        .expect("shard");
    assert!(max < 2 << 20, "{max} bytes");
}
