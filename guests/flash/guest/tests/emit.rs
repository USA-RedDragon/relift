//! Our AVM2 fixtures lifted to C and compiled with `zig cc` against the
//! committed ABI header: the bare ABC files, a SWF holding one, a SWF that
//! embeds that SWF in its binary data, and Ruffle's AOT test movie. A
//! method that reads a slot a primitive wrote is linked with a stub
//! primitive and run, which proves the window stays in memory across the
//! call. The suite also compiles the vendored Ruffle playerglobal.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Instant;

use relift_flash::{Abc, Build, HEADER, build, header, lift_abc, method_symbol, table_symbol};

const FIXTURES: &str = "../../../cpus/avm2/tests/fixtures";
const RUNTIME: &str = "../../../runtime";

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn fixture(name: &str) -> Vec<u8> {
    std::fs::read(manifest().join(FIXTURES).join(name)).expect("reads the fixture")
}

fn swf_with(tags: &[swf::Tag<'_>]) -> Vec<u8> {
    let mut header = swf::Header::default_with_swf_version(10);
    header.num_frames = 1;
    let mut out = Vec::new();
    swf::write_swf(&header, tags, &mut out).expect("writes the swf");
    out
}

fn abc_swf(abc: &[u8]) -> Vec<u8> {
    swf_with(&[
        swf::Tag::FileAttributes(swf::FileAttributes::IS_ACTION_SCRIPT_3),
        swf::Tag::DoAbc2(swf::DoAbc2 {
            flags: swf::DoAbc2Flag::LAZY_INITIALIZE,
            name: swf::SwfStr::from_utf8_str("fixture"),
            data: abc,
        }),
        swf::Tag::ShowFrame,
    ])
}

fn zig() -> Command {
    relift_proc::command("zig")
}

fn out_dir(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("flash-{name}"));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("makes the dir");
    d
}

fn write(dir: &Path, b: &Build) -> Vec<PathBuf> {
    relift_cache::write_if_changed(&dir.join(HEADER), header().as_bytes())
        .expect("writes the header");
    let mut c = Vec::new();
    for a in &b.abcs {
        let sub = dir.join(a.dir());
        std::fs::create_dir_all(&sub).expect("makes the dir");
        for f in &a.files {
            let p = sub.join(&f.name);
            relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes");
            if f.name.ends_with(".c") {
                c.push(p);
            }
        }
    }
    c
}

fn cc_args(cmd: &mut Command, dir: &Path, sub: &Path) {
    let rt = manifest().join(RUNTIME);
    cmd.args([
        "cc",
        "-std=c11",
        "-O0",
        "-D_GNU_SOURCE",
        "-Werror",
        "-Werror=implicit-function-declaration",
    ])
    .arg(format!("-I{}", rt.join("core/include").display()))
    .arg(format!("-I{}", dir.display()))
    .arg(format!("-I{}", sub.display()));
}

/// Compiles every file with at most four `zig cc` at once.
fn compile(dir: &Path, files: &[PathBuf]) {
    let next = AtomicUsize::new(0);
    let errors = std::sync::Mutex::new(Vec::new());
    std::thread::scope(|s| {
        for _ in 0..4 {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, Ordering::Relaxed);
                    let Some(f) = files.get(i) else { break };
                    let mut cmd = zig();
                    cc_args(&mut cmd, dir, f.parent().expect("a parent"));
                    cmd.arg("-c").arg(f).arg("-o").arg(f.with_extension("o"));
                    let out = cmd.output().expect("runs zig cc");
                    if !out.status.success() {
                        errors.lock().expect("lock").push(format!(
                            "{}: {}",
                            f.display(),
                            String::from_utf8_lossy(&out.stderr)
                        ));
                    }
                }
            });
        }
    });
    let errors = errors.into_inner().expect("lock");
    assert!(errors.is_empty(), "{}", errors.join("\n"));
}

