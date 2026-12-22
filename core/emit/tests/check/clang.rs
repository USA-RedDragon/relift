//! The shared check of `relift-emit-check` on C: each batch of blocks is
//! emitted through `relift-emit` as one function per block, compiled with
//! clang at the lifted-code flags (`-ffp-contract=off` included), linked
//! with the runtime's FP, binary16 and cipher helpers and a harness, and run
//! on the check's states. Floating point goes through the guest-exact
//! helpers with FPCR zero, which round to nearest even with no flush to zero
//! or default NaN, the IR's own rules. Skipped with a note when clang is not
//! on `PATH`.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_emit::{Function, Insn, Options, emit};
use relift_emit_check::ops::{CONST, GUARD, file};
use relift_emit_check::{Bytes, Input, Printer, Profile, Snap, WINDOW, fill};
use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::interp::Monitor;
use relift_ir::{Block, CryptoOp, FpOp, FpRound, Reg, RegFile, Width};

/// The boolean slot in the current ARM64 ABI used to hold register `f7`.
const FLAG_BIT: u32 = 0;

/// The frontend of the check's register file: registers of up to 64 bits in
/// `c->x`, wider ones in `c->v`, `f7` in `c->nzcv[0]`; the test
/// intrinsics and the guard's slow path come from `check.h`.
struct Check;

impl Frontend for Check {
    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        file()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        None
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, _bytes: &[u8], _pc: u64) -> Result<Block, LiftFailure> {
        Err(LiftFailure {
            insn: 0,
            message: "the check lifts nothing".into(),
        })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &[
            "relift/arm64/abi.h",
            "relift/arm64/fp_slow.h",
            "relift/arm64/fp16.h",
            "relift/arm64/crypto.h",
            "check.h",
        ]
    }

    fn home(&self, reg: Reg) -> Home {
        let i = reg.index();
        if i == 7 {
            Home::Flag {
                word: "c->nzcv[0]".into(),
                bit: FLAG_BIT,
            }
        } else if file().width(reg).bits() > 64 {
            Home::Field(format!("c->v[{i}].q"))
        } else {
            Home::Field(format!("c->x[{i}]"))
        }
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        let wide: Vec<String> = args.iter().map(|a| format!("(rl_u128)({a})")).collect();
        Some(match name {
            "t.hash1" | "t.wide" => format!("t_hash1({})", wide[0]),
            "t.hash2" => format!("t_hash2({}, {})", wide[0], wide[1]),
            "t.effect" => "t_effect()".into(),
            "t.const" => format!(
                "(((rl_u128)UINT64_C({:#x}) << 64) | UINT64_C({:#x}))",
                (CONST >> 64) as u64,
                CONST as u64
            ),
            "t.nop" => "(void)0".into(),
            _ => return None,
        })
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_svc(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "&c->excl"
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        fp(op, from.bits(), to.bits(), args)
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        Some(match op {
            CryptoOp::AesSubBytes => format!("rl_aes_subbytes({arg})"),
            CryptoOp::AesInvSubBytes => format!("rl_aes_invsubbytes({arg})"),
            CryptoOp::AesMixColumns => format!("rl_aesmc({arg})"),
            CryptoOp::AesInvMixColumns => format!("rl_aesimc({arg})"),
        })
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, _pc: u64, _insn: u64) -> Option<String> {
        (code == GUARD).then(|| "t_slow(c, mem)".to_string())
    }
}

/// The runtime's `enum rl_rmode` value for an IR rounding direction.
fn rmode(r: FpRound) -> &'static str {
    match r {
        FpRound::TiesEven => "RL_RM_NEAREST",
        FpRound::Ceil => "RL_RM_POSINF",
        FpRound::Floor => "RL_RM_NEGINF",
        FpRound::Zero => "RL_RM_ZERO",
        FpRound::TiesAway => "RL_RM_AWAY",
    }
}

