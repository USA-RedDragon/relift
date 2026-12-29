//! End to end for the Nintendo DS guest: a two-CPU cartridge built at test
//! time with clang and ld.lld (the ARM9 code for ARMv5TE, the ARM7 code for
//! ARMv4T, a linker script each; no SDK; the ARM7's in its own work RAM,
//! where SDK ARM7 code runs its loops: its polling loop in main RAM code
//! would keep the ARM9, which boot leaves second for main RAM, out of it)
//! goes through `relift import`,
//! `relift build` (unit discovery, lifting each unit, the C emitter, clang
//! and the runtime) and runs headless with both CPUs on the ordered
//! scheduler. The ARM9 starts timer 0, divides with the DIV unit, sends the
//! quotient over the IPC FIFO, waits for the ARM7's answer (three times the
//! word plus one, which the ARM7 gets from the BIOS's `Div`), writes it, the timer's progress and a done mark to main
//! RAM, waits for VBlank (the --frame-log line of the first frame shows the
//! words), stops the timer, tells the ARM7 over the FIFO and waits for an
//! interrupt in CP15 with IE clear (it stays halted); the ARM7 then turns the
//! console off through bit 6 of power management register 0 on the SPI bus,
//! which ends the run with status 0. The test checks the words, the power-off,
//! and that no code was missed or left unlifted. Skipped with a note when
//! clang, ld.lld or llvm-objcopy is not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

const FAR_COLD: bool = cfg!(all(target_os = "linux", target_arch = "x86_64"));

const ARM9_C: &str = r#"
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

static void backup(unsigned value, unsigned hold)
{
    R16(0x040001A0) = hold ? 0xA040 : 0xA000;
    R16(0x040001A2) = value;
    while (R16(0x040001A0) & 0x80)
        ;
}

static unsigned divide(unsigned n, unsigned d)
{
    R16(0x04000280) = 0;
    R32(0x04000290) = n;
    R32(0x04000294) = 0;
    R32(0x04000298) = d;
    while (R16(0x04000280) & 0x8000)
        ;
    return R32(0x040002A0);
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    R16(0x04000184) = 0xC008;
    R16(0x04000100) = 0;
    R16(0x04000102) = 0x0080;
    unsigned q = divide(1000, 7);
    R32(0x04000188) = q;
    while (R16(0x04000184) & 0x100)
        ;
    unsigned answer = R32(0x04100000);
    unsigned ticks = R16(0x04000100);
    R32(0x02100000) = answer;
    R32(0x02100004) = ticks != 0;
    R32(0x02100008) = 0xC0DE;
    backup(0x06, 0);
    backup(0x02, 1);
    backup(0x12, 1);
    backup(0x34, 1);
    backup(0xA5, 1);
    backup(0x5A, 0);
    while (R16(0x04000006) != 194)
        ;
    R16(0x04000102) = 0;
    R32(0x04000188) = 1;
    for (;;)
        __asm__ volatile("mcr p15, 0, %0, c7, c0, 4" ::"r"(0));
}
"#;

const ARM7_C: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    R16(0x04000184) = 0xC008;
    while (R16(0x04000184) & 0x100)
        ;
    unsigned v = R32(0x04100000);
    register unsigned n __asm__("r0") = v * 21 + 7;
    register unsigned d __asm__("r1") = 7;
    __asm__ volatile("swi 0x090000" : "+r"(n), "+r"(d)::"r3", "memory");
    R32(0x04000188) = n;
    while (R16(0x04000184) & 0x100)
        ;
    (void)R32(0x04100000);
    R16(0x040001C0) = 0x8800;
    R16(0x040001C2) = 0x00;
    while (R16(0x040001C0) & 0x80)
        ;
    R16(0x040001C0) = 0x8000;
    R16(0x040001C2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}
"#;

fn script(base: u32) -> String {
    format!(
        "ENTRY(_start)\nSECTIONS {{\n  . = {base:#x};\n  .text : {{ *(.text.start) *(.text*) }}\n  .rodata : {{ *(.rodata*) }}\n  .data : {{ *(.data*) }}\n  .bss : {{ *(.bss*) *(COMMON) }}\n  /DISCARD/ : {{ *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }}\n}}\n"
    )
}

