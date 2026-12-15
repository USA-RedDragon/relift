//! The patch tables of the runtime's native-execution KATs
//! (`runtime/guests/switch/tests/native_kat.h`), built by relift-cpu-arm64
//! from the guest programs below. The check lives here, not in that crate,
//! because writing the header goes through relift-cache, which a CPU crate
//! may not reach.

use relift_cpu_arm64::native::{Entry, Host, build_hooked};
use relift_native::Coverage;

/// A64 `nop`.
const NOP: u32 = 0xD503_201F;

/// The guest program of the runtime's native-execution KAT (`runtime/guests/switch/tests/test_native.c`),
/// assembled with GNU as 2.45 from the source in that test: x18 across a system call, TPIDRRO and TPIDR,
/// CNTFRQ, CNTPCT around a spin ("INFO still" when no tick passed, else "INFO moved"), CTR, a native FPCR write, then "PASS native" or "FAIL native" and ExitProcess.
/// Its rodata page holds the three strings, its data page the measured tick count.
const KAT_TEXT: [u32; 57] = [
    0x14000002, 0x00000000, 0xD28B4B52, 0xF2A24692, 0x10007F80, 0xD2800161, 0xD40004E1, 0xD28B4B49,
    0xF2A24689, 0xEB09025F, 0x54000541, 0xD53BD062, 0xB4000502, 0xD297DDE3, 0xD51BD043, 0xD53BD044,
    0xEB03009F, 0x54000461, 0xD53BE005, 0xD29F0006, 0xF2A02486, 0xEB0600BF, 0x540003C1, 0xD53BE027,
    0xD2A0020C, 0xF100058C, 0x54FFFFE1, 0xD53BE028, 0xCB07010D, 0x1000FC60, 0xF900000D, 0x10007DA0,
    0xB400004D, 0x10007DE0, 0xD2800141, 0xD40004E1, 0xD53B002A, 0xD298008B, 0xF2B0888B, 0xEB0B015F,
    0x54000181, 0xD53B440E, 0xB26801CF, 0xD51B440F, 0xD53B4410, 0xEB0F021F, 0x540000C1, 0xD51B440E,
    0x10007A80, 0xD2800161, 0xD40004E1, 0x14000004, 0x10007A80, 0xD2800161, 0xD40004E1, 0xD40000E1,
    0x17FFFFFF,
];

/// The guest program of the runtime's native preemption KAT: the main thread (priority 44) starts a worker of
/// priority 40 on its own core, which sleeps 10 ms; the main thread spins on a flag with no system call, so
/// only a preemption lets the woken worker set it; then it checks its x18 survived; "PASS spin" or "FAIL spin", then ExitProcess. Rodata holds the strings, data the flag, the bss
/// (0x4000 bytes) the worker's stack.
const SPIN_TEXT: [u32; 37] = [
    0x14000002, 0x00000000, 0xD28EEEF2, 0x10000321, 0xD2800002, 0x10037F63, 0x52800504, 0x52800005,
    0xD4000101, 0x350001C0, 0x2A0103E0, 0xD4000121, 0x35000160, 0x1000FE69, 0xF940012A, 0xB4FFFFEA,
    0xD28EEEEB, 0xEB0B025F, 0x540000A1, 0x10007DA0, 0xD2800121, 0xD40004E1, 0x14000004, 0x10007DA0,
    0xD2800121, 0xD40004E1, 0xD40000E1, 0x17FFFFFF, 0xD292D000, 0xF2A01300, 0xD4000161, 0xD2822232,
    0x1000FC09, 0xD280002A, 0xF900012A, 0xD4000141, 0x17FFFFF8,
];

/// The stray-syscall KAT: `mov x8, #172; svc #0` (getpid) at 0x8 and 0xc, the `svc #0` left outside the
/// coverage as discovery could miss it; then "PASS stray!" and ExitProcess. A run must stop at that svc.
const STRAY_TEXT: [u32; 9] = [
    0x14000002, 0x00000000, 0xD2801588, 0xD4000001, 0x10007F80, 0xD2800161, 0xD40004E1, 0xD40000E1,
    0x17FFFFFF,
];