/// The guest-exact helper call for `op` from `f` to `t` bits, with FPCR
/// zero; binary16 operations go to `relift/arm64/fp16.h`.
fn fp(op: FpOp, f: u32, t: u32, args: &[String]) -> Option<String> {
    let arg = |i: usize| args.get(i).cloned().unwrap_or_default();
    let half = match op {
        FpOp::ToSInt(_) | FpOp::ToUInt(_) => f == 16,
        FpOp::FromSInt | FpOp::FromUInt => t == 16,
        FpOp::Convert => f == 16 || t == 16,
        _ => t == 16,
    };
    let unsigned = u8::from(matches!(op, FpOp::ToUInt(_) | FpOp::FromUInt));
    if half {
        return Some(match op {
            FpOp::Add | FpOp::Sub | FpOp::Mul | FpOp::Div => {
                format!("rl_fp16_{}({}, {})", fp_name(op), arg(0), arg(1))
            }
            FpOp::Sqrt => format!("rl_fp16_sqrt({})", arg(0)),
            FpOp::MulAdd => format!("rl_fp16_muladd({}, {}, {})", arg(0), arg(1), arg(2)),
            FpOp::RoundInt(r) => format!("rl_fp16_round_int({}, {})", arg(0), rmode(r)),
            FpOp::ToSInt(r) | FpOp::ToUInt(r) => {
                format!("rl_fp16_to_int({}, {t}, {unsigned}, {})", arg(0), rmode(r))
            }
            FpOp::FromSInt | FpOp::FromUInt => {
                format!("rl_fp16_from_int((uint64_t)({}), {f}, {unsigned})", arg(0))
            }
            FpOp::Convert => match (f, t) {
                (16, 32) => format!("rl_fp16_to_f32({})", arg(0)),
                (16, 64) => format!("rl_fp16_to_f64({})", arg(0)),
                (32, 16) => format!("rl_fp16_from_f32({})", arg(0)),
                (64, 16) => format!("rl_fp16_from_f64({})", arg(0)),
                _ => arg(0),
            },
            FpOp::Neg | FpOp::Abs => return None,
        });
    }
    Some(match op {
        FpOp::Add | FpOp::Sub | FpOp::Mul | FpOp::Div => {
            format!("rl_f{}{t}({}, {}, 0u, 0)", fp_name(op), arg(0), arg(1))
        }
        FpOp::Sqrt => format!("rl_fp{t}_sqrt({}, 0u, 0)", arg(0)),
        FpOp::MulAdd => format!("rl_fp{t}_muladd({}, {}, {}, 0u, 0)", arg(2), arg(0), arg(1)),
        FpOp::RoundInt(r) => format!("rl_fp{t}_round_int({}, {}, 0, 0u, 0)", arg(0), rmode(r)),
        FpOp::ToSInt(r) | FpOp::ToUInt(r) => format!(
            "rl_fp_to_fixed({}, {f}, {t}, 0, {unsigned}, {}, 0u, 0)",
            arg(0),
            rmode(r)
        ),
        FpOp::FromSInt | FpOp::FromUInt => format!(
            "rl_fixed_to_fp({}, {f}, {t}, 0, {unsigned}, RL_RM_FPCR, 0u, 0)",
            arg(0)
        ),
        FpOp::Convert => format!("rl_fp_convert({}, {f}, {t}, RL_RM_FPCR, 0u, 0)", arg(0)),
        FpOp::Neg | FpOp::Abs => return None,
    })
}

fn fp_name(op: FpOp) -> &'static str {
    match op {
        FpOp::Add => "add",
        FpOp::Sub => "sub",
        FpOp::Mul => "mul",
        _ => "div",
    }
}

