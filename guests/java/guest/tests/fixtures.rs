//! The fixture programs (`tests/fixtures/java`, our own Java) linked with
//! the bootstrap library, every method lifted, the C built with the
//! runtime's JVM layer and run: stdout must equal what the host JVM
//! printed for the same classes (`tests/fixtures/expected`, written by
//! `tests/fixtures/build.sh`), byte for byte. The fixtures that start
//! threads run a second time under jobj's deterministic scheduler
//! (`--relift-set jobj.sched=deterministic`) and must print the same.

use std::path::{Path, PathBuf};

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn runtime() -> PathBuf {
    manifest().join("../../../runtime")
}

fn cc() -> String {
    std::env::var("RELIFT_JAVA_CC").unwrap_or_else(|_| "clang".into())
}

/// The runtime libraries the programs link, built once per test process.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| {
        let build = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("java-rtb");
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

fn run(name: &str, threaded: bool) -> Outcome {
    let fx = manifest().join("tests/fixtures");
    let mut classes = relift_java::read_classes(&runtime().join(relift_java::LIBRARY_CLASSES))
        .expect("reads the library");
    classes.extend(
        relift_java::read_classes(&fx.join("classes").join(name)).expect("reads the fixture"),
    );
    let built = relift_java::build(classes, name).unwrap_or_else(|e| panic!("{name}: {e}"));
    if built.undefined != 0 {
        for f in &built.files {
            let lines: Vec<&str> = f.text.lines().collect();
            for (i, _) in lines
                .iter()
                .enumerate()
                .filter(|(_, l)| l.contains("rl_undefined("))
            {
                eprintln!("{}: {}", f.name, lines[i.saturating_sub(3)..=i].join("\n"));
            }
        }
    }
    assert_eq!(built.undefined, 0, "{name}: undefined instructions");
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("java-{name}"));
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
    let want =
        std::fs::read(fx.join("expected").join(format!("{name}.out"))).expect("reads expected");
    let same = execute(name, &bin, &[], &tmp.join("got.out"), &want);
    let det = threaded.then(|| {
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
/// limit, writes its stdout (and a failing exit status) to `got_path`
/// and tells whether it equals `want`.
fn execute(name: &str, bin: &Path, args: &[&str], got_path: &Path, want: &[u8]) -> bool {
    let mut child = relift_proc::command("python3")
        .arg("-I")
        .arg(manifest().join("tests/fixtures/run.py"))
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
                eprintln!("{name} {args:?} line {}:\n  got  {a}\n  want {b}", n + 1);
                break;
            }
        }
        eprintln!(
            "{name} {args:?}: {} lines, the JVM {}",
            g.lines().count(),
            w.lines().count()
        );
        eprintln!(
            "{name} {args:?}: stdout differs from the JVM's (see {}); stderr:\n{}",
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
    "Arrays",
    "Objects",
    "Statics",
    "Exceptions",
    "Switches",
    "Casts",
    "Reflect",
    "Collect",
    "Monitors",
    "Threads",
    "MultiArrays",
];

/// The fixtures that start threads, run again under the deterministic
/// scheduler.
const THREADED: &[&str] = &["Monitors", "Threads"];

#[test]
fn every_fixture_prints_what_the_jvm_printed() {
    let only = std::env::var("RELIFT_JAVA_FIXTURE").ok();
    let mut failed = Vec::new();
    println!("fixture\tlifted\tmethods\tinstructions\tinterpreted\tidentical\tdeterministic");
    for name in FIXTURES {
        if only.as_deref().is_some_and(|o| o != *name) {
            continue;
        }
        let o = run(name, THREADED.contains(name));
        let yes = |b: bool| if b { "yes" } else { "no" };
        println!(
            "{name}\t{}\t{}\t{}\t0\t{}\t{}",
            o.lifted,
            o.methods,
            o.instructions,
            yes(o.same),
            o.det.map_or("-", yes)
        );
        if !o.same || o.det == Some(false) {
            failed.push(*name);
        }
    }
    assert!(failed.is_empty(), "differ: {failed:?}");
}

#[test]
fn switch_targets_include_default_and_merge_shared_cases() {
    use relift_java::{lift, link::Program};

    let name = "Switches";
    let fx = manifest().join("tests/fixtures");
    let mut classes = relift_java::read_classes(&runtime().join(relift_java::LIBRARY_CLASSES))
        .expect("reads the library");
    classes.extend(
        relift_java::read_classes(&fx.join("classes").join(name)).expect("reads the fixture"),
    );
    let p = Program::link(classes).unwrap();
    let class = p.id(name).unwrap();
    let id = p
        .find_method(class, "dense", "(I)Ljava/lang/String;")
        .unwrap();
    let slots = u16::try_from(p.max_frame()).unwrap();
    let method = lift::method(&p, id, slots).unwrap().unwrap();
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
    let mut classes = relift_java::read_classes(&runtime().join(relift_java::LIBRARY_CLASSES))
        .expect("reads the library");
    let fx = manifest().join("tests/fixtures/classes/Arith");
    let mut c = relift_java::read_classes(&fx).expect("reads");
    let main = c[0]
        .methods
        .iter_mut()
        .find(|m| m.name == "main")
        .expect("main");
    if let Some(code) = main.code.as_mut() {
        code.code[0] = 0xa8;
    }
    classes.extend(c);
    let e = relift_java::build(classes, "Arith").expect_err("jsr does not lift");
    assert!(
        e.to_string()
            .starts_with("Arith.main([Ljava/lang/String;)V"),
        "{e}"
    );
}
