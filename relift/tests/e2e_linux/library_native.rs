use super::{library_fixture, tiny};

fn inspect(target: &str, tools: &[&str]) {
    if !cfg!(all(target_os = "linux", target_arch = "x86_64")) {
        return;
    }
    for tool in ["aarch64-linux-gnu-gcc", "python3"]
        .into_iter()
        .chain(tools.iter().copied())
    {
        if relift_build::find_tool(tool).is_none() {
            assert!(
                std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
                "missing {tool}"
            );
            relift_build::skip_test(&format!("missing {tool}"));
            return;
        }
    }
    let root = tiny::scratch(&format!("native-library-{target}"));
    let bin =
        std::env::var_os("RELIFT_TEST_BIN").unwrap_or_else(|| env!("CARGO_BIN_EXE_relift").into());
    let script = library_fixture::script("native.py");
    let output = relift_proc::command("python3")
        .arg(&script)
        .arg(&root)
        .arg(target)
        .env_remove(library_fixture::FIXTURE_DIR_ENV)
        .env("RELIFT", bin)
        .env("RELIFT_CACHE_DIR", root.join("cache"))
        .output()
        .unwrap();
    library_fixture::assert_success(&script, &output);
}

#[test]
fn linux_library_exports() {
    inspect("linux-x64", &["llvm-readobj", "llvm-nm"]);
}

#[test]
fn windows_library_exports() {
    inspect("windows-x64", &["zig", "llvm-readobj"]);
}

#[test]
fn macos_library_exports() {
    inspect("macos-arm64", &["zig", "llvm-objdump"]);
}

#[test]
fn macos_rejects_non_os_dependencies() {
    inspect("foreign", &["zig"]);
}

#[test]
fn rejects_unsupported_library_targets() {
    inspect("reject", &[]);
}