/// The test intrinsics and the guard's slow path, for the emitted code.
const CHECK_H: &str = r#"#ifndef CHECK_H
#define CHECK_H
#include <relift/arm64/abi.h>
int t_slow(rl_ctx *c, uint8_t *mem);
void t_effect(void);
static inline rl_u128 t_mix(rl_u128 h, rl_u128 a)
{
    return (h ^ a) * (((rl_u128)UINT64_C(0x0000010000000000) << 64) | UINT64_C(0x13b));
}
static inline rl_u128 t_seed(void)
{
    return ((rl_u128)UINT64_C(0x123456789abcdef0) << 64) | UINT64_C(0x1122334455667788);
}
static inline rl_u128 t_hash1(rl_u128 a) { return t_mix(t_seed(), a); }
static inline rl_u128 t_hash2(rl_u128 a, rl_u128 b) { return t_mix(t_mix(t_seed(), a), b); }
#endif
"#;

/// The harness: reads one record per run (case, memory seed, 16 registers
/// as two words each, monitor address and size), runs the case and writes
/// the return code, what happened, the exit target, the registers, the
/// monitor and the changed bytes of guest memory. `LOAD` and `SAVE` come
/// from [`homes`].
const HARNESS: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <relift/arm64/abi.h>
#include "check.h"

extern const rl_fn cases[];
extern const unsigned case_count;

uint32_t rl_excl_gen[RL_EXCL_GENS];
uint32_t rl_excl_open[RL_EXCL_GENS];
uint32_t rl_coldcall_xsave_bytes;

static uint8_t buf[WINDOW] __attribute__((aligned(64)));
static uint8_t init[WINDOW];
static uint64_t miss;
static int missed;
static int slowed;
static uint64_t events;
static sigjmp_buf jb;

static void on_fault(int sig) { (void)sig; siglongjmp(jb, 1); }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; if (!missed) { missed = 1; miss = c->pc; } return RL_OK; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
int rl_svc(rl_ctx *c, uint8_t *mem, uint32_t imm) { (void)c; (void)mem; (void)imm; events |= 1; return RL_PENDING; }
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn) { (void)c; (void)mem; (void)pc; (void)insn; events |= 2; return RL_PENDING; }
int rl_fp_slow(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn) { (void)c; (void)mem; (void)pc; (void)insn; events |= 2; return RL_PENDING; }
void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }
int rl_arm64_fp_flags(void) { return 0; }
int rl_arm64_fp_flags_on;
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }
int t_slow(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; slowed = 1; return RL_PENDING; }
void t_effect(void) { }

static void fill(uint64_t seed)
{
    uint64_t x = seed | 1;
    for (size_t i = 0; i < WINDOW; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        buf[i] = (uint8_t)((x * UINT64_C(0x2545f4914f6cdd1d)) >> 56);
    }
}

static uint64_t at(uint64_t a, unsigned n)
{
    uint64_t v = 0;
    if (a < WINDOW && n <= WINDOW - a)
        for (unsigned i = 0; i < n; ++i) v |= (uint64_t)buf[a + i] << (8 * i);
    return v;
}