fn run(cmd: &mut std::process::Command) {
    let out = cmd.output().expect("the tool runs");
    assert!(
        out.status.success(),
        "{cmd:?}\n{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// The flat binary of `src` built for `target` and `cpu` at `base`.
fn binary(dir: &Path, name: &str, src: &str, target: &str, cpu: &str, base: u32) -> Vec<u8> {
    let c = dir.join(format!("{name}.c"));
    let o = dir.join(format!("{name}.o"));
    let ld = dir.join(format!("{name}.ld"));
    let elf = dir.join(format!("{name}.elf"));
    let bin = dir.join(format!("{name}.bin"));
    relift_cache::write_if_changed(&c, src.as_bytes()).expect("the source is writable");
    relift_cache::write_if_changed(&ld, script(base).as_bytes()).expect("the script is writable");
    run(relift_proc::command("clang")
        .arg(format!("--target={target}"))
        .arg(format!("-mcpu={cpu}"))
        .args([
            "-marm",
            "-O2",
            "-ffreestanding",
            "-fno-builtin",
            "-nostdlib",
            "-fno-pic",
            "-fno-exceptions",
            "-fno-unwind-tables",
            "-fno-asynchronous-unwind-tables",
            "-c",
        ])
        .arg(&c)
        .arg("-o")
        .arg(&o));
    run(relift_proc::command("ld.lld")
        .arg("-T")
        .arg(&ld)
        .arg("-o")
        .arg(&elf)
        .arg(&o));
    run(relift_proc::command("llvm-objcopy")
        .args(["-O", "binary"])
        .arg(&elf)
        .arg(&bin));
    std::fs::read(&bin).expect("the binary")
}

fn put32(r: &mut [u8], at: usize, v: u32) {
    r[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

/// The cartridge image: a header, the ARM9 binary at `0x200` loaded to
/// `0x02000000`, the ARM7 binary loaded to `0x02380000`, no file system.
fn image(arm9: &[u8], arm7: &[u8]) -> Vec<u8> {
    image_at(arm9, arm7, 0x200)
}

/// [`image`] with the binaries starting at `start`.
fn image_at(arm9: &[u8], arm7: &[u8], start: usize) -> Vec<u8> {
    let mut r = vec![0u8; start];
    r[..12].copy_from_slice(b"RELIFTTEST\0\0");
    r[0x0C..0x10].copy_from_slice(b"TEST");
    r[0x10..0x12].copy_from_slice(b"00");
    let off9 = r.len();
    r.extend_from_slice(arm9);
    r.resize(r.len().next_multiple_of(0x200), 0);
    let off7 = r.len();
    r.extend_from_slice(arm7);
    r.resize(r.len().next_multiple_of(0x200), 0);
    for (at, off, ram, len) in [
        (0x20, off9, 0x0200_0000u32, arm9.len()),
        (0x30, off7, 0x0380_0000, arm7.len()),
    ] {
        put32(&mut r, at, u32::try_from(off).expect("small"));
        put32(&mut r, at + 4, ram);
        put32(&mut r, at + 8, ram);
        put32(&mut r, at + 12, u32::try_from(len).expect("small"));
    }
    let total = u32::try_from(r.len()).expect("small");
    put32(&mut r, 0x80, total);
    put32(&mut r, 0x84, 0x200);
    relift_nds_formats::synth::fix_crcs(&mut r);
    r
}

fn tools() -> bool {
    ["clang", "ld.lld", "llvm-objcopy"]
        .iter()
        .all(|t| relift_build::find_tool(t).is_some())
}

#[test]
fn wasi_runs_both_cpus_through_the_launcher() {
    if !tools() || relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("clang, ld.lld, llvm-objcopy or zig is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-wasi");
    let (project, cache) = fifo_project(&root);
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "-j",
            "2",
            "build",
            "--target",
            "wasm32-wasip1",
        ],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 2 units,") && stderr.contains("instructions, 0 not lifted"),
        "{stderr}"
    );
    let dir = root.join("cache/projects/sample/build/wasm32-wasip1");
    assert_eq!(
        std::fs::read(dir.join("c/rom.bin")).unwrap(),
        std::fs::read(root.join("fifo.nds")).unwrap()
    );
    for unit in ["unit0.bin", "unit1.bin"] {
        assert!(dir.join("c").join(unit).metadata().unwrap().len() > 0);
    }
    let mut objects = Vec::new();
    for item in std::fs::read_dir(dir.join("obj")).unwrap() {
        let object = std::fs::read(item.unwrap().path()).unwrap();
        assert!(object.starts_with(b"\0asm"));
        objects.extend(object);
    }
    for symbol in ["nds9_static_", "nds7_", "rl_nds_main", "rl_nds_rom"] {
        assert!(
            objects
                .windows(symbol.len())
                .any(|s| s == symbol.as_bytes()),
            "{symbol}"
        );
    }
    let wasm = project.join("program.wasm");
    assert!(wasm.is_file());
    let viewer = std::fs::read_to_string(project.join("index.html")).expect("standalone DS viewer");
    assert!(viewer.contains(r#"id="game-title""#));
    let Some(node) = relift_build::find_tool("node") else {
        relift_build::skip_test("node is not on PATH to run the linked DS module");
        return;
    };
    if !relift_proc::command(&node)
        .args(["-e", "process.exit(WebAssembly.Suspending ? 0 : 1)"])
        .status()
        .unwrap()
        .success()
    {
        relift_build::skip_test("node lacks WebAssembly JSPI");
        return;
    }
    // The launcher fixture checks the IPC and timer words, one stacked frame,
    // stereo samples and ARM7 power-off (not an early EOF on the input channel).
    let run = relift_proc::command(node)
        .arg("../runtime/host/wasm/tests/nds.mjs")
        .arg(wasm)
        .output()
        .expect("the launcher fixture runs");
    let stdout = String::from_utf8_lossy(&run.stdout);
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(run.status.success(), "{stdout}{stderr}");
    println!("{stdout}");
}

fn fifo_project(root: &Path) -> (PathBuf, String) {
    let src = root.join("src");
    std::fs::create_dir_all(&src).expect("the source dir is creatable");
    let arm9 = binary(
        &src,
        "arm9",
        ARM9_C,
        "armv5te-none-eabi",
        "arm946e-s",
        0x0200_0000,
    );
    let arm7 = binary(
        &src,
        "arm7",
        ARM7_C,
        "armv4t-none-eabi",
        "arm7tdmi",
        0x0380_0000,
    );
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let nds: PathBuf = root.join("fifo.nds");
    relift_cache::write_if_changed(&nds, &image(&arm9, &arm7)).expect("the image is writable");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &["--cache-dir", &cache, "import", &nds.display().to_string()],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("Nintendo DS"), "{stderr}");
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(text.contains("guest = \"nds\""), "{text}");
    let text = text.replace("peek = []", "peek = [0x02100000, 0x02100004, 0x02100008]");
    let text = format!("{text}\n[defaults]\nsave.type = \"eeprom8k\"\n");
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("relift.toml is writable");
    (project, cache)
}

#[test]
fn two_cpus_trade_words_over_the_fifo_lifted_end_to_end() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-fifo");
    let (project, cache) = fifo_project(&root);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 2 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let host = root.join("cache/projects/sample/build/host");
    if FAR_COLD {
        let bytes = std::fs::read(host.join("sample")).expect("linked program");
        let elf = relift_objfile::elf::parse(&bytes).expect("host ELF");
        let section = |name: &str| {
            elf.sections
                .iter()
                .find(|s| s.name == name)
                .unwrap_or_else(|| panic!("missing {name}"))
        };
        let cold = section("relift_cold");
        let bss = section(".bss");
        assert!(cold.exec && cold.size > 0 && cold.addr >= bss.addr + bss.size);
        assert!(section("relift_text").addr < bss.addr);
    }
    let run = |path: &str, chip: &str, size: usize| {
        let save = root.join(path);
        let out = relift_proc::command(host.join("sample"))
            .env("RELIFT_SAVE_TYPE", chip)
            .arg("--save")
            .arg(&save)
            .args([
                "--headless",
                "--stats",
                "--frame-log",
                "--max-ticks",
                "200000000",
            ])
            .output()
            .expect("the program runs");
        assert!(out.status.success(), "{out:?}");
        let backup = std::fs::read(save).expect("the cartridge wrote a backup");
        assert_eq!(backup.len(), size);
        (out, backup)
    };
    run("auto.sav", "auto", 131072);
    let (out, backup) = run("backup.sav", "", 8192);
    assert_eq!(&backup[0x1234..0x1236], &[0xA5, 0x5A]);
    let stdout = String::from_utf8_lossy(&out.stdout);
    let err = String::from_utf8_lossy(&out.stderr);
    let frame = stdout
        .lines()
        .find(|l| l.starts_with("F 1 tick="))
        .unwrap_or_default();
    assert!(
        frame.contains(" h=") && frame.ends_with(" 000001ab 00000001 0000c0de"),
        "{stdout}{err}"
    );
    assert!(
        stdout.contains("peek 0x02100000 = 0x000001ab"),
        "{stdout}{err}"
    );
    assert!(
        stdout.contains("peek 0x02100004 = 0x00000001"),
        "{stdout}{err}"
    );
    assert!(
        stdout.contains("peek 0x02100008 = 0x0000c0de"),
        "{stdout}{err}"
    );
    for cpu in ["arm9", "arm7"] {
        let line = err
            .lines()
            .find(|l| l.starts_with(&format!("relift-nds: {cpu} ")))
            .unwrap_or_default();
        assert!(
            line.contains("unfound 0")
                && line.contains(if cpu == "arm7" {
                    "swis 1 (0 unknown)"
                } else {
                    "swis 0"
                }),
            "{cpu}: {err}"
        );
    }
    assert!(err.contains("turned the console off"), "{err}");
    assert!(err.contains("misses 0"), "{err}");
}

const DSI_ARM9_C: &str = r#"
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))
static void (*const arm9i_entry)(void) = (void (*)(void))0x02400000;

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    unsigned mode = R16(0x04004000);
    R32(0x02100000) = mode == 1 ? 0x51 : 0x50;
    R32(0x02100004) = R32(0x02FFE000 + 0x12) & 0xFF;
    R32(0x02100008) = R32(0x02FFE000 + 0x1C0) != 0;
    if (mode == 1)
        arm9i_entry();
    while (R16(0x04000006) != 194)
        ;
    R16(0x04000184) = 0xC008;
    R32(0x04000188) = 1;
    for (;;)
        __asm__ volatile("mcr p15, 0, %0, c7, c0, 4" ::"r"(0));
}
"#;