fn check(name: &str, b: &Build) -> usize {
    let dir = out_dir(name);
    let files = write(&dir, b);
    assert!(!files.is_empty());
    compile(&dir, &files);
    for a in &b.abcs {
        let table = a
            .files
            .iter()
            .find(|f| f.name == "table.c")
            .expect("a table");
        assert!(
            table.text.contains(&table_symbol(&a.sha256)),
            "{}",
            table.text
        );
        assert_eq!(a.undefined, 0, "{}", b.report());
    }
    files.len()
}

fn one(b: &Build) -> &Abc {
    assert_eq!(b.abcs.len(), 1, "{}", b.report());
    &b.abcs[0]
}

#[test]
fn the_fixture_abcs_lift_and_compile() {
    for name in ["Hello.abc", "Flow.abc", "Catch.abc"] {
        let data = fixture(name);
        let a = lift_abc(&data).expect("lifts");
        assert!(a.stops.is_empty(), "{name}: {:?}", a.stops);
        assert_eq!(a.lifted, a.bodies, "{name}");
        assert!(a.instructions > 0);
        let b = Build {
            abcs: vec![a],
            embedded: Vec::new(),
        };
        check(name, &b);
    }
}

#[test]
fn the_abc_hash_is_of_the_tag_data_and_embedded_movies_are_followed() {
    let data = fixture("Hello.abc");
    let inner = abc_swf(&data);
    let b = build(&inner).expect("builds");
    let a = one(&b);
    assert_eq!(a.sha256, relift_flash::sha256(&data));
    assert_eq!(a.origins[0].name, "fixture");
    assert!(a.origins[0].embedded.is_empty());
    let outer = swf_with(&[
        swf::Tag::FileAttributes(swf::FileAttributes::IS_ACTION_SCRIPT_3),
        swf::Tag::DefineBinaryData(swf::DefineBinaryData {
            id: 7,
            data: &inner,
        }),
        swf::Tag::DoAbc(&fixture("Flow.abc")),
        swf::Tag::ShowFrame,
    ]);
    let b = build(&outer).expect("builds");
    assert_eq!(b.abcs.len(), 2, "{}", b.report());
    assert_eq!(b.abcs[0].sha256, relift_flash::sha256(&fixture("Flow.abc")));
    assert_eq!(b.abcs[1].sha256, a.sha256);
    assert_eq!(b.abcs[1].origins[0].embedded, [7]);
    assert_eq!(b.embedded.len(), 1);
    assert_eq!(b.embedded[0].result, Ok(1));
    assert!(b.report().contains("embedded [7]: 1 abc"), "{}", b.report());
    check("embedded", &b);
}

#[test]
fn ruffles_aot_test_movie_lifts_and_compiles() {
    let swf = std::fs::read(
        manifest()
            .join(RUNTIME)
            .join("third_party/ruffle/core/src/avm2/aot/test.swf"),
    )
    .expect("reads test.swf");
    let b = build(&swf).expect("builds");
    let a = one(&b);
    assert!(a.stops.is_empty(), "{}", b.report());
    check("aot-test", &b);
}

#[test]
fn a_method_that_does_not_verify_gets_a_stop_entry() {
    let mut data = fixture("Hello.abc");
    let m = relift_cpu_avm2::Module::read(&data).expect("reads");
    let code = &m.bodies()[0].code;
    let at = data
        .windows(code.len())
        .position(|w| w == code.as_slice())
        .expect("the code is in the file");
    data[at] = 0xff;
    let a = lift_abc(&data).expect("lifts");
    assert_eq!(a.stops.len(), 1, "{:?}", a.stops);
    let s = &a.stops[0];
    assert!(s.reason.starts_with("verify:"), "{s:?}");
    let table = &a
        .files
        .iter()
        .find(|f| f.name == "table.c")
        .expect("a table")
        .text;
    let stop = format!(
        "rl_avm2_{}_stop{}",
        relift_flash::prefix(&a.sha256),
        s.method
    );
    assert!(
        table.contains(&format!("static RL_LIFTED({stop})")),
        "{table}"
    );
    assert!(table.contains(&format!("{{{}u, ", s.method)), "{table}");
    assert!(table.contains("rl_avm2_stop(c, abc_sha256, "), "{table}");
    check(
        "stop",
        &Build {
            abcs: vec![a],
            embedded: Vec::new(),
        },
    );
}