static void load(rl_ctx *c, const uint64_t *r) { LOAD }
static void save(const rl_ctx *c, uint64_t *r) { SAVE }

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    FILE *in = fopen(argv[1], "rb");
    FILE *out = fopen(argv[2], "wb");
    if (!in || !out)
        return 2;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_fault;
    sa.sa_flags = SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    static rl_ctx ctx;
    uint64_t rec[4 + 2 * REGS];
    while (fread(rec, sizeof rec, 1, in) == 1) {
        if (rec[0] >= case_count)
            return 3;
        fill(rec[1]);
        memcpy(init, buf, WINDOW);
        memset(&ctx, 0, sizeof ctx);
        load(&ctx, rec + 2);
        uint64_t ma = rec[2 + 2 * REGS], ms = rec[3 + 2 * REGS];
        if (ms) {
            ctx.excl.addr = ma;
            ctx.excl.size = (uint32_t)ms;
            ctx.excl.lo = at(ma, ms < 8 ? (unsigned)ms : 8);
            ctx.excl.hi = ms == 16 ? at(ma + 8, 8) : 0;
        }
        memset(rl_excl_gen, 0, sizeof rl_excl_gen);
        memset(rl_excl_open, 0, sizeof rl_excl_open);
        if (ctx.excl.size)
            rl_excl_register(&ctx.excl, ctx.excl.addr);
        missed = 0;
        miss = 0;
        slowed = 0;
        events = 0;
        uint64_t res[6 + 2 * REGS];
        memset(res, 0, sizeof res);
        if (sigsetjmp(jb, 1) == 0) {
            res[0] = (uint64_t)cases[rec[0]](&ctx, buf);
        } else {
            res[0] = UINT64_MAX;
            events |= 4;
        }
        res[1] = (uint64_t)missed | (uint64_t)slowed << 1 | events << 2;
        res[2] = miss;
        save(&ctx, res + 3);
        res[3 + 2 * REGS] = ctx.excl.size ? ctx.excl.addr : 0;
        res[4 + 2 * REGS] = ctx.excl.size;
        uint64_t n = 0;
        for (size_t i = 0; i < WINDOW; i++)
            n += buf[i] != init[i];
        res[5 + 2 * REGS] = n;
        fwrite(res, sizeof res, 1, out);
        for (size_t i = 0; i < WINDOW; i++) {
            if (buf[i] != init[i]) {
                uint64_t d = (uint64_t)i << 8 | buf[i];
                fwrite(&d, sizeof d, 1, out);
            }
        }
    }
    fclose(out);
    return 0;
}
"#;

/// The `LOAD` and `SAVE` bodies of the harness: each register to and from
/// its home, two record words each (low, high).
fn homes() -> (String, String) {
    let regs = file();
    let (mut load, mut save) = (String::new(), String::new());
    for (i, d) in regs.decls().iter().enumerate() {
        let (lo, hi) = (2 * i, 2 * i + 1);
        match Check.home(Reg(i as u16)) {
            Home::Field(lv) => {
                if d.width.bits() > 64 {
                    let _ = write!(load, "{lv} = ((rl_u128)r[{hi}] << 64) | r[{lo}]; ");
                    let _ = write!(
                        save,
                        "r[{lo}] = (uint64_t){lv}; r[{hi}] = (uint64_t)({lv} >> 64); "
                    );
                } else {
                    let _ = write!(load, "{lv} = r[{lo}]; ");
                    let _ = write!(save, "r[{lo}] = {lv}; r[{hi}] = 0; ");
                }
            }
            Home::Flag { word, bit } => {
                let _ = write!(load, "{word} |= (uint32_t)(r[{lo}] & 1) << {bit}; ");
                let _ = write!(save, "r[{lo}] = ({word} >> {bit}) & 1; r[{hi}] = 0; ");
            }
        }
    }
    (load, save)
}

/// The clang flags of lifted code (`relift/src/build.rs`), at `opt`.
fn flags(root: &Path, dir: &Path, opt: &str) -> Vec<String> {
    let rt = root.join("runtime");
    let inc = |p: PathBuf| format!("-I{}", p.display());
    [
        "-std=c11",
        opt,
        "-ffp-contract=off",
        "-fno-omit-frame-pointer",
        "-D_GNU_SOURCE",
    ]
    .iter()
    .map(|s| s.to_string())
    .chain(cfg!(target_arch = "x86_64").then(|| "-mcx16".to_string()))
    .chain([
        format!("-DWINDOW={WINDOW}"),
        format!("-DREGS={}", file().len()),
        inc(rt.join("core/include")),
        inc(rt.join("cpus/arm64/include")),
        inc(rt.join("cpus/arm64")),
        inc(rt.join("core")),
        inc(dir.to_path_buf()),
    ])
    .collect()
}

/// Use one compiler at a time, including when tests run concurrently.
static JOBS: Mutex<()> = Mutex::new(());