const DSI_ARM9I_C: &str = r#"
__asm__(
    ".section .text.start,\"ax\"\n"
    ".arm\n"
    ".global _start\n"
    "_start:\n"
    "    push {r4, lr}\n"
    "    ldr r0, =0x0210000C\n"
    "    ldr r1, =0x9A1D\n"
    "    str r1, [r0]\n"
    "    pop {r4, pc}\n"
    "    .ltorg\n");
"#;

const DSI_ARM7_C: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))

#ifdef CODEC_PROBE
static unsigned spi(unsigned device, unsigned hold, unsigned value)
{
    R16(0x040001C0) = 0x8000 | (device << 8) | (hold ? 0x800 : 0);
    R8(0x040001C2) = value;
    while (R16(0x040001C0) & 0x80)
        ;
    return R8(0x040001C2);
}

static void codec_write(unsigned reg, unsigned value)
{
    spi(2, 1, reg << 1);
    spi(2, 0, value);
}

static unsigned codec_read(unsigned reg)
{
    spi(2, 1, (reg << 1) | 1);
    return spi(2, 0, 0);
}
#endif

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    R16(0x04000184) = 0xC008;
    while (R16(0x04000184) & 0x100)
        ;
    (void)*(volatile unsigned *)0x04100000;
    *(volatile unsigned *)0x02100010 = 0x100u | R8(0x04004C00);
