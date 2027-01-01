//! The Java guest's fixture programs and bootstrap library, compiled to
//! DEX by d8 (`tests/fixtures/build.sh`, one closed world), every method
//! lifted, the C built with the runtime's Java layer and run: stdout must
//! equal what the host JVM printed for the same programs (the Java guest's
//! `tests/fixtures/expected`), byte for byte. The fixtures that start
//! threads run a second time under jobj's deterministic scheduler
//! (`--relift-set jobj.sched=deterministic`) and must print the same.

use std::path::{Path, PathBuf};

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn runtime() -> PathBuf {
    manifest().join("../../../runtime")
}

fn dex(name: &str) -> PathBuf {
    manifest().join(format!("tests/fixtures/dex/{name}/classes.dex"))
}

fn cc() -> String {
    std::env::var("RELIFT_JAVA_CC").unwrap_or_else(|_| "clang".into())
}

/// The runtime libraries the programs link, built once per test process.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| {
        let build = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("android-rtb");
        let libs: Vec<PathBuf> = ["librelift_jvm.a", "librelift_jobj.a", "librelift_core.a"]
            .iter()
            .map(|n| build.join(n))
            .collect();
        let mk = relift_proc::command("make")
            .arg("-C")
            .arg(runtime())
            .arg("-j4")
            .arg(format!("BUILD={}", build.display()))
            .args(&libs)
            .output()
            .expect("runs make");
        assert!(
            mk.status.success(),
            "{}",
            String::from_utf8_lossy(&mk.stderr)
        );
        libs
    })
}

fn host_ldlibs() -> Vec<String> {
    let out = relift_proc::command("make")
        .arg("-s")
        .arg("-C")
        .arg(runtime())
        .arg("print-ldlibs")
        .output()
        .expect("runs make");
    String::from_utf8_lossy(&out.stdout)
        .split_whitespace()
        .map(str::to_owned)
        .collect()
}

const MAIN: &str = "#include <relift/jvm/abi.h>\nextern const rl_jvm_image rl_jvm_program;\nint main(int argc, char **argv) { return rl_jvm_main(&rl_jvm_program, 4u << 20, argc, argv); }\n";

/// One fixture's outcome.
struct Outcome {
    lifted: usize,
    methods: usize,
    instructions: usize,
    same: bool,
    /// Under the deterministic scheduler, for the fixtures that start
    /// threads.
    det: Option<bool>,
}

fn run(name: &str) -> Outcome {
    let files = vec![
        relift_android::read_dex(&dex("library")).expect("reads the library"),
        relift_android::read_dex(&dex(name)).expect("reads the fixture"),
    ];
    let built = relift_android::build(files, name).unwrap_or_else(|e| panic!("{name}: {e}"));
    assert_eq!(built.undefined, 0, "{name}: undefined instructions");
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("android-{name}"));
    let _ = std::fs::remove_dir_all(&tmp);
    std::fs::create_dir_all(&tmp).expect("makes the dir");
    let mut sources = Vec::new();
    for f in &built.files {
        let p = tmp.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes");
        if f.name.ends_with(".c") {
            sources.push(p);
        }
    }
    let main = tmp.join("main.c");
    relift_cache::write_if_changed(&main, MAIN.as_bytes()).expect("writes");
    sources.push(main);
    let rt = runtime();
    let bin = tmp.join("prog");
    let mut c = relift_proc::command(cc());
    c.args([
        "-std=gnu11",
        "-O1",
        "-w",
        "-ffp-contract=off",
        "-fno-fast-math",
        "-D_GNU_SOURCE",
    ]);
    for d in ["core/include", "cpus/jobj/include", "cpus/jvm/include"] {
        c.arg(format!("-I{}", rt.join(d).display()));
    }
    c.arg(format!("-I{}", tmp.display())).args(&sources);
    let libs = runtime_libs();
    c.args(libs)
        .args(libs)
        .args(host_ldlibs())
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(&bin);
    let out = c.output().expect("runs the compiler");
    assert!(
        out.status.success(),
        "{name}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let want = std::fs::read(manifest().join(format!(
        "../../java/guest/tests/fixtures/expected/{name}.out"
    )))
    .expect("reads expected");
    let same = execute(name, &bin, &[], &tmp.join("got.out"), &want);
    let det = THREADED.contains(&name).then(|| {
        execute(
            name,
            &bin,
            &["--relift-set", "jobj.sched=deterministic"],
            &tmp.join("got-det.out"),
            &want,
        )
    });
    Outcome {
        lifted: built.lifted,
        methods: built.lifted + built.natives + built.abstracts,
        instructions: built.instructions,
        same,
        det,
    }
}

/// Runs `bin` with `args` under a 1 GiB address-space cap and a 60 s
/// limit, writes its stdout (and a failing exit status) to `got_path`, and
/// whether it printed exactly `want`.
fn execute(name: &str, bin: &Path, args: &[&str], got_path: &Path, want: &[u8]) -> bool {
    let mut child = relift_proc::command("python3")
        .arg("-I")
        .arg(manifest().join("../../java/guest/tests/fixtures/run.py"))
        .arg(bin)
        .args(args)
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .expect("runs");
    let start = std::time::Instant::now();
    while child.try_wait().expect("waits").is_none() {
        if start.elapsed() > std::time::Duration::from_secs(60) {
            child.kill().expect("stops the program after 60 s");
        }
        std::thread::sleep(std::time::Duration::from_millis(10));
    }
    let out = child.wait_with_output().expect("reads its output");
    let mut got = out.stdout.clone();
    if !out.status.success() {
        got.extend_from_slice(format!("exit {}\n", out.status.code().unwrap_or(-1)).as_bytes());
    }
    relift_cache::write_if_changed(got_path, &got).expect("writes");
    let same = got == want;
    if !same {
        let g = String::from_utf8_lossy(&got);
        let w = String::from_utf8_lossy(want);
        for (n, (a, b)) in g.lines().zip(w.lines()).enumerate() {
            if a != b {
                eprintln!("{name} line {}:\n  got  {a}\n  want {b}", n + 1);
                break;
            }
        }
        eprintln!(
            "{name}: {} lines, the JVM {}; see {}; stderr:\n{}",
            g.lines().count(),
            w.lines().count(),
            got_path.display(),
            String::from_utf8_lossy(&out.stderr)
        );
    }
    same
}