fn clang(cc: &Path, args: &[String]) {
    let out = relift_proc::command(cc)
        .args(args)
        .output()
        .expect("clang runs");
    assert!(
        out.status.success(),
        "clang {}:\n{}",
        args.join(" "),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// Compiles the native harness and emitted source files, one at a time.
fn compile_all(cc: &Path, flags: &[String], jobs: &[(PathBuf, PathBuf)]) {
    let _held = JOBS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    for (src, obj) in jobs {
        let mut a = flags.to_vec();
        a.extend([
            "-c".into(),
            src.display().to_string(),
            "-o".into(),
            obj.display().to_string(),
        ]);
        clang(cc, &a);
    }
}

fn write(path: &Path, text: &[u8]) {
    relift_cache::write_if_changed(path, text).expect("the scratch file is writable");
}

fn find_clang() -> Option<PathBuf> {
    let path = std::env::var_os("PATH")?;
    let file = format!("clang{}", std::env::consts::EXE_SUFFIX);
    std::env::split_paths(&path)
        .map(|d| d.join(&file))
        .find(|p| p.is_file())
}

/// The C emitter at the lifted-code flags, with the harness and runtime
/// objects built once in `dir`.
pub(super) struct Clang {
    cc: PathBuf,
    flags: Vec<String>,
    dir: PathBuf,
    base: Vec<PathBuf>,
    opts: Options,
    batches: usize,
}

impl Clang {
    /// `None` when clang is not on `PATH`.
    pub(super) fn new(name: &str, opt: &str, opts: Options) -> Option<Clang> {
        let Some(cc) = find_clang() else {
            eprintln!("skipped: no clang on PATH");
            return None;
        };
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR"))
            .join("emit-check")
            .join(format!("{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
        let flags = flags(&root, &dir, opt);
        let (load, save) = homes();
        write(&dir.join("check.h"), CHECK_H.as_bytes());
        let harness = HARNESS.replace("LOAD", &load).replace("SAVE", &save);
        write(&dir.join("harness.c"), harness.as_bytes());
        let rt = root.join("runtime");
        let mut jobs = vec![(dir.join("harness.c"), dir.join("harness.o"))];
        for c in include_str!("../../../../runtime/standalone-sources.txt")
            .lines()
            .filter_map(|line| line.strip_prefix("emit "))
        {
            jobs.push((rt.join(c), dir.join(format!("{}.o", c.replace('/', "_")))));
        }
        compile_all(&cc, &flags, &jobs);
        Some(Clang {
            cc,
            flags,
            dir,
            base: jobs.into_iter().map(|(_, o)| o).collect(),
            opts,
            batches: 0,
        })
    }

    /// Emits `blocks`, builds the harness around them and runs it on
    /// `input`, giving its output words.
    fn build_and_run(&mut self, blocks: &[Block], input: &[u64]) -> Vec<u64> {
        let fns: Vec<Function<'_>> = blocks
            .iter()
            .enumerate()
            .map(|(i, b)| Function {
                entry: b.pc,
                name: format!("f{i}"),
                guest_name: None,
                span: 4,
                insts: BTreeMap::from([(b.pc, Insn::Lifted { block: b, raw: 0 })]),
                tables: BTreeMap::new(),
                pads: Default::default(),
                guesses: Default::default(),
                entries: Default::default(),
            })
            .collect();
        let out = emit(&Check, &fns, &[], &self.opts);
        assert_eq!(out.undefined, 0, "the emitter refused an operation");
        self.batches += 1;
        let dir = self.dir.join(format!("b{}", self.batches % 2));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
        let mut table = String::from("#include <relift/arm64/abi.h>\n");
        for f in &fns {
            let _ = writeln!(table, "RL_LIFTED({});", f.name);
        }
        table.push_str("const rl_fn cases[] = {\n");
        for f in &fns {
            let _ = writeln!(table, "    {},", f.name);
        }
        let _ = writeln!(table, "}};\nconst unsigned case_count = {}u;", fns.len());
        write(&dir.join("cases.c"), table.as_bytes());
        let mut jobs = vec![(dir.join("cases.c"), dir.join("cases.o"))];
        for f in &out.files {
            write(&dir.join(&f.name), f.text.as_bytes());
            if f.name.starts_with("shard") {
                jobs.push((dir.join(&f.name), dir.join(format!("{}.o", f.name))));
            }
        }
        compile_all(&self.cc, &self.flags, &jobs);
        let exe = dir.join("harness");
        let mut a: Vec<String> = jobs
            .iter()
            .map(|(_, o)| o)
            .chain(&self.base)
            .map(|o| o.display().to_string())
            .collect();
        a.extend(["-lm".into(), "-o".into(), exe.display().to_string()]);
        clang(&self.cc, &a);
        let bytes: Vec<u8> = input.iter().flat_map(|w| w.to_ne_bytes()).collect();
        write(&dir.join("in.bin"), &bytes);
        let run = relift_proc::command(&exe)
            .arg(dir.join("in.bin"))
            .arg(dir.join("out.bin"))
            .output()
            .expect("the harness runs");
        assert!(
            run.status.success(),
            "harness {}: {}",
            run.status,
            String::from_utf8_lossy(&run.stderr)
        );
        std::fs::read(dir.join("out.bin"))
            .expect("the harness wrote its output")
            .as_chunks::<8>()
            .0
            .iter()
            .map(|c| u64::from_ne_bytes(*c))
            .collect()
    }
}

impl Drop for Clang {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

impl Printer for Clang {
    fn profile(&self) -> Profile {
        Profile::COMMON
    }

    fn run(&mut self, blocks: &[Block], runs: &[(usize, &Input)]) -> Vec<Snap> {
        let regs = file();
        let mut input = Vec::new();
        for (k, i) in runs {
            input.extend([*k as u64, i.seed]);
            for v in &i.regs {
                input.extend([*v as u64, (*v >> 64) as u64]);
            }
            let m = i.monitor.map_or((0, 0), |m| (m.addr, u64::from(m.size)));
            input.extend([m.0, m.1]);
        }
        let words = self.build_and_run(blocks, &input);
        let mut at = 0;
        let mut snaps = Vec::new();
        for (_, i) in runs {
            let rec = &words[at..at + 6 + 2 * regs.len()];
            let (rc, what, miss) = (rec[0], rec[1], rec[2]);
            let ctx = &rec[3..];
            let changed = rec[5 + 2 * regs.len()] as usize;
            at += rec.len();
            let mut mem = fill(i.seed);
            for d in &words[at..at + changed] {
                mem[(d >> 8) as usize] = *d as u8;
            }
            at += changed;
            let (missed, slow, events) = (what & 1 != 0, what & 2 != 0, what >> 2);
            let sane = events == 0 && rc == u64::from(slow) && (slow || missed);
            let monitor = (ctx[2 * regs.len() + 1] != 0).then(|| Monitor {
                addr: ctx[2 * regs.len()],
                size: ctx[2 * regs.len() + 1] as u32,
            });
            snaps.push(Snap {
                slow,
                pc: match (sane, slow) {
                    (false, _) => u64::MAX - events,
                    (true, true) => 0,
                    (true, false) => miss,
                },
                regs: (0..regs.len())
                    .map(|k| (u128::from(ctx[2 * k + 1]) << 64) | u128::from(ctx[2 * k]))
                    .collect(),
                mem: Bytes(mem),
                monitor,
            });
        }
        assert_eq!(at, words.len(), "the harness wrote one record per run");
        snaps
    }
}

/// The emitter's lifted-code options, with registers in locals.
pub(super) fn lifted() -> Options {
    Options {
        shard_bytes: 64 << 10,
        ..Options::default()
    }
}