#ifdef LEGACY_PORT_PROBE
    R16(0x04004700) = 8;
    *(volatile unsigned *)0x02100020 = R16(0x04004700);
#endif
#ifdef CODEC_PROBE
    spi(0, 1, 0x82);
    unsigned mic_amp = spi(0, 0, 0);
    spi(2, 1, 0);
    spi(2, 0, 0);
    spi(2, 1, 0x7F);
    unsigned reset = spi(2, 0, 0);
    spi(2, 1, 0x7E);
    spi(2, 0, 0x94);
    spi(2, 1, 0x7F);
    unsigned written = spi(2, 0, 0);
    *(volatile unsigned *)0x02100014 = (mic_amp << 16) | (reset << 8) | written;
    R16(0x04004700) = 0x8008;
    codec_write(0x3C, 25);
    codec_write(0x3F, 0xD4);
    codec_write(0x4B, 16);
    codec_write(0x47, 0x82);
    unsigned start = codec_read(0x47), done = start;
    for (unsigned i = 0; i < 256 && (done & 0x80); ++i)
        done = codec_read(0x47);
    *(volatile unsigned *)0x02100018 = (start << 8) | done;
#endif
    R16(0x040001C0) = 0x8800;
    R16(0x040001C2) = 0x00;
    while (R16(0x040001C0) & 0x80)
        ;
    R16(0x040001C0) = 0x8000;
    R16(0x040001C2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}
"#;

/// The DSi-enhanced or -exclusive (`unit`) image of the two-CPU cartridge:
/// the ARM9 code reads SCFG_A9ROM to learn the console and calls into the
/// ARM9i binary only in DSi mode.
fn dsi_image(arm9: &[u8], arm9i: &[u8], arm7: &[u8], unit: u8) -> Vec<u8> {
    let mut r = image_at(arm9, arm7, 0x1000);
    r[0x12] = unit;
    r[0x1C] = 1;
    let at9i = r.len();
    r.extend_from_slice(arm9i);
    r.resize(r.len().next_multiple_of(0x200), 0);
    put32(&mut r, 0x1C0, u32::try_from(at9i).expect("small"));
    put32(&mut r, 0x1C8, 0x0240_0000);
    put32(&mut r, 0x1CC, u32::try_from(arm9i.len()).expect("small"));
    put32(&mut r, 0x1B8, 0x0000_0007);
    for (i, v) in [
        0x8D89_8581u32,
        0x0C08_0400,
        0x1814_1008,
        0x8480_8C88,
        0x9490_9C98,
    ]
    .into_iter()
    .enumerate()
    {
        put32(&mut r, 0x180 + 4 * i, v);
    }
    let total = u32::try_from(r.len()).expect("small");
    put32(&mut r, 0x210, total);
    put32(&mut r, 0x80, total);
    relift_nds_formats::synth::fix_crcs(&mut r);
    r
}

fn dsi_project(root: &Path, unit: u8) -> (PathBuf, String) {
    dsi_project_sources(root, unit, DSI_ARM9_C, DSI_ARM7_C, &DSI_PEEKS, false)
}

fn dsi_project_sources(
    root: &Path,
    unit: u8,
    arm9_c: &str,
    arm7_c: &str,
    addresses: &[u32],
    probe_codec: bool,
) -> (PathBuf, String) {
    dsi_project_configure(root, unit, arm9_c, arm7_c, addresses, |image| {
        if probe_codec {
            image[0x1BF] |= 1;
            relift_nds_formats::synth::fix_crcs(image);
        }
    })
}

fn dsi_project_configure(
    root: &Path,
    unit: u8,
    arm9_c: &str,
    arm7_c: &str,
    addresses: &[u32],
    configure: impl FnOnce(&mut [u8]),
) -> (PathBuf, String) {
    let src = root.join("src");
    std::fs::create_dir_all(&src).expect("the source dir is creatable");
    let arm9 = binary(
        &src,
        "arm9",
        arm9_c,
        "armv5te-none-eabi",
        "arm946e-s",
        0x0200_0000,
    );
    let arm9i = binary(
        &src,
        "arm9i",
        DSI_ARM9I_C,
        "armv5te-none-eabi",
        "arm946e-s",
        0x0240_0000,
    );
    let arm7 = binary(
        &src,
        "arm7",
        arm7_c,
        "armv4t-none-eabi",
        "arm7tdmi",
        0x0380_0000,
    );
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let mut image = dsi_image(&arm9, &arm9i, &arm7, unit);
    configure(&mut image);
    let import = if unit == 3 {
        let name = 0x5445_5354u32;
        let kind = 0x0003_0004u32;
        put32(&mut image, 0x230, name);
        put32(&mut image, 0x234, kind);
        let content = root.join(format!("title/{kind:08x}/{name:08x}/content"));
        std::fs::create_dir_all(&content).expect("the content dir is creatable");
        let mut tmd = [0; 0x208];
        tmd[..4].copy_from_slice(&0x0001_0001u32.to_be_bytes());
        tmd[0x18C..0x190].copy_from_slice(&kind.to_be_bytes());
        tmd[0x190..0x194].copy_from_slice(&name.to_be_bytes());
        tmd[0x1DF] = 1;
        tmd[0x1E7] = 1;
        tmd[0x1EB] = 1;
        tmd[0x1EC..0x1F4].copy_from_slice(&(image.len() as u64).to_be_bytes());
        relift_cache::write_if_changed(&content.join("00000001.app"), &image)
            .expect("the content is writable");
        let tmd_path = content.join("title.tmd");
        relift_cache::write_if_changed(&tmd_path, &tmd).expect("the metadata is writable");
        tmd_path
    } else {
        let nds = root.join("dsi.nds");
        relift_cache::write_if_changed(&nds, &image).expect("the image is writable");
        nds
    };
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &import.display().to_string(),
        ],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("Nintendo DSi"), "{stderr}");
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).expect("relift.toml");
    let addresses = addresses
        .iter()
        .map(|a| format!("{a:#010x}"))
        .collect::<Vec<_>>();
    let text = text.replace("peek = []", &format!("peek = [{}]", addresses.join(", ")));
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("relift.toml is writable");
    (project, cache)
}