/// `getlocal0; getslot 1; getlocal1; add_i; returnvalue`: the add reads
/// the slot `rl_avm2_getslot` wrote.
fn slot_then_add() -> Vec<u8> {
    use swf::avm2::types::{
        AbcFile, ConstantPool, Index, Method, MethodBody, MethodFlags, Op, Script,
    };
    let ops = [
        Op::GetLocal { index: 0 },
        Op::GetSlot { index: 1 },
        Op::GetLocal { index: 1 },
        Op::AddI,
        Op::ReturnValue,
    ];
    let mut code = Vec::new();
    for op in &ops {
        swf::avm2::write::Writer::new(&mut code)
            .write_op(op)
            .expect("writes an op");
    }
    let abc = AbcFile {
        major_version: 46,
        minor_version: 16,
        constant_pool: ConstantPool {
            ints: Vec::new(),
            uints: Vec::new(),
            doubles: Vec::new(),
            strings: Vec::new(),
            namespaces: Vec::new(),
            namespace_sets: Vec::new(),
            multinames: Vec::new(),
        },
        methods: vec![Method {
            name: Index::new(0),
            params: Vec::new(),
            return_type: Index::new(0),
            flags: MethodFlags::empty(),
            body: None,
        }],
        metadata: Vec::new(),
        instances: Vec::new(),
        classes: Vec::new(),
        scripts: vec![Script {
            init_method: Index::new(0),
            traits: Vec::new(),
        }],
        method_bodies: vec![MethodBody {
            method: Index::new(0),
            max_stack: 2,
            num_locals: 2,
            init_scope_depth: 0,
            max_scope_depth: 0,
            code,
            exceptions: Vec::new(),
            traits: Vec::new(),
        }],
    };
    let mut bytes = Vec::new();
    swf::avm2::write::Writer::new(&mut bytes)
        .write(abc)
        .expect("writes the abc");
    bytes
}

const DRIVER: &str = r#"#include <rl_avm2.h>
#include <stdio.h>
RL_LIFTED(METHOD);
uint32_t rl_avm2_getslot(rl_ctx *c, uint32_t d, uint32_t obj, uint32_t i)
{
    if (obj != 2 || i != 1 || c->w[obj].payload != 9) return RL_PENDING;
    c->w[d].tag = 4;
    c->w[d].payload = 42;
    return RL_OK;
}
#define STUB(n, ...) uint32_t n(rl_ctx *c, __VA_ARGS__) { (void)c; return RL_PENDING; }
STUB(rl_avm2_add_i, uint32_t a, uint32_t b)
uint64_t rl_avm2_stop(rl_ctx *c, const uint8_t *h, uint32_t m, const char *r) { (void)c; (void)h; (void)m; (void)r; return RL_PENDING; }
uint32_t rl_avm2_undefined(rl_ctx *c, uint64_t pc, uint64_t insn) { (void)c; (void)pc; (void)insn; return RL_PENDING; }
uint64_t rl_avm2_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; return RL_PENDING; }
int main(void)
{
    rl_avm2_slot w[8];
    memset(w, 0, sizeof w);
    w[0].tag = 6; w[0].payload = 9;
    w[1].tag = 4; w[1].payload = 5;
    rl_ctx c;
    memset(&c, 0, sizeof c);
    c.w = w;
    c.slots = 8;
    uint64_t rc = METHOD(&c, NULL);
    printf("%llu %u %llu\n", (unsigned long long)rc, w[0].tag, (unsigned long long)(uint32_t)w[0].payload);
    return 0;
}
"#;

