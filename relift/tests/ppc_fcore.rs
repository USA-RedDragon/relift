//! The C FP core of the PowerPC runtime (`runtime/cpus/ppc/fpcore.c`) is
//! relift-cpu-ppc's `fpcore.rs` bit for bit: every operation of the core
//! runs on edge operands (zeros, subnormals, the extremes of single and
//! double, infinities, NaNs, ties) and on pseudo-random ones, under every
//! control the lifter passes (rounding modes, single precision, OE, UE, NI,
//! the Xenon tables), in both, and the 69-bit results must be equal. Skipped
//! with a note when clang is not on `PATH`.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_cpu_ppc::fpcore::eval;

const HARNESS: &str = r#"
#include <stdio.h>
#include <relift/ppc/abi.h>
uint32_t rl_ppc_excl_gen[RL_PPC_EXCL_GENS];
int main(void)
{
    unsigned op, ctl;
    unsigned long long a, b, c;
    while (scanf("%u %llx %llx %llx %u", &op, &a, &b, &c, &ctl) == 5) {
        rl_u128 r = rl_ppc_fcore(op, a, b, c, ctl);
        printf("%016llx%016llx\n", (unsigned long long)(r >> 64), (unsigned long long)r);
    }
    return 0;
}
"#;

/// Edge doubles, and doubles of edge singles.
const EDGE: &[u64] = &[
    0x0000_0000_0000_0000,
    0x8000_0000_0000_0000,
    0x0000_0000_0000_0001,
    0x800F_FFFF_FFFF_FFFF,
    0x0010_0000_0000_0000,
    0x3FF0_0000_0000_0000,
    0xBFF0_0000_0000_0000,
    0x3FF0_0000_0000_0001,
    0x3FEF_FFFF_FFFF_FFFF,
    0x4000_0000_0000_0000,
    0x3FE0_0000_0000_0000,
    0x4008_0000_0000_0000,
    0x7FEF_FFFF_FFFF_FFFF,
    0xFFEF_FFFF_FFFF_FFFF,
    0x7FF0_0000_0000_0000,
    0xFFF0_0000_0000_0000,
    0x7FF8_0000_0000_0001,
    0x7FF4_0000_0000_0000,
    0x3CB0_0000_0000_0000,
    0x41DF_FFFF_FFC0_0000,
    0xC1E0_0000_0000_0001,
    0x43E0_0000_0000_0000,
    0x3FB9_9999_9999_999A,
    0x47EF_FFFF_E000_0000,
    0x47EF_FFFF_F000_0000,
    0x36A0_0000_0000_0000,
    0x3690_0000_0000_0000,
    0x380F_FFFF_E000_0000,
    0x3810_0000_0000_0000,
    0x3800_0000_1000_0000,
    0x7FEF_FFFF_E000_0000,
    0x0000_0000_1000_0000,
];

/// Single words for the vector estimates and the half conversions.
const EDGE32: &[u32] = &[
    0x0000_0000,
    0x8000_0000,
    0x0000_0001,
    0x007F_FFFF,
    0x0080_0000,
    0x3F80_0000,
    0xBF80_0000,
    0x4000_0000,
    0x3F00_0000,
    0x7F7F_FFFF,
    0x7F80_0000,
    0xFF80_0000,
    0x7FC0_0001,
    0x7FA0_0000,
    0x4B00_0001,
    0xC2C8_0000,
    0x4300_0000,
    0x4310_0000,
    0xC310_0000,
    0x3380_0000,
    0x4780_0000,
    0x477F_E000,
    0x387F_C000,
    0x3880_0000,
];

/// The controls: rounding modes, single, OE, UE, NI and Xenon's tables.
const CTLS: &[u8] = &[0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 32, 36, 64, 68, 100];

/// A xorshift generator, fixed seed.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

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