const DSI_PEEKS: [u32; 5] = [
    0x0210_0000,
    0x0210_0004,
    0x0210_0008,
    0x0210_000C,
    0x0210_0010,
];
const CAMERA_PEEKS: [u32; 4] = [0x0210_0080, 0x0210_0084, 0x0210_0088, 0x0210_008C];

fn peeks(stdout: &str) -> Vec<u32> {
    read_peeks(stdout, &DSI_PEEKS)
}

fn read_peeks(stdout: &str, addresses: &[u32]) -> Vec<u32> {
    addresses
        .iter()
        .map(|a| {
            let key = format!("peek {a:#010x} = 0x");
            let at = stdout
                .find(&key)
                .unwrap_or_else(|| panic!("{key}: {stdout}"));
            u32::from_str_radix(
                stdout[at + key.len()..].split_whitespace().next().unwrap(),
                16,
            )
            .unwrap()
        })
        .collect()
}

const BPTWL_ARM7_C: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

static unsigned transfer(unsigned op, unsigned data)
{
    R16(0x04004500) = (unsigned short)(((op | 0x80) << 8) | data);
    while (R8(0x04004501) & 0x80)
        ;
    return R16(0x04004500);
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    const unsigned write_address = transfer(2, 0x4a);
    const unsigned index = transfer(0, 0x02);
    const unsigned read_address = transfer(2, 0x4b);
    const unsigned value = transfer(0x21, 0);
    const unsigned absent0 = transfer(2, 0x94);
    transfer(1, 0);
    const unsigned absent1 = transfer(2, 0x95);
    transfer(1, 0);
    const unsigned absent2 = transfer(2, 0xa0);
    transfer(1, 0);
    R32(0x02100080) = 0x42505457;
    R32(0x02100084) = ((write_address >> 12) & 1) | ((index >> 11) & 2) | ((read_address >> 10) & 4);
    R32(0x02100088) = value & 255;
    R32(0x0210008c) = ((absent0 >> 12) & 1) | ((absent1 >> 11) & 2) | ((absent2 >> 10) & 4);
    R16(0x040001c0) = 0x8800;
    R16(0x040001c2) = 0;
    while (R16(0x040001c0) & 0x80)
        ;
    R16(0x040001c0) = 0x8000;
    R16(0x040001c2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}
"#;

#[test]
fn dsi_bptwl_wire_address_from_lifted_arm7() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi-bptwl-wire");
    let (project, cache) =
        dsi_project_sources(&root, 2, DSI_ARM9_C, BPTWL_ARM7_C, &CAMERA_PEEKS, false);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "2000000",
            "--console",
            "dsi",
        ])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{stderr}");
    assert!(stderr.contains("unfound 0"), "{stderr}");
    assert_eq!(
        read_peeks(&stdout, &CAMERA_PEEKS),
        [0x4250_5457, 7, 0x50, 0]
    );
}

const CAMERA_ARM9_C: &str = r#"
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    R32(0x04004008) |= 1u << 17;
    R16(0x04004200) = 0x22;
    R16(0x04004004) |= 0x104;
    R32(0x02100080) = 0xCAFE;
    for (;;)
        __asm__ volatile("mcr p15, 0, %0, c7, c0, 4" ::"r"(0));
}
"#;

const CAMERA_ARM7_C: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

__attribute__((noinline)) static unsigned transfer(unsigned op, unsigned data)
{
    R16(0x04004500) = (unsigned short)(((op | 0x80) << 8) | data);
    while (R8(0x04004501) & 0x80)
        ;
    return R8(0x04004500);
}

__attribute__((noinline)) static void address(unsigned dev, unsigned reg)
{
    transfer(2, dev);
    transfer(0, reg >> 8);
    transfer(0, reg & 255);
}

__attribute__((noinline)) static void write_sensor(unsigned dev, unsigned reg, unsigned data)
{
    address(dev, reg);
    transfer(0, data >> 8);
    transfer(1, data & 255);
}