/// The write-fault x18 KAT: x18 = 0xf00dcafedeadbeef, a store to the data page (0x2000, host 0x1008002000), which the test arms as a
/// write-stamped page so the store faults first; it first waits for a flag at 0x3000 (bss) that the test sets once the page is armed, and after the store for a flag at 0x3008 that the test sets once it has seen the page's stamp, reads the stored word back, then x18 is compared with EXPECT (0xf00d... in WF_TEXT; 0xf00e... in
/// WF_BAD_TEXT, the negative control, which must report FAIL); "PASS wfault" or "FAIL wfault", then ExitProcess.
const WF_TEXT: [u32; 34] = [
    0x14000002, 0x00000000, 0xD297DDF2, 0xF2BBD5B2, 0xF2D95FD2, 0xF2FE01B2, 0xD2A10000, 0xF2C00200,
    0x91400800, 0xD2824681, 0x91400404, 0xF9400083, 0xB4FFFFE3, 0xF9000001, 0xF9400483, 0xB4FFFFE3,
    0xF9400002, 0xEB02003F, 0x54000161, 0xD297DDE9, 0xF2BBD5A9, 0xF2D95FC9, 0xF2FE01A9, 0xEB09025F,
    0x540000A1, 0x10007CE0, 0xD2800161, 0xD40004E1, 0x14000004, 0x10007CE0, 0xD2800161, 0xD40004E1,
    0xD40000E1, 0x17FFFFFF,
];
const WF_BAD_TEXT: [u32; 34] = [
    0x14000002, 0x00000000, 0xD297DDF2, 0xF2BBD5B2, 0xF2D95FD2, 0xF2FE01B2, 0xD2A10000, 0xF2C00200,
    0x91400800, 0xD2824681, 0x91400404, 0xF9400083, 0xB4FFFFE3, 0xF9000001, 0xF9400483, 0xB4FFFFE3,
    0xF9400002, 0xEB02003F, 0x54000161, 0xD297DDE9, 0xF2BBD5A9, 0xF2D95FC9, 0xF2FE01C9, 0xEB09025F,
    0x540000A1, 0x10007CE0, 0xD2800161, 0xD40004E1, 0x14000004, 0x10007CE0, 0xD2800161, 0xD40004E1,
    0xD40000E1, 0x17FFFFFF,
];

/// The entry-patch KAT guest (`test_native.c`): x0=5, x1=6, x20=x22=0, then `bl F`. F (0x80) is
/// `add x20,x20,#1` (the word the patch displaces), `add x22,x22,#2` (F+4), `ret`. The word after the `bl`
/// is only reached if x30 came back intact; there x0, x20 and x22 are compared with `want` and the program
/// prints "PASS hook" or "FAIL hook", then ExitProcess. An entry hook wants (5, 1, 2) (displaced word and
/// F+4 once each, x0 as the hook left it); a replacement wants (11, 0, 0) (F never runs, x0 = the hook's result).
fn hook_text(want: [u32; 3]) -> Vec<u32> {
    let cmp = |r: u32, v: u32| 0xF100_001F | v << 10 | r << 5;
    let adr = |from: u32, to: u32| {
        let d = to - from;
        0x1000_0000 | (d & 3) << 29 | (d >> 2) << 5
    };
    let mut t = vec![
        0x14000002,
        0,
        0xD28000A0,
        0xD28000C1,
        0xD2800014,
        0xD2800016,
        0x94000000 | 26,
        cmp(0, want[0]),
        0x54000121,
        cmp(20, want[1]),
        0x540000E1,
        cmp(22, want[2]),
        0x540000A1,
        adr(52, 0x1000),
        0xD2800121,
        0xD40004E1,
        0x14000004,
        adr(68, 0x1010),
        0xD2800121,
        0xD40004E1,
        0xD40000E1,
        0x17FFFFFF,
    ];
    t.resize(32, NOP);
    t.extend([0x91000694, 0x91000AD6, 0xD65F03C0]);
    // 0xA0: the clobber KAT function. It sets x1..x17 to 0xBAD, v1..v7 and v16..v31 to all ones, x0 to 0x77 and
    // v0 to all ones, then returns: everything AAPCS64 lets a callee change. It leaves x19..x28 and v8..v15 alone.
    t.resize(40, NOP);
    for r in 1..=17u32 {
        t.push(0xD280_0000 | (0xBAD << 5) | r);
    }
    for v in (0..8u32).chain(16..32) {
        t.push(0x6F07_E7E0 | v);
    }
    t.extend([0xD280_0000 | (0x77 << 5), 0xD65F03C0]);
    // 0x180: the same, but also breaks a callee-saved register (x19 = 0), which the host check must see.
    t.resize(96, NOP);
    t.extend([0xD280_0013, 0xD280_0000 | (0x77 << 5), 0xD65F03C0]);
    t
}

