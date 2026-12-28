use relift_emit::{Function, Insn, Options, emit};
use relift_guest::{
    Frontend,
    toy::{Toy, branch, word},
};
use std::path::Path;

const DRIVER: &str = r#"
#include <relift/arm64/abi.h>
#include <stdio.h>
extern const rl_unit rl_unit_module;
RL_LIFTED(rl_dispatch_miss){return 8;}
RL_LIFTED(rl_dispatch_jump_miss){puts("unlifted computed jump");return c->pend.pc;}
RL_LIFTED(override_fn){return 9;}
int main(void){
 rl_fn slots[1024]={0};rl_ctx c={0};c.disp_count=1024;c.disp_table=slots;
 for(unsigned i=0;i<rl_unit_module.fn_count;i++){const rl_fn_entry *f=&rl_unit_module.fns[i];slots[f->guest_addr/STEP]=f->fn;}
 for(unsigned i=512;i<=520;i+=4)if(rl_find(&c,i)||rl_indirect(&c,i)!=rl_dispatch_miss)return 1;
 for(unsigned branch=0;branch<=1;branch++){
    c.x[1]=branch;c.x[0]=512;
    if(rl_find(&c,256)(&c,NULL)!=RL_OK||c.pc!=512)return 2;
    c.x[0]=branch?516:520;
    if(rl_find(&c,256)(&c,NULL)!=RL_OK||c.pc!=c.x[0])return 3;
    c.x[0]=branch?520:516;
    if(rl_find(&c,256)(&c,NULL)!=(branch?260:264)||c.pc!=c.x[0])return 4;
 }
 c.x[0]=512;if(rl_find(&c,268)(&c,NULL)!=268||c.pc!=512)return 6;
 slots[512/STEP]=override_fn;c.x[0]=512;
 if(rl_find(&c,256)(&c,NULL)!=9)return 5;
 return 0;
}
"#;
fn run(cpu: &str, step: u32, split: bool) {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("private-{cpu}-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let blocks = [
        (256, branch(7, 1, 2)),
        (260, word(6, 0, 0)),
        (264, word(6, 0, 0)),
        (268, word(6, 0, 0)),
        (512, word(3, 0, 0)),
        (516, word(3, 0, 0)),
        (520, word(3, 0, 0)),
    ]
    .map(|(pc, bytes)| Toy.lift(&bytes, pc).unwrap());
    let functions = [
        ("source", 0..3),
        ("other", 3..4),
        ("body", 4..5),
        ("left", 5..6),
        ("right", 6..7),
    ]
    .map(|(name, r)| Function {
        entry: blocks[r.start].pc,
        name: name.into(),
        guest_name: None,
        span: r.len() as u64 * 4,
        insts: blocks[r]
            .iter()
            .map(|block| (block.pc, Insn::Lifted { block, raw: 0 }))
            .collect(),
        tables: Default::default(),
        pads: Default::default(),
        guesses: Default::default(),
        entries: Default::default(),
    });
    let mut opts = Options::default();
    if split {
        opts.piece_bytes = 1;
    }
    for (pc, t, name) in [(260, 516, "left"), (264, 520, "right")] {
        let sites = opts
            .jump_fallbacks
            .entry(256)
            .or_default()
            .entry(pc)
            .or_default();
        sites.insert(512, "body".into());
        sites.insert(t, name.into());
    }
    let out = emit(&Toy, &functions, &[], &opts);
    let parts = out.files.iter().any(|f| f.text.contains("source_part"));
    assert_eq!(parts, split);
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../runtime");
    let exe = dir.join("test");
    let mut cc = relift_proc::command("clang");
    cc.args(cfg!(target_arch = "x86_64").then_some("-mcx16"));
    cc.args(["-std=c11", "-O2", "-D_GNU_SOURCE"])
        .arg(format!("-DSTEP={step}"))
        .arg("-o")
        .arg(&exe);
    for sub in ["core", "cpus/arm64", "cpus/x64", "cpus/x86"] {
        cc.arg("-I").arg(rt.join(sub).join("include"));
    }
    for (name, text) in out
        .files
        .iter()
        .map(|f| (f.name.as_str(), f.text.as_str()))
        .chain([("main.c", DRIVER)])
    {
        let src = if cpu == "x64" {
            text.replace("relift/arm64/abi.h", "relift/x64/abi.h")
                .replace("c->x[", "c->r[")
                .replace("c.x[", "c.r[")
        } else {
            text.to_string()
        };
        let file = dir.join(name);
        relift_cache::write_if_changed(&file, src.as_bytes()).unwrap();
        if name.ends_with(".c") {
            cc.arg(file);
        }
    }
    if !split && cpu == "x64" {
        let text = out
            .files
            .iter()
            .map(|f| f.text.as_str())
            .collect::<String>();
        let body = |label: &str| {
            text.split_once(label)
                .unwrap()
                .1
                .split_once("\n}\n")
                .unwrap()
                .0
        };
        let a = body("L_104: {\n");
        let b = body("L_108: {\n");
        let scope = dir.join("scope.c");
        relift_cache::write_if_changed(&scope,format!("#include <relift/{cpu}/abi.h>\nRL_LIFTED(check_scope) {{ uint64_t r0=c->pc; if (r0) goto first; goto second;\nfirst:\n{a}\nsecond:\n{b}\n}}\n").as_bytes()).unwrap();
        let mut strict = relift_proc::command("clang");
        strict
            .args([
                "-fsyntax-only",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-pedantic",
                "-D_GNU_SOURCE",
            ])
            .args(cfg!(target_arch = "x86_64").then_some("-mcx16"));
        for sub in ["core", "cpus/arm64", "cpus/x64", "cpus/x86"] {
            strict.arg("-I").arg(rt.join(sub).join("include"));
        }
        let result = strict.arg(scope).output().unwrap();
        assert!(
            result.status.success(),
            "{}",
            String::from_utf8_lossy(&result.stderr)
        );
    }
    let build = cc.output().unwrap();
    assert!(
        build.status.success(),
        "{}",
        String::from_utf8_lossy(&build.stderr)
    );
    let result = relift_proc::command(exe).output().unwrap();
    std::fs::remove_dir_all(dir).unwrap();
    assert_eq!(result.status.code(), Some(0));
    assert_eq!(
        result.stdout,
        b"unlifted computed jump\nunlifted computed jump\nunlifted computed jump\n"
    );
}
#[test]
fn arm64_private_jump() {
    for split in [false, true] {
        run("arm64", 4, split);
    }
}
#[test]
fn x64_private_jump() {
    for split in [false, true] {
        run("x64", 1, split);
    }
}