__attribute__((noinline)) static unsigned read_sensor(unsigned dev, unsigned reg)
{
    address(dev, reg);
    transfer(2, dev | 1);
    unsigned high = transfer(0x30, 0);
    return (high << 8) | transfer(0x21, 0);
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    while (R32(0x02100080) != 0xCAFE)
        ;
    write_sensor(0x78, 0x0018, 0x0028);
    write_sensor(0x7A, 0x0018, 0x0028);
    write_sensor(0x78, 0x3210, 0xFFFF);
    R32(0x02100084) = read_sensor(0x78, 0x3210);
    R32(0x02100088) = read_sensor(0x7A, 0x3210);
    R32(0x0210008C) = read_sensor(0x7A, 0x3642);
    R16(0x040001C0) = 0x8800;
    R16(0x040001C2) = 0;
    while (R16(0x040001C0) & 0x80)
        ;
    R16(0x040001C0) = 0x8000;
    R16(0x040001C2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}
"#;

#[test]
fn dsi_camera_register_fields_from_lifted_arm7() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi-camera");
    let (project, cache) =
        dsi_project_sources(&root, 2, CAMERA_ARM9_C, CAMERA_ARM7_C, &CAMERA_PEEKS, false);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "2000000",
            "--console",
            "dsi",
        ])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{stderr}");
    assert!(stderr.contains("unfound 0"), "{stderr}");
    assert_eq!(
        read_peeks(&stdout, &CAMERA_PEEKS),
        [0xCAFE, 0x05B8, 0x01B0, 0x025C]
    );
}

const MIC_FIFO_PEEKS: [u32; 8] = [
    0x0210_0090,
    0x0210_0094,
    0x0210_0098,
    0x0210_009C,
    0x0210_00A0,
    0x0210_00A4,
    0x0210_00A8,
    0x0210_00AC,
];

const MIC_FIFO_ARM7_C: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))
#define MIC_CNT R16(0x04004600)
#define MIC_DATA R32(0x04004604)

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    R16(0x04000184) = 0xC008;
    while (R16(0x04000184) & 0x100)
        ;
    (void)R32(0x04100000);
    R32(0x02100090) = MIC_CNT & 0xF00;
    R16(0x04004700) = 0x8000;
    MIC_CNT = 0x8002;
    while (!(MIC_CNT & 0x200))
        ;
    R32(0x02100094) = MIC_CNT & 0xF00;
    while (!(MIC_CNT & 0x800))
        ;
    R32(0x02100098) = MIC_CNT & 0xF00;
    unsigned data = 0;
    for (unsigned i = 0; i < 16; ++i)
        data |= MIC_DATA;
    R32(0x0210009C) = MIC_CNT & 0xF00;
    MIC_CNT = 0;
    MIC_CNT = 0x1000;
    R32(0x021000A0) = MIC_CNT & 0xF00;
    R32(0x021000A4) = data;
    volatile unsigned *const dma = (volatile unsigned *)0x02100100;
    for (unsigned i = 0; i < 17; ++i)
        dma[i] = 0xDEADBEEF;
    R32(0x04004104) = 0x04004604;
    R32(0x04004108) = 0x02100100;
    R32(0x0400410C) = 16;
    R32(0x04004110) = 8;
    R32(0x0400411C) = 0x8C034000;
    MIC_CNT = 0x8002;
    while (R32(0x0400411C) & 0x80000000)
        ;
    unsigned copied = 0;
    for (unsigned i = 0; i < 16; ++i)
        copied |= dma[i];
    R32(0x021000A8) = copied;
    R32(0x021000AC) = dma[16];
    MIC_CNT = 0;
    R16(0x040001C0) = 0x8800;
    R16(0x040001C2) = 0;
    while (R16(0x040001C0) & 0x80)
        ;
    R16(0x040001C0) = 0x8000;
    R16(0x040001C2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}
"#;

#[test]
fn dsi_mic_fifo_flags_from_lifted_arm7() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi-mic-fifo");
    let (project, cache) = dsi_project_sources(
        &root,
        2,
        DSI_ARM9_C,
        MIC_FIFO_ARM7_C,
        &MIC_FIFO_PEEKS,
        false,
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "2000000",
            "--console",
            "dsi",
        ])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{stderr}");
    assert!(stderr.contains("unfound 0"), "{stderr}");
    assert!(stderr.contains("turned the console off"), "{stderr}");
    assert_eq!(
        read_peeks(&stdout, &MIC_FIFO_PEEKS),
        [0x100, 0x200, 0xE00, 0x900, 0x100, 0, 0, 0xDEAD_BEEF]
    );
}

#[test]
fn a_dsi_enhanced_image_gives_different_results_in_ds_and_dsi_mode() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi");
    let arm7_codec = format!("#define CODEC_PROBE\n{DSI_ARM7_C}");
    let addresses = [DSI_PEEKS.as_slice(), &[0x0210_0014, 0x0210_0018]].concat();
    let (project, cache) = dsi_project_sources(&root, 2, DSI_ARM9_C, &arm7_codec, &addresses, true);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let host = root.join("cache/projects/sample/build/host");
    let run = |console: &str| {
        let out = relift_proc::command(host.join("sample"))
            .args([
                "--headless",
                "--no-save",
                "--stats",
                "--max-ticks",
                "200000000",
            ])
            .args(["--console", console])
            .output()
            .expect("the program runs");
        let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
        let err = String::from_utf8_lossy(&out.stderr).into_owned();
        assert!(out.status.success(), "{console}: {stdout}{err}");
        assert!(err.contains("unfound 0"), "{console}: {err}");
        assert!(
            stdout.contains("peek 0x02100014 = 0x00ff1494")
                && stdout.contains("peek 0x02100018 = 0x00008202"),
            "{console}: {stdout}{err}"
        );
        (peeks(&stdout), format!("{stdout}{err}"))
    };
    for console in ["dsi", "auto"] {
        let (words, log) = run(console);
        assert_eq!(
            words,
            [0x51, 2, 1, 0x9A1D, 0x1D7],
            "{console}: {words:x?} {log}"
        );
    }
}