#[test]
fn the_c_fp_core_matches_the_rust_one_bit_for_bit() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let mut cases: Vec<(u8, u64, u64, u64, u8)> = Vec::new();
    for op in 0..13u8 {
        for &a in EDGE {
            for &b in EDGE {
                for &ctl in CTLS {
                    cases.push((op, a, b, a ^ b ^ 0x0010_0000_0000_0000, ctl));
                }
            }
        }
    }
    // Round widened singles at even and odd ties, including carry and
    // the boundaries where the single exponent needs special handling.
    for e in [896u64, 897, 1023, 1149, 1150] {
        for high in [0, 1, 0x7f_ffff] {
            for tail in [0, (1 << 28) - 1, 1 << 28, (1 << 28) + 1] {
                for sign in [0, 1 << 63] {
                    let b = sign | (e << 52) | (high << 29) | tail;
                    for &ctl in CTLS {
                        cases.push((7, 0, b, 0, ctl));
                    }
                }
            }
        }
    }
    // Force cancellation in SUB and MSUB with both signs of B, including
    // signed zero. Exercise the corresponding addition paths unchanged.
    for &b in EDGE {
        for &ctl in CTLS {
            for op in [0, 1, 5, 6] {
                cases.push((op, b, b, 1.0f64.to_bits(), ctl));
                cases.push((op, b, b ^ (1 << 63), 1.0f64.to_bits(), ctl));
            }
        }
    }
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    for _ in 0..200_000 {
        let op = (rng.next() % 13) as u8;
        let pick = |r: &mut Rng| {
            let x = r.next();
            match x % 4 {
                0 => EDGE[(x >> 8) as usize % EDGE.len()] ^ (x >> 40),
                1 => x & 0x8FFF_FFFF_FFFF_FFFF | 0x3000_0000_0000_0000,
                _ => x,
            }
        };
        let (a, b, c) = (pick(&mut rng), pick(&mut rng), pick(&mut rng));
        let ctl = CTLS[(rng.next() % CTLS.len() as u64) as usize];
        cases.push((op, a, b, c, ctl));
    }
    for &x in EDGE32 {
        for kind in 0..4u64 {
            for ctl in [0u8, 32] {
                cases.push((13, kind, u64::from(x), 0, ctl));
            }
        }
        cases.push((15, 0, u64::from(x), 0, 0));
        cases.push((15, 1, u64::from(x >> 16), 0, 0));
        cases.push((15, 1, u64::from(x & 0xFFFF), 0, 0));
        for rn in 0..4 {
            cases.push((14, 0, f64::from(f32::from_bits(x)).to_bits(), 0, rn));
        }
    }
    for _ in 0..50_000 {
        let x = rng.next();
        cases.push((13, x % 4, x >> 32, 0, if x & 16 != 0 { 32 } else { 0 }));
        cases.push((
            15,
            x & 1,
            (x >> 32) & if x & 1 == 1 { 0xFFFF } else { 0xFFFF_FFFF },
            0,
            0,
        ));
        cases.push((14, 0, rng.next(), 0, (x % 4) as u8));
    }

    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    let rt = root.join("runtime");
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ppc-fcore");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch dir");
    let main = dir.join("main.c");
    relift_cache::write_if_changed(&main, HARNESS.as_bytes()).expect("write harness");
    let exe = dir.join("fcore");
    clang(
        &cc,
        &[
            "-std=c11".into(),
            "-O2".into(),
            "-ffp-contract=off".into(),
            format!("-I{}", rt.join("core/include").display()),
            format!("-I{}", rt.join("cpus/ppc/include").display()),
            main.display().to_string(),
            rt.join("cpus/ppc/fpcore.c").display().to_string(),
            "-lm".into(),
            "-o".into(),
            exe.display().to_string(),
        ],
    );
    let mut input = String::new();
    for &(op, a, b, c, ctl) in &cases {
        let _ = writeln!(input, "{op} {a:x} {b:x} {c:x} {ctl}");
    }
    let in_path = dir.join("in.txt");
    relift_cache::write_if_changed(&in_path, input.as_bytes()).expect("write input");
    let run = relift_proc::command("sh")
        .arg("-c")
        .arg(format!("{} < {}", exe.display(), in_path.display()))
        .output()
        .expect("the harness runs");
    assert!(run.status.success(), "harness {}", run.status);
    let got = String::from_utf8(run.stdout).expect("text");
    let lines: Vec<&str> = got.lines().collect();
    assert_eq!(lines.len(), cases.len(), "one answer per case");
    let mut bad = Vec::new();
    for (&(op, a, b, c, ctl), l) in cases.iter().zip(&lines) {
        let want = eval(op, a, b, c, ctl);
        let have = u128::from_str_radix(l, 16).expect("hex");
        if want != have {
            bad.push(format!(
                "op {op} a {a:#x} b {b:#x} c {c:#x} ctl {ctl}: c {have:#x} rust {want:#x}"
            ));
        }
    }
    eprintln!("{} cases, {} differ", cases.len(), bad.len());
    assert!(
        bad.is_empty(),
        "{}",
        bad.iter().take(20).cloned().collect::<Vec<_>>().join("\n")
    );
}