const KAT_HEADER: &str = "../runtime/guests/switch/tests/native_kat.h";

fn kat_module(
    out: &mut String,
    name: &str,
    text: &[u32],
    strings: &[(usize, &str)],
    bss: u64,
    coverage: &Coverage,
    entries: &[Entry],
) {
    let mut image = vec![0u8; 0x3000];
    for (i, w) in text.iter().enumerate() {
        image[4 * i..4 * i + 4].copy_from_slice(&w.to_le_bytes());
    }
    for i in text.len()..0x400 {
        image[4 * i..4 * i + 4].copy_from_slice(&NOP.to_le_bytes());
    }
    for &(off, s) in strings {
        image[off..off + s.len()].copy_from_slice(s.as_bytes());
    }
    let m = build_hooked(
        &image,
        0..0x1000,
        0x3000 + bss,
        coverage,
        Host::Linux,
        entries,
    )
    .unwrap();
    out.push_str(&format!(
        "static const uint8_t {name}_image[] __attribute__((aligned(16))) = {{\n"
    ));
    for (i, c) in image.chunks(32).enumerate() {
        let row: Vec<String> = c.iter().map(u8::to_string).collect();
        out.push_str(&row.join(", "));
        out.push_str(if (i + 1) * 32 < image.len() {
            ",\n"
        } else {
            "\n"
        });
    }
    out.push_str("};\n");
    let c = relift_native::emit_c(
        std::slice::from_ref(&m),
        &format!("{name}_native"),
        relift_native::CTypes {
            site: "rl_arm64_native_site",
            module: "rl_switch_native_module",
        },
    );
    out.push_str(
        &c.replace("native_text0", &format!("{name}_text"))
            .replace("native_island0", &format!("{name}_island"))
            .replace("native_sites0", &format!("{name}_sites")),
    );
}

fn kat_header() -> String {
    let mut out = String::from(
        "/* Generated by relift's native_kat test from relift-cpu-arm64's patch table (RELIFT_UPDATE_NATIVE_KAT=1 cargo test -p relift --test native_kat); do not edit. */\n",
    );
    kat_module(
        &mut out,
        "kat",
        &KAT_TEXT,
        &[
            (0x1000, "INFO native"),
            (0x1010, "PASS native"),
            (0x1020, "FAIL native"),
            (0x1030, "INFO still"),
            (0x1040, "INFO moved"),
        ],
        0,
        &Coverage::new(std::iter::once(0..0x1000)),
        &[],
    );
    kat_module(
        &mut out,
        "spin",
        &SPIN_TEXT,
        &[(0x1000, "PASS spin"), (0x1010, "FAIL spin")],
        0x4000,
        &Coverage::new(std::iter::once(0..0x1000)),
        &[],
    );
    kat_module(
        &mut out,
        "stray",
        &STRAY_TEXT,
        &[(0x1000, "PASS stray!")],
        0,
        &Coverage::new([0..0xc, 0x10..0x1000]),
        &[],
    );
    for (name, text) in [("wf", &WF_TEXT), ("wfbad", &WF_BAD_TEXT)] {
        kat_module(
            &mut out,
            name,
            text,
            &[(0x1000, "PASS wfault"), (0x1010, "FAIL wfault")],
            0x1000,
            &Coverage::new(std::iter::once(0..0x1000)),
            &[],
        );
    }
    for (name, replace) in [("hookr", true), ("hooke", false)] {
        kat_module(
            &mut out,
            name,
            &hook_text(if replace { [11, 0, 0] } else { [5, 1, 2] }),
            &[(0x1000, "PASS hook"), (0x1010, "FAIL hook")],
            0,
            &Coverage::new(std::iter::once(0..0x1000)),
            &[Entry {
                off: 0x80,
                index: 0,
                replace,
            }],
        );
    }
    out
}

#[test]
fn the_runtime_native_kat_table_is_current() {
    let want = kat_header();
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join(KAT_HEADER);
    if std::env::var_os("RELIFT_UPDATE_NATIVE_KAT").is_some() {
        relift_cache::write_if_changed(&path, want.as_bytes()).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert!(
        have == want,
        "{} is stale: run RELIFT_UPDATE_NATIVE_KAT=1 cargo test -p relift --test native_kat",
        path.display()
    );
}