#[test]
fn a_dsi_enhanced_image_boots_as_a_ds_when_the_project_says_so() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi-ds");
    let arm7_legacy = format!("#define LEGACY_PORT_PROBE\n{DSI_ARM7_C}");
    let addresses = [DSI_PEEKS.as_slice(), &[0x0210_0020]].concat();
    let (project, cache) =
        dsi_project_sources(&root, 2, DSI_ARM9_C, &arm7_legacy, &addresses, false);
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).expect("relift.toml");
    let text = text.replace("[nds]\n", "[nds]\nconsole = \"ds\"\n");
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 2 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let host = root.join("cache/projects/sample/build/host");
    let out = relift_proc::command(host.join("sample"))
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "200000000",
        ])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    let err = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stdout}{err}");
    assert_eq!(peeks(&stdout), [0x50, 0, 0, 0, 0x1D7]);
    assert_eq!(read_peeks(&stdout, &[0x0210_0020]), [8]);
}

#[test]
fn a_dsiware_srl_executes_lifted_code_and_refuses_ds_mode() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi-exclusive");
    let (project, cache) = dsi_project(&root, 3);
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).expect("relift.toml");
    let metadata = "dsi_content_id = 0x00000001\n";
    assert!(
        text.contains(metadata),
        "TMD boot content ID missing from manifest"
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let program = root.join("cache/projects/sample/build/host/c/program.c");
    let emitted = std::fs::read_to_string(&program).expect("program.c");
    assert!(emitted.contains(".dsi_content_id = &(const uint32_t){0x00000001u}"));
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "200000000",
        ])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{stderr}");
    assert!(stderr.contains("unfound 0"), "{stderr}");
    assert_eq!(peeks(&stdout), [0x51, 3, 1, 0x9A1D, 0x1D7]);
    let text = text.replace(metadata, "");
    relift_cache::write_if_changed(&manifest, text.as_bytes())
        .expect("legacy relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let emitted = std::fs::read_to_string(&program).expect("legacy program.c");
    assert!(emitted.contains(".dsi_content_id = NULL"));
    let text = text.replace("[nds]\n", "[nds]\nconsole = \"ds\"\n");
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(
        stderr.contains("DSi-exclusive") && stderr.contains("does not run in DS mode"),
        "{stderr}"
    );
}

fn run_standalone_clear_dsiware(ext: &str) {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch(&format!("e2e-nds-dsiware-raw-{ext}"));
    let (_installed, _cache) = dsi_project(&root, 3);
    let image = std::fs::read(root.join("title/00030004/54455354/content/00000001.app"))
        .expect("the authored title has clear SRL bytes");
    let case = root.join(ext);
    let project = case.join("sample");
    std::fs::create_dir_all(&project).expect("the new project dir is creatable");
    let raw = case.join(format!("standalone.{ext}"));
    relift_cache::write_if_changed(&raw, &image).expect("standalone image is writable");
    let cache = case.join("cache");
    let cache = cache.to_str().expect("cache path is UTF-8");
    let out = tiny::relift(
        &project,
        &["--cache-dir", cache, "import", raw.to_str().unwrap()],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && stderr.contains("Nintendo DSi"),
        "standalone {ext} must import as Nintendo DSi: {stderr}"
    );
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(!text.contains("dsi_content_id"), "{text}");
    let text = text.replace(
        "peek = []",
        "peek = [0x02100000, 0x02100004, 0x02100008, 0x0210000C, 0x02100010]",
    );
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("configure guest peeks");
    let out = tiny::relift(&project, &["--cache-dir", cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success(),
        "standalone {ext} must build: {stderr}"
    );
    let out = relift_proc::command(case.join("cache/projects/sample/build/host/sample"))
        .current_dir(&case)
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "200000000",
        ])
        .output()
        .expect("the lifted raw program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success()
            && stderr.contains("unfound 0")
            && stderr.contains("turned the console off"),
        "{stdout}{stderr}"
    );
    assert_eq!(peeks(&stdout), [0x51, 3, 1, 0x9A1D, 0x1D7], "{ext}");
}

#[test]
fn standalone_clear_dsiware_srl_runs() {
    run_standalone_clear_dsiware("srl");
}

#[test]
fn standalone_clear_dsiware_app_runs() {
    run_standalone_clear_dsiware("app");
}
#[path = "fixtures/nds_wmix_heartbeat.rs"]
mod wmix_heartbeat;

#[path = "fixtures/nds_touch_burst.rs"]
mod touch_burst;

#[path = "fixtures/nds_installed_saves.rs"]
mod installed_saves;

#[path = "fixtures/nds_mmc_profile.rs"]
mod nds_mmc_profile;