const FIXTURES: &[&str] = &[
    "Arith",
    "Wide",
    "Strings",
    "Statics",
    "Exceptions",
    "Switches",
    "Reflect",
    "Collect",
    "Arrays",
    "Objects",
    "Casts",
    "MultiArrays",
    "Monitors",
    "Threads",
];

/// The fixtures that start threads: they run a second time under jobj's
/// deterministic scheduler and must print the same.
const THREADED: &[&str] = &["Monitors", "Threads"];

#[test]
fn every_fixture_prints_what_the_jvm_printed() {
    let only = std::env::var("RELIFT_ANDROID_FIXTURE").ok();
    let mut failed = Vec::new();
    println!("fixture\tlifted\tmethods\tinstructions\tinterpreted\tidentical\tdeterministic");
    for name in FIXTURES.iter().copied() {
        if only.as_deref().is_some_and(|o| o != name) {
            continue;
        }
        let o = run(name);
        println!(
            "{name}\t{}\t{}\t{}\t0\t{}\t{}",
            o.lifted,
            o.methods,
            o.instructions,
            if o.same { "yes" } else { "no" },
            match o.det {
                Some(true) => "yes",
                Some(false) => "no",
                None => "-",
            }
        );
        if !o.same || o.det == Some(false) {
            failed.push(name);
        }
    }
    assert!(failed.is_empty(), "differ: {failed:?}");
}

#[test]
fn switch_targets_include_default_and_merge_shared_cases() {
    use relift_android::{lift, link::Program};

    let name = "Switches";
    let files = vec![
        relift_android::read_dex(&dex("library")).expect("reads the library"),
        relift_android::read_dex(&dex(name)).expect("reads the fixture"),
    ];
    let p = Program::link(files).unwrap();
    let class = p.id(name).unwrap();
    let id = p
        .find_method(class, "dense", "(I)Ljava/lang/String;")
        .unwrap();
    let slots = u16::try_from(p.max_frame()).unwrap();
    let method = lift::method(&p, id, slots, &mut lift::Data::default())
        .unwrap()
        .unwrap();
    let targets = method
        .blocks
        .values()
        .map(lift::dynamic_targets)
        .find(|v| !v.is_empty())
        .unwrap();
    assert_eq!(targets.len(), 6);
    assert!(targets.windows(2).all(|pair| pair[0] < pair[1]));
    assert!(targets.iter().all(|pc| method.blocks.contains_key(pc)));
}

#[test]
fn a_method_that_does_not_lift_names_itself() {
    let lib = relift_android::read_dex(&dex("library")).expect("reads the library");
    let mut fx = relift_android::read_dex(&dex("Arith")).expect("reads");
    let main = fx
        .classes
        .iter_mut()
        .flat_map(|c| c.direct_methods.iter_mut())
        .find(|m| m.name == "main")
        .expect("main");
    if let Some(code) = main.code.as_mut() {
        code.insns[0] = 0x003e;
    }
    let e = relift_android::build(vec![lib, fx], "Arith").expect_err("0x3e does not lift");
    assert!(
        e.to_string()
            .starts_with("LArith;->main([Ljava/lang/String;)V: "),
        "{e}"
    );
}

#[test]
fn the_entry_requires_a_static_main() {
    let lib = relift_android::read_dex(&dex("library")).expect("reads the library");
    let mut fx = relift_android::read_dex(&dex("Arith")).expect("reads");
    let cls = fx
        .classes
        .iter_mut()
        .find(|c| c.descriptor == "LArith;")
        .expect("Arith");
    let index = cls
        .direct_methods
        .iter()
        .position(|m| m.name == "main")
        .expect("main");
    let mut main = cls.direct_methods.remove(index);
    main.access_flags &= !relift_android::link::ACC_STATIC;
    let code = main.code.as_mut().expect("method body");
    code.registers = 2;
    code.ins = 2;
    code.outs = 0;
    code.insns = vec![0x000e];
    code.tries.clear();
    code.lines.clear();
    cls.virtual_methods.push(main);
    let result = relift_android::build(vec![lib, fx], "Arith");
    let Err(relift_android::BuildError::Link(message)) = result else {
        panic!("instance main should cause a link error");
    };
    assert_eq!(message, "Arith has no static main(String[])");
}

#[test]
fn a_missing_native_stops_the_build() {
    let mut lib = relift_android::read_dex(&dex("library")).expect("reads the library");
    let fx = relift_android::read_dex(&dex("Arith")).expect("reads");
    let m = lib
        .classes
        .iter_mut()
        .find(|c| c.descriptor == "Ljava/lang/Math;")
        .and_then(|c| c.direct_methods.iter_mut().find(|m| m.name == "sqrt"))
        .expect("Math.sqrt");
    m.name = "cbrt".into();
    let e = relift_android::build(vec![lib, fx], "Arith").expect_err("no cbrt native");
    assert_eq!(
        e.to_string(),
        "native method Ljava/lang/Math;->cbrt(D)D has no implementation"
    );
}