#[test]
fn a_slot_a_primitive_wrote_is_read_from_the_window() {
    let a = lift_abc(&slot_then_add()).expect("lifts");
    assert!(a.stops.is_empty(), "{:?}", a.stops);
    let c: String = a
        .files
        .iter()
        .filter(|f| f.name.starts_with("shard"))
        .map(|f| f.text.clone())
        .collect();
    let call = c
        .find("rl_avm2_getslot(c, (uint32_t)(UINT32_C(0x2)), (uint32_t)(UINT32_C(0x2)), (uint32_t)(UINT32_C(0x1)))")
        .unwrap_or_else(|| panic!("no getslot call:\n{c}"));
    assert!(c.contains("#define r4 (c->w[2].tag)"), "{c}");
    assert!(c.contains("#define r5 (c->w[2].payload)"), "{c}");
    for local in [
        "uint8_t r4 =",
        "uint64_t r5 =",
        "uint8_t r4;",
        "uint64_t r5;",
    ] {
        assert!(!c.contains(local), "slot 2 cached in a local:\n{c}");
    }
    let next = c[call..]
        .find("L_3: {")
        .expect("the getlocal1 block follows");
    assert!(
        !c[call..call + next].contains("r4 =") && !c[call..call + next].contains("r5 ="),
        "a store of slot 2 after the primitive:\n{c}"
    );
    let add = c.find("L_4: {").expect("the add_i block");
    assert!(
        c[add..].contains("r4 == ((uint8_t)0x4)"),
        "add_i reads slot 2's tag from the window:\n{c}"
    );
    let dir = out_dir("window");
    let b = Build {
        abcs: vec![a],
        embedded: Vec::new(),
    };
    let files = write(&dir, &b);
    let shard = files
        .iter()
        .find(|f| {
            f.file_name()
                .is_some_and(|n| n.to_string_lossy().starts_with("shard"))
        })
        .expect("a shard");
    let driver = dir.join("driver.c");
    relift_cache::write_if_changed(&driver, DRIVER.as_bytes()).expect("writes the driver");
    let exe = dir.join("window");
    let mut cmd = zig();
    cc_args(&mut cmd, &dir, shard.parent().expect("a parent"));
    cmd.arg(format!("-DMETHOD={}", method_symbol(&b.abcs[0].sha256, 0)))
        .arg(&driver)
        .arg(shard)
        .arg("-o")
        .arg(&exe);
    let out = cmd.output().expect("runs zig cc");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let run = relift_proc::command(&exe)
        .output()
        .expect("runs the driver");
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(String::from_utf8_lossy(&run.stdout), "0 4 47\n");
}

#[test]
fn playerglobal_compiles() {
    let swf = std::fs::read(
        manifest()
            .join(RUNTIME)
            .join("third_party/ruffle/core/prebuilt/playerglobal_avm2.swf"),
    )
    .expect("reads playerglobal");
    let t = Instant::now();
    let b = build(&swf).expect("builds");
    let lift = t.elapsed();
    let bytes: usize = b
        .abcs
        .iter()
        .flat_map(|a| &a.files)
        .map(|f| f.text.len())
        .sum();
    let t = Instant::now();
    let files = check("playerglobal", &b);
    let cc = t.elapsed();
    for a in &b.abcs {
        eprintln!(
            "playerglobal abc {}: bodies {} lifted {} instructions {} stops {}",
            relift_flash::prefix(&a.sha256),
            a.bodies,
            a.lifted,
            a.instructions,
            a.stops.len()
        );
    }
    eprintln!(
        "playerglobal: {} abc, {bytes} bytes of C in {files} files, lift+emit {lift:?}, zig cc {cc:?}",
        b.abcs.len()
    );
    eprint!("{}", b.report());
    assert!(b.abcs.iter().all(|a| a.stops.is_empty()), "{}", b.report());
}