#[path = "fixtures/nds_touch_edge.rs"]
mod touch_edge;

#[path = "fixtures/nds_sd_fat.rs"]
mod sd_fat;
#[path = "fixtures/nds_wifi_local.rs"]
mod wifi_local;

const WIFI_PEEKS: [u32; 20] = [
    0x0210_0090,
    0x0210_0094,
    0x0210_0098,
    0x0210_009C,
    0x0210_00A0,
    0x0210_00A4,
    0x0210_00A8,
    0x0210_00AC,
    0x0210_00B0,
    0x0210_00B4,
    0x0210_00B8,
    0x0210_00BC,
    0x0210_00C0,
    0x0210_00C4,
    0x0210_00C8,
    0x0210_00CC,
    0x0210_00D0,
    0x0210_00D4,
    0x0210_00D8,
    0x0210_00DC,
];

const WIFI_ARM7_C: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))
#define SDIO 0x04004A00

__attribute__((noinline)) static unsigned command(unsigned cmd, unsigned arg)
{
    R32(SDIO + 0x1C) = 0;
    R32(SDIO + 4) = arg;
    R16(SDIO) = (unsigned short)cmd;
    return R32(SDIO + 12);
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    R16(0x04004500) = 0x824a;
    while (R8(0x04004501) & 0x80) ;
    R16(0x04004500) = 0x8030;
    while (R8(0x04004501) & 0x80) ;
    R16(0x04004500) = 0x8110;
    while (R8(0x04004501) & 0x80) ;
    R16(SDIO + 0x24) = 0x100;
    command(3, 0);
    command(7, 0x10000);
    command(0x0434, 0x88000402);
    R32(0x02100090) = command(0x0434, 0x10000000 | (0x424 << 9)) & 255;
    R32(0x02100094) = command(0x0434, 0x10000000 | (0x450 << 9)) & 255;
    command(0x0C35, 0x94000004 | (0xFFC << 9));
    R16(SDIO + 0x30) = 1;
    R16(SDIO + 0x30) = 0;
    R32(0x02100098) = command(0x0434, 0x10000000 | (0x405 << 9)) & 1;
    R32(0x0210009C) = command(0x0434, 0x10000000 | (0x40A << 9)) & 255;
    R32(0x021000A0) = command(0x0434, 0x880000FF | (8 << 9)) & 255;
    R32(0x021000A4) = command(0x0434, 0x10A << 9) & 255;
    R32(0x021000A8) = command(0x0434, 0x113C << 9) & 255;
    R32(0x021000AC) = command(0x0434, 0x800000FF | (7 << 9));
    R32(0x021000B0) = command(0x0434, 0x880000FF | (7 << 9));
    R32(0x021000B4) = command(0x0434, 0x20000000 | (7 << 9));
    R32(0x021000B8) = command(0x1C35, 0x04000004 | (0x1100 << 9));
    R32(0x021000BC) = command(0x0434, 0x04000100 | (7 << 9));
    unsigned first = R16(SDIO + 0x30);
    R32(0x021000C0) = first | ((unsigned)R16(SDIO + 0x30) << 16);
    R32(0x021000C4) = command(0x0434, 7 << 9);
    R32(0x021000C8) = command(0x0C35, 0x84000002 | (0x10 << 9));
    R16(SDIO + 0x30) = 2;
    R32(0x021000CC) = command(0x0434, 0x10 << 9);
    R32(0x021000D0) = command(0x3835, 0x08000002 | (0x1100 << 9));
    first = R16(SDIO + 0x30);
    R32(0x021000D4) = first | ((unsigned)R16(SDIO + 0x30) << 16);
    R32(0x021000D8) = R32(SDIO + 0x1C) & 4;
    R32(0x021000DC) = command(0x1C35, 0x04000004 | (0x1FFFE << 9));
    R16(0x040001C0) = 0x8800;
    R16(0x040001C2) = 0;
    while (R16(0x040001C0) & 0x80) ;
    R16(0x040001C0) = 0x8000;
    R16(0x040001C2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}
"#;

const WIFI_ARM9_C: &str = r#"
__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    for (;;)
        __asm__ volatile("mcr p15, 0, %0, c7, c0, 4" ::"r"(0));
}
"#;

#[test]
fn dsi_offline_radio_boots_from_lifted_arm7() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-dsi-wifi");
    let (project, cache) =
        dsi_project_sources(&root, 2, WIFI_ARM9_C, WIFI_ARM7_C, &WIFI_PEEKS, false);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(
        stderr.contains("in 3 units, 0 instructions not lifted"),
        "{stderr}"
    );
    let out = relift_proc::command(root.join("cache/projects/sample/build/host/sample"))
        .args([
            "--headless",
            "--no-save",
            "--stats",
            "--max-ticks",
            "2000000",
            "--console",
            "dsi",
        ])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{stderr}");
    assert!(stderr.contains("unfound 0"), "{stderr}");
    assert_eq!(
        read_peeks(&stdout, &WIFI_PEEKS),
        [
            1,
            1,
            1,
            8,
            0x37,
            0x11,
            0x82,
            0x10FF,
            0x1083,
            0x1200,
            0x2000,
            0x2083,
            0x0271_0420,
            0x1083,
            0x2000,
            0x1002,
            0x2000,
            0x2020_2020,
            4,
            0x1100,
        ]
    );
}
