//! The spec testsuite's binary tests (`binary.wast`, `binary-leb128.wast`,
//! `custom.wast`) as wast2json writes them: every module must parse and every
//! `assert_malformed` or `assert_invalid` binary must be refused. The pinned
//! testsuite is fetched outside the repository; `RELIFT_WASM_SPEC` names the
//! folder that holds one wast2json folder per file. Skipped with a note
//! without it.

use std::path::{Path, PathBuf};

use relift_wasm_formats::parse;

fn spec_dir() -> Option<PathBuf> {
    std::env::var_os("RELIFT_WASM_SPEC").map(PathBuf::from)
}

fn check(dir: &Path, name: &str) -> (usize, Vec<String>) {
    let folder = dir.join(name);
    let text =
        std::fs::read_to_string(folder.join(format!("{name}.json"))).expect("reads the json");
    let doc: serde_json::Value = serde_json::from_str(&text).expect("parses the json");
    let mut cases = 0;
    let mut wrong = Vec::new();
    for c in doc["commands"].as_array().expect("commands") {
        let ty = c["type"].as_str().unwrap_or("");
        let binary = c["module_type"].as_str().is_none_or(|m| m == "binary");
        let accept = match ty {
            "module" => true,
            "assert_malformed" | "assert_invalid" if binary => false,
            _ => continue,
        };
        let Some(file) = c["filename"].as_str() else {
            continue;
        };
        let bytes = std::fs::read(folder.join(file)).expect("reads the module");
        cases += 1;
        let got = parse(&bytes);
        if got.is_ok() != accept {
            wrong.push(format!(
                "{name}:{} {file} expected {} got {:?}",
                c["line"],
                if accept { "accepted" } else { "refused" },
                got.err()
            ));
        }
    }
    (cases, wrong)
}

#[test]
fn the_spec_binary_tests_parse_or_are_refused() {
    let Some(dir) = spec_dir() else {
        eprintln!("skipped: RELIFT_WASM_SPEC is not set");
        return;
    };
    let mut total = 0;
    let mut wrong = Vec::new();
    for name in ["binary", "binary-leb128", "custom"] {
        let (n, w) = check(&dir, name);
        eprintln!("{name}: {n} cases, {} wrong", w.len());
        total += n;
        wrong.extend(w);
    }
    assert!(total > 200, "only {total} cases read");
    assert!(wrong.is_empty(), "{}", wrong.join("\n"));
}
