//! End to end for the Nintendo 64 guest: a synthetic ROM whose boot code
//! copies a routine from the cartridge to RDRAM with a PI DMA and calls it
//! there goes through `relift import`, `relift build` (analysis, the
//! per-segment lift, the C emitter, clang and the runtime) and runs
//! headless. The routine is bound by its hash when the DMA brings it in, so
//! the run shows its store with no missed code. A second ROM loads a
//! microcode routine into IMEM with an SP DMA and starts the RSP, whose
//! lifted code stores a word in DMEM and breaks. A third draws with the
//! RDP and shows it through VI, both through parallel-rdp, and checks the
//! picture against the one ares scans out (skipped with a note without a
//! Vulkan device, unless `RELIFT_VK_REQUIRE` is set). Skipped with a note
//! when clang is not on `PATH`.

mod tiny;

use relift_n64_formats::synth;

const T0: u32 = 8;
const T1: u32 = 9;
const T2: u32 = 10;
const T3: u32 = 11;
const T4: u32 = 12;
const T5: u32 = 13;
const T6: u32 = 14;
const RA: u32 = 31;
const SP: u32 = 29;
const S0: u32 = 16;
const S1: u32 = 17;
const S2: u32 = 18;
const S3: u32 = 19;

fn i(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    op << 26 | rs << 21 | rt << 16 | u32::from(imm)
}
fn lui(rt: u32, v: u16) -> u32 {
    i(0x0F, 0, rt, v)
}
fn ori(rt: u32, rs: u32, v: u16) -> u32 {
    i(0x0D, rs, rt, v)
}
fn andi(rt: u32, rs: u32, v: u16) -> u32 {
    i(0x0C, rs, rt, v)
}
fn sw(rt: u32, off: u16, base: u32) -> u32 {
    i(0x2B, base, rt, off)
}
fn lw(rt: u32, off: u16, base: u32) -> u32 {
    i(0x23, base, rt, off)
}
fn bne(rs: u32, rt: u32, off: i16) -> u32 {
    i(0x05, rs, rt, off as u16)
}
fn beq(rs: u32, rt: u32, off: i16) -> u32 {
    i(0x04, rs, rt, off as u16)
}
fn addiu(rt: u32, rs: u32, v: i16) -> u32 {
    i(0x09, rs, rt, v as u16)
}
fn and(rd: u32, rs: u32, rt: u32) -> u32 {
    rs << 21 | rt << 16 | rd << 11 | 0x24
}
fn jr(rs: u32) -> u32 {
    rs << 21 | 8
}
fn jal(t: u32) -> u32 {
    3 << 26 | (t >> 2 & 0x03FF_FFFF)
}
const NOP: u32 = 0;

/// The boot code at `0x80001000` (a PI DMA of 32 bytes from cartridge
/// `0x2000` to RDRAM `0x200000`, past the boot's MiB, a wait for it, a call there, a loop) and
/// the routine at ROM `0x2000` that stores `0x42` at `0x80300000`.
fn rom() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let boot = [
        lui(T0, 0xA460),
        lui(T1, 0x0020),
        sw(T1, 0, T0),
        lui(T1, 0x1000),
        ori(T1, T1, 0x2000),
        sw(T1, 4, T0),
        ori(T1, 0, 0x1F),
        sw(T1, 0xC, T0),
        lw(T2, 0x10, T0),
        andi(T2, T2, 1),
        bne(T2, 0, -3),
        NOP,
        jal(0x8020_0000),
        NOP,
        bne(0, T0, -1),
        NOP,
    ];
    let routine = [
        lui(T4, 0x8030),
        ori(T5, 0, 0x42),
        sw(T5, 0, T4),
        RA << 21 | 8,
        NOP,
    ];
    for (k, w) in boot.iter().enumerate() {
        rom[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom[0x1040..0x2000].fill(0);
    for (k, w) in routine.iter().enumerate() {
        rom[0x2000 + 4 * k..0x2004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom[0x2014..0x3000].fill(0);
    rom
}

/// Imports and builds `rom` with `env` set for the build; the scratch root
/// and the directory of the built game, or `None` without clang.
fn build(
    name: &str,
    rom: &[u8],
    env: &[(&str, &str)],
) -> Option<(std::path::PathBuf, std::path::PathBuf)> {
    build_with_disk(name, rom, None, env)
}

/// [`build`] of a cartridge with the 64DD disk `disk` beside it.
fn build_with_disk(
    name: &str,
    rom: &[u8],
    disk: Option<&[u8]>,
    env: &[(&str, &str)],
) -> Option<(std::path::PathBuf, std::path::PathBuf)> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("rom.z64");
    relift_cache::write_if_changed(&image, rom).expect("the ROM is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let mut import = vec!["--cache-dir", &cache, "import", &image];
    let disk_image = root.join("title.ndd").display().to_string();
    if let Some(disk) = disk {
        relift_cache::write_if_changed(std::path::Path::new(&disk_image), disk)
            .expect("the disk is writable");
        import.extend(["--disk", &disk_image]);
    }
    let out = tiny::relift(&project, &import);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("guest = \"n64\""), "{toml}");
    let out = tiny::relift_env(&project, &["--cache-dir", &cache, "-j", "4", "build"], env);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    let unlifted = std::fs::read_to_string(host.join("unlifted.txt")).unwrap_or_default();
    assert!(
        stderr.contains("0 instructions not lifted"),
        "{stderr}{unlifted}"
    );
    Some((root, host))
}

/// Imports, builds and runs `rom` headless for 3 frames with `--stats` and
/// `--dump`; the scratch root and the run's stderr, or `None` without clang.
fn build_and_run(name: &str, rom: &[u8]) -> Option<(std::path::PathBuf, String)> {
    let (root, host) = build(name, rom, &[])?;
    let dump = root.join("dump").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "3", "--stats", "--dump", &dump])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let err = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stdout}{err}");
    Some((root, format!("{stdout}{err}")))
}

/// Runs the built game headless for 3 frames with the call trace asked for
/// at `trace`; whether the run succeeded.
fn run_traced(host: &std::path::Path, trace: &std::path::Path) -> bool {
    relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "3"])
        .env("RELIFT_N64_TRACE", trace)
        .output()
        .expect("the program runs")
        .status
        .success()
}

#[test]
fn vr4300_cached_integer_load_interlocks_are_visible_in_count() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let mut boot = vec![
        lui(T0, 0x8040),
        lui(T1, 0x3A00),
        sw(T1, 0, T0),
        i(0x20, T0, T1, 0),
        ori(T4, 0, 0x5B),
        lui(T5, 0xA034),
    ];
    let count = |dst| i(0x10, 0, dst, 9 << 11);
    let subu = |dst: u32, lhs: u32, rhs: u32| lhs << 21 | rhs << 16 | dst << 11 | 0x23;
    let probes = [addiu(T2, T4, 0), addiu(T2, T1, 0), addiu(T1, T4, 0)];
    for (probe, consumer) in probes.into_iter().enumerate() {
        let at = u16::try_from(probe * 8).expect("fits");
        while !boot.len().is_multiple_of(8) {
            boot.push(NOP);
        }
        boot.extend([count(S0), NOP]);
        for _ in 0..32 {
            boot.extend([i(0x20, T0, T1, 0), consumer]);
        }
        boot.extend([count(S1), NOP, subu(S1, S1, S0), sw(S1, at, T5)]);
        boot.push(sw(if probe == 2 { T1 } else { T2 }, at + 4, T5));
    }
    boot.extend([ori(T6, 0, 0x539C), sw(T6, 24, T5), bne(0, T5, -1), NOP]);
    let end = 0x1000 + 4 * boot.len();
    let (words, _) = image[0x1000..end].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    image[end..0x2000].fill(0);

    let Some((root, host)) = build("e2e-n64-integer-interlock", &image, &[]) else {
        return;
    };
    let dump = root.join("interlock");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--no-audio", "--frames", "1", "--dump"])
        .arg(&dump)
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let ram = std::fs::read(dump.with_extension("rdram")).expect("the RDRAM dump");
    let word = |offset: usize| {
        let at = 0x34_0000 + offset;
        u32::from_be_bytes(ram[at..at + 4].try_into().expect("word"))
    };
    assert_eq!(word(24), 0x539C, "all timing probes ran");
    assert_eq!([word(4), word(12), word(20)], [0x5B, 0x3A, 0x5B]);
    assert_eq!(
        [word(8), word(16)],
        [word(0) + 16; 2],
        "source and encoded destination interlocks"
    );
}

#[test]
fn vr4300_cop1_load_dependency_uses_the_guest_register_bank() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let count = |dst| i(0x10, 0, dst, 9 << 11);
    let cop1_word = |op, base| i(op, base, T2, 0);
    let mfc1 = |dst| i(0x11, 0, dst, (T2 << 11) as u16);
    let mut boot = vec![
        lui(T0, 0x8040),
        ori(T3, T0, 0x10),
        i(0x3F, T0, T3, 0),
        ori(T4, 0, 0x5B),
        sw(T4, 0, T3),
        sw(T4, 4, T3),
        cop1_word(0x31, T3),
        lui(T5, 0xA034),
    ];
    let load_ptr = i(0x37, T0, T2, 0);
    let probes = [
        (load_ptr, cop1_word(0x31, T3), true),
        (load_ptr, cop1_word(0x31, T2), true),
        (load_ptr, cop1_word(0x35, T3), true),
        (load_ptr, cop1_word(0x35, T2), true),
        (mfc1(T1), addiu(T6, T4, 0), false),
        (mfc1(T1), addiu(T6, T1, 0), false),
    ];
    for (index, (producer, consumer, fp_result)) in probes.into_iter().enumerate() {
        let at = u16::try_from(index * 8).expect("fits");
        while !boot.len().is_multiple_of(8) {
            boot.push(NOP);
        }
        boot.extend([count(S0), NOP]);
        for _ in 0..32 {
            boot.extend([producer, consumer]);
        }
        let subu = S1 << 21 | S0 << 16 | S1 << 11 | 0x23;
        boot.extend([count(S1), NOP, subu, sw(S1, at, T5)]);
        if fp_result {
            boot.push(mfc1(T6));
        }
        boot.push(sw(T6, at + 4, T5));
    }
    boot.extend([ori(T6, 0, 0x539C), sw(T6, 48, T5), bne(0, T5, -1), NOP]);
    let end = 0x1000 + 4 * boot.len();
    let (words, _) = image[0x1000..end].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    image[end..0x2000].fill(0);

    let Some((root, host)) = build("e2e-n64-cop1-load-bank", &image, &[]) else {
        return;
    };
    let dump = root.join("cop1-load-bank");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--no-audio", "--frames", "1", "--dump"])
        .arg(&dump)
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let ram = std::fs::read(dump.with_extension("rdram")).expect("the RDRAM dump");
    let word = |offset: usize| {
        let at = 0x34_0000 + offset;
        u32::from_be_bytes(ram[at..at + 4].try_into().expect("word"))
    };
    assert_eq!(word(48), 0x539C, "all timing probes ran");
    for index in 0..6 {
        assert_eq!(word(index * 8 + 4), 0x5B, "probe {index} value");
    }
    assert_eq!(word(8), word(0) + 16, "LWC1 uses the loaded base");
    assert_eq!(word(24), word(16) + 16, "LDC1 uses the loaded base");
    assert_eq!(word(40), word(32), "MFC1 result requires no interlock");
}

#[test]
fn vr4300_count_write_holds_the_first_three_readbacks() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let count = |dst| i(0x10, 0, dst, 9 << 11);
    let seeds = [0u32, 100, 0x1234, 0x0800_0000, 0xFFFF_FFFC, 0xFFFF_FFFF];
    let mut boot = vec![lui(T5, 0xA034)];
    for (probe, (seed, calibrated)) in seeds
        .into_iter()
        .flat_map(|seed| [(seed, false), (seed, true)])
        .enumerate()
    {
        let slot = u16::try_from(probe * 16).unwrap();
        boot.extend([
            lui(T0, (seed >> 16) as u16),
            ori(T0, T0, seed as u16),
            ori(T6, 0, 2),
        ]);
        while !boot.len().is_multiple_of(8) {
            boot.push(NOP);
        }
        boot.extend([NOP, i(0x10, 4, T0, 9 << 11)]);
        if calibrated {
            boot.extend([NOP; 2]);
        }
        boot.extend([
            count(T1),
            count(T2),
            count(T3),
            count(T4),
            addiu(T6, T6, -1),
            bne(T6, 0, if calibrated { -10 } else { -8 }),
            NOP,
            sw(T1, slot, T5),
            sw(T2, slot + 4, T5),
            sw(T3, slot + 8, T5),
            sw(T4, slot + 12, T5),
        ]);
    }
    boot.extend([ori(T6, 0, 0xC091), sw(T6, 192, T5), bne(0, T5, -1), NOP]);
    let end = 0x1000 + boot.len() * 4;
    let (words, _) = image[0x1000..end].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    image[end..0x2000].fill(0);
    let Some((root, _)) = build_and_run("e2e-n64-count-hazard", &image) else {
        return;
    };
    let ram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    let word = |i: usize| {
        let at = 0x34_0000 + 4 * i;
        u32::from_be_bytes(ram[at..at + 4].try_into().unwrap())
    };
    assert_eq!(word(48), 0xC091, "all Count probes ran");
    for (probe, seed) in seeds.into_iter().enumerate() {
        assert_eq!(
            std::array::from_fn(|i| word(8 * probe + i)),
            [seed, seed, seed, seed.wrapping_add(1)],
            "Count readback after writing {seed:08x}"
        );
        let at = 8 * probe + 4;
        assert_eq!(
            std::array::from_fn(|i| word(at + i + 1).wrapping_sub(word(at + i))),
            [1, 0, 1],
            "Count deltas after two settling instructions for {seed:08x}"
        );
    }
}

#[test]
fn vr4300_signed_hilo_exercises_non_sign_extended_operands() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let cases: [(u32, [u64; 2], [u64; 2]); 54] = [
        (
            0x1A,
            [0x0000_0000_0001_E240, 0x0000_0000_7FFF_FFFF],
            [0x0000_0000_0001_E240, 0x0000_0000_0000_0000],
        ),
        (
            0x1A,
            [0x0000_0000_0001_E240, 0x0000_0000_8000_0000],
            [0xFFFF_FFFF_8001_E240, 0xFFFF_FFFF_AAAA_AAAB],
        ),
        (
            0x1A,
            [0x0000_0000_0001_E240, 0x0000_0001_8000_0000],
            [0xFFFF_FFFF_8001_E240, 0xFFFF_FFFF_AAAA_AAAB],
        ),
        (
            0x1A,
            [0x0000_0000_0001_E240, 0x0000_0001_0000_0001],
            [0x0000_0000_0001_E240, 0x0000_0000_0000_0000],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFE_1DC0, 0xFFFF_FFFE_FFFF_FFFF],
            [0xFFFF_FFFF_FFFE_1DC0, 0x0000_0000_0000_0000],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFE_1DC0, 0xFFFF_FFFF_7FFF_FFFF],
            [0x0000_0000_2AA8_C86B, 0xFFFF_FFFF_AAAA_AAAB],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFE_1DC0, 0xFFFF_FFFF_8000_0000],
            [0xFFFF_FFFF_FFFE_1DC0, 0x0000_0000_0000_0000],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFE_1DC0, 0x8000_0000_8000_0000],
            [0xFFFF_FFFF_FFFE_1DC0, 0x0000_0000_0000_0000],
        ),
        (
            0x1A,
            [0x0000_0000_0000_002F, 0xFFFF_FFFF_0000_0003],
            [0x0000_0000_0000_0030, 0x0000_0000_5555_5555],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFF_FFD1, 0xFFFF_FFFF_0000_0003],
            [0xFFFF_FFFF_FFFF_FFD0, 0xFFFF_FFFF_AAAA_AAAB],
        ),
        (
            0x1A,
            [0x0000_0000_0000_002F, 0x0000_0000_8000_0000],
            [0xFFFF_FFFF_8000_002F, 0xFFFF_FFFF_AAAA_AAAB],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFF_FFD1, 0x0000_0000_8000_0000],
            [0x0000_0000_7FFF_FFD1, 0x0000_0000_5555_5555],
        ),
        (
            0x1A,
            [0x0000_0000_0000_002F, 0x5ACE_2141_FEDC_BA98],
            [0x0000_0000_5006_119F, 0xFFFF_FFFF_AAAA_AAA6],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_FFFF_FFD1, 0x5ACE_2141_FEDC_BA98],
            [0xFFFF_FFFF_AFF9_EE61, 0x0000_0000_5555_555A],
        ),
        (
            0x1A,
            [0x0000_0000_8000_0000, 0x5ACE_2141_FEDC_BA98],
            [0x0000_0000_2FF9_EE90, 0x0000_0000_5555_555A],
        ),
        (
            0x1A,
            [0x0000_0000_7FFF_FFFF, 0x8000_0000_0000_0000],
            [0x0000_0000_7FFF_FFFF, 0x0000_0000_5555_5555],
        ),
        (
            0x1A,
            [0x0000_0000_7777_7777, 0x1234_5678_0000_0003],
            [0x0000_0000_7777_7777, 0x0000_0000_0000_0000],
        ),
        (
            0x1A,
            [0x0000_0000_0000_002F, 0x8000_0000_0000_0001],
            [0xFFFF_FFFF_AAAA_AADA, 0x0000_0000_5555_5555],
        ),
        (
            0x18,
            [0x0000_0001_2000_0003, 0xA5A5_A5A4_0000_0005],
            [0x7FFF_FFF9, 0xFFFF_FFFF_A000_000F],
        ),
        (
            0x18,
            [0xFEDC_BA98_8000_0001, 0x0123_4562_0000_000B],
            [0xFFFF_FFFF_F37C_048F, 0xFFFF_FFFF_8000_000B],
        ),
        (
            0x1A,
            [0xABCD_EF01_8000_0011, 0x0000_0003_0000_0005],
            [0xFFFF_FFFF_8000_0011, 0],
        ),
        (
            0x1A,
            [0x1234_5678_0000_002F, 0xFFFF_FFFF_FFFF_FFF1],
            [2, 0xFFFF_FFFF_FFFF_FFFD],
        ),
        (0x1A, [0x89AB_CDEF_0000_0028, 7], [5, 5]),
        (0x18, [0, 0], [0, 0]),
        (0x18, [0x0000_0000_0000_0010, 0], [0, 0]),
        (0x18, [0, 0x0000_0000_0000_0010], [0, 0]),
        (
            0x18,
            [0x0000_0000_0000_0010, 0x0000_0000_0000_0010],
            [0, 0x0000_0000_0000_0100],
        ),
        (
            0x18,
            [0x0000_0000_FFFF_FFFF, 0x0000_0000_0000_0010],
            [0x0000_0000_0000_000F, 0xFFFF_FFFF_FFFF_FFF0],
        ),
        (
            0x18,
            [0x0000_00EE_FFFF_FFFF, 0x0000_0000_0000_0010],
            [0x0000_0000_0000_0EEF, 0xFFFF_FFFF_FFFF_FFF0],
        ),
        (
            0x18,
            [0x0000_0000_0000_0010, 0x0000_00EE_FFFF_FFFF],
            [0xFFFF_FFFF_FFFF_FFEF, 0xFFFF_FFFF_FFFF_FFF0],
        ),
        (
            0x18,
            [0x0000_0000_1234_5678, 0x0000_0000_0001_2334],
            [0x0000_0000_0000_14B5, 0x0000_0000_30EB_F860],
        ),
        (
            0x18,
            [0x0000_0000_0001_2334, 0x0000_0000_1234_5678],
            [0x0000_0000_0000_14B5, 0x0000_0000_30EB_F860],
        ),
        (
            0x18,
            [0x0000_0FF0_1234_5678, 0x0000_0000_0001_2334],
            [0x0000_0000_1221_2175, 0x0000_0000_30EB_F860],
        ),
        (
            0x18,
            [0x0000_0000_0001_2334, 0x0000_0FF0_1234_5678],
            [0x0000_0000_0000_14B5, 0x0000_0000_30EB_F860],
        ),
        (
            0x18,
            [0xFFFF_FFFF_FFFF_FFFF, 0x0000_0000_0000_0010],
            [0xFFFF_FFFF_FFFF_FFFF, 0xFFFF_FFFF_FFFF_FFF0],
        ),
        (
            0x18,
            [0x0000_0000_0000_0010, 0xFFFF_FFFF_FFFF_FFFF],
            [0xFFFF_FFFF_FFFF_FFFF, 0xFFFF_FFFF_FFFF_FFF0],
        ),
        (
            0x18,
            [0x0000_000F_7000_0001, 0x0000_0000_0000_0010],
            [0x0000_0000_0000_00F7, 0x0000_0000_0000_0010],
        ),
        (
            0x18,
            [0x0000_0000_0000_0010, 0x0000_000F_7000_0001],
            [0xFFFF_FFFF_FFFF_FFF7, 0x0000_0000_0000_0010],
        ),
        (
            0x18,
            [0x0000_000F_0000_0000, 0x0000_0000_0000_0010],
            [0x0000_0000_0000_00F0, 0],
        ),
        (
            0x18,
            [0x0000_0000_0000_0010, 0x0000_000F_0000_0000],
            [0xFFFF_FFFF_FFFF_FFF0, 0],
        ),
        (
            0x18,
            [0x0000_000C_0000_0000, 0x0000_0000_0000_0001],
            [0x0000_0000_0000_000C, 0],
        ),
        (
            0x18,
            [0x0000_0000_0000_0001, 0x0000_000C_0000_0000],
            [0xFFFF_FFFF_FFFF_FFFC, 0],
        ),
        (
            0x18,
            [0x0000_0002_0000_0000, 0x0000_0000_0000_0001],
            [0x0000_0000_0000_0002, 0],
        ),
        (
            0x18,
            [0x0000_0000_0000_0001, 0x0000_0002_0000_0000],
            [0x0000_0000_0000_0002, 0],
        ),
        (
            0x18,
            [0x0000_0004_0000_0000, 0x0000_0000_0000_0001],
            [0x0000_0000_0000_0004, 0],
        ),
        (
            0x18,
            [0x0000_0000_0000_0001, 0x0000_0004_0000_0000],
            [0xFFFF_FFFF_FFFF_FFFC, 0],
        ),
        (
            0x18,
            [0x0000_0008_0000_0000, 0x0000_0000_0000_0001],
            [0x0000_0000_0000_0008, 0],
        ),
        (0x18, [0x0000_0000_0000_0001, 0x0000_0008_0000_0000], [0, 0]),
        (
            0x18,
            [0x0000_0040_0000_0000, 0x0000_0000_0000_0001],
            [0x0000_0000_0000_0040, 0],
        ),
        (0x18, [0x0000_0000_0000_0001, 0x0000_0040_0000_0000], [0, 0]),
        (
            0x1A,
            [0x0000_0000_0123_4567, 0],
            [0x0000_0000_0123_4567, 0xFFFF_FFFF_FFFF_FFFF],
        ),
        (0x1A, [0, 0], [0, 0xFFFF_FFFF_FFFF_FFFF]),
        (
            0x1A,
            [0xFFFF_FFFF_F123_4567, 0],
            [0xFFFF_FFFF_F123_4567, 0x0000_0000_0000_0001],
        ),
        (
            0x1A,
            [0xFFFF_FFFF_8000_0000, 0xFFFF_FFFF_FFFF_FFFF],
            [0, 0xFFFF_FFFF_8000_0000],
        ),
    ];
    let mut boot = vec![lui(T0, 0x8000), lui(T5, 0xA034)];
    for (case, &(op, input, _)) in cases.iter().enumerate() {
        let slot = u16::try_from(case * 16).unwrap();
        let addr = 0x1C00 + slot;
        for (k, operand) in input.into_iter().enumerate() {
            let at = usize::from(addr) + k * 8;
            image[at..at + 8].copy_from_slice(&operand.to_be_bytes());
        }
        boot.extend([
            i(0x37, T0, T1, addr),
            i(0x37, T0, T2, addr + 8),
            T1 << 21 | T2 << 16 | op,
            T3 << 11 | 0x10,
            T4 << 11 | 0x12,
            i(0x3F, T5, T3, slot),
            i(0x3F, T5, T4, slot + 8),
        ]);
    }
    let marker = u16::try_from(cases.len() * 16).unwrap();
    boot.extend([ori(T6, 0, 0x4C29), sw(T6, marker, T5), bne(0, T5, -1), NOP]);
    let end = 0x1000 + boot.len() * 4;
    let (words, _) = image[0x1000..end].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    image[end..0x1C00].fill(0);
    let Some((root, _)) = build_and_run("e2e-n64-signed-hilo", &image) else {
        return;
    };
    let ram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    let ram = &ram[0x34_0000..];
    assert_eq!(
        &ram[usize::from(marker)..usize::from(marker) + 4],
        &0x4C29u32.to_be_bytes(),
        "all HI/LO probes ran"
    );
    let actual = std::array::from_fn(|case| {
        let at = case * 16;
        let word = |offset| u64::from_be_bytes(ram[offset..offset + 8].try_into().expect("word"));
        [word(at), word(at + 8)]
    });
    assert_eq!(actual, cases.map(|(_, _, expect)| expect), "HI/LO cases");
}

#[test]
fn vr4300_random_decrements_and_wraps_for_each_wired_value() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let mut boot = vec![ori(T6, 0, 2)];
    let outer = boot.len();
    boot.extend([lui(T5, 0xA034), ori(T0, 0, 0), ori(S0, 0, 64)]);
    let inner = boot.len();
    boot.extend([NOP, i(0x10, 4, T0, 6 << 11)]);
    for (nops, reg) in [(2, T1), (14, T2), (14, T3), (68, T4)] {
        boot.extend(std::iter::repeat_n(ori(0, 0, 0), nops));
        boot.push(i(0x10, 0, reg, 1 << 11));
    }
    boot.extend([
        sw(T1, 0, T5),
        sw(T2, 4, T5),
        sw(T3, 8, T5),
        sw(T4, 12, T5),
        addiu(T0, T0, 1),
    ]);
    let next_wired = -i16::try_from(boot.len() + 1 - inner).unwrap();
    boot.extend([
        bne(T0, S0, next_wired),
        addiu(T5, T5, 16),
        addiu(T6, T6, -1),
    ]);
    let warm = -i16::try_from(boot.len() + 1 - outer).unwrap();
    boot.extend([
        bne(T6, 0, warm),
        NOP,
        ori(T6, 0, 0x6C13),
        sw(T6, 0, T5),
        bne(0, T5, -1),
        NOP,
    ]);
    image[0x1000..0x2000].fill(0);
    for (k, word) in boot.into_iter().enumerate() {
        let at = 0x1000 + 4 * k;
        image[at..at + 4].copy_from_slice(&word.to_be_bytes());
    }
    let Some((root, _)) = build_and_run("e2e-n64-random-decrement", &image) else {
        return;
    };
    let ram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    let word = |offset: usize| {
        let at = 0x34_0000 + offset;
        u32::from_be_bytes(ram[at..at + 4].try_into().unwrap())
    };
    assert_eq!(word(64 * 16), 0x6C13, "all Random timing probes ran");
    for wired in 0..64u32 {
        for (idx, steps) in [1, 16, 31, 100].into_iter().enumerate() {
            let expected = (0..steps).fold(31u32, |random, _| {
                if random == wired {
                    31
                } else {
                    random.wrapping_sub(1) & 63
                }
            });
            assert_eq!(
                word(wired as usize * 16 + idx * 4),
                expected,
                "Wired {wired}, Random step {steps}"
            );
        }
    }
}

#[test]
fn vr4300_hilo_instruction_cost_matches_published_gaps() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let count = |dst| i(0x10, 0, dst, 9 << 11);
    let cases: &[(u32, &[(usize, u32)])] = &[
        (0x18, &[(0, 6), (1, 7), (4, 10), (8, 14)]),
        (0x19, &[(0, 6), (4, 10)]),
        (0x1C, &[(0, 9), (1, 10), (7, 16), (11, 20)]),
        (0x1D, &[(0, 9)]),
        (0x1A, &[(0, 38), (1, 39), (36, 74), (40, 78)]),
        (0x1B, &[(0, 38)]),
        (0x1E, &[(0, 70), (1, 71), (68, 138), (72, 142)]),
        (0x1F, &[(0, 70)]),
    ];
    let mut boot = vec![ori(T0, 0, 21), ori(T1, 0, 3), lui(T5, 0xA034)];
    let mut expected = Vec::new();
    for &(op, gaps) in cases {
        for &(gap, cycles) in gaps {
            let offset = u16::try_from(expected.len() * 12).unwrap();
            expected.push((op, gap, cycles));
            for (probe, inst) in [NOP, T0 << 21 | T1 << 16 | op].into_iter().enumerate() {
                boot.push(ori(T6, 0, 2));
                while !boot.len().is_multiple_of(8) {
                    boot.push(NOP);
                }
                let start = boot.len();
                boot.extend([count(S0), NOP]);
                for _ in 0..2 {
                    boot.push(inst);
                    boot.extend(std::iter::repeat_n(ori(0, 0, 0), gap));
                    boot.push(T4 << 11 | 0x12);
                }
                boot.extend([count(S1), NOP, addiu(T6, T6, -1)]);
                let again = -i16::try_from(boot.len() + 1 - start).unwrap();
                boot.extend([
                    bne(T6, 0, again),
                    NOP,
                    S1 << 21 | S0 << 16 | S2 << 11 | 0x23,
                    sw(S2, offset + 4 * u16::try_from(probe).unwrap(), T5),
                ]);
                if probe == 1 {
                    boot.push(sw(T4, offset + 8, T5));
                }
            }
        }
    }
    let marker = u16::try_from(expected.len() * 12).unwrap();
    boot.extend([ori(T6, 0, 0x2821), sw(T6, marker, T5), bne(0, T5, -1), NOP]);
    image[0x1000..0x4000].fill(0);
    for (k, word) in boot.into_iter().enumerate() {
        let at = 0x1000 + 4 * k;
        image[at..at + 4].copy_from_slice(&word.to_be_bytes());
    }
    let Some((root, _)) = build_and_run("e2e-n64-hilo-cost", &image) else {
        return;
    };
    let ram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    let word = |offset: usize| {
        let at = 0x34_0000 + offset;
        u32::from_be_bytes(ram[at..at + 4].try_into().unwrap())
    };
    assert_eq!(
        word(usize::from(marker)),
        0x2821,
        "all HI/LO timing probes ran"
    );
    for (probe, (op, gap, cycles)) in expected.into_iter().enumerate() {
        let offset = probe * 12;
        let result = if op & 2 == 0 { 63 } else { 7 };
        assert_eq!(word(offset + 8), result, "MFLO after op {op:#x}, gap {gap}");
        assert_eq!(
            word(offset + 4).wrapping_sub(word(offset)),
            cycles - u32::try_from(gap).unwrap() - 2,
            "HI/LO issue cycles after op {op:#x}, gap {gap}"
        );
    }
}

#[test]
fn guarded_uncached_store_consumes_mi_repeat() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let watch_lo = |src| i(0x10, 4, src, 18 << 11);
    let boot = [
        lui(T0, 0xA430),
        lui(T1, 0xA034),
        lui(T2, 0x1234),
        ori(T2, T2, 0x5678),
        ori(T3, 0, 0x10F),
        watch_lo(0),
        sw(T3, 0, T0),
        sw(T2, 0, T1),
        lw(T4, 0, T0),
        sw(T4, 0x100, T1),
        ori(T5, 0, 1),
        watch_lo(T5),
        sw(T3, 0, T0),
        lui(T6, 0x8034),
        sw(T2, 0x80, T6),
        lw(T4, 0, T0),
        sw(T2, 0x20, T1),
        lw(T5, 0, T0),
        ori(T6, 0, 0x80),
        sw(T6, 0, T0),
        sw(T2, 0x40, T1),
        sw(T4, 0x104, T1),
        sw(T5, 0x108, T1),
        ori(T6, 0, 0x6C17),
        sw(T6, 0x10C, T1),
        bne(T1, 0, -1),
        NOP,
    ];
    image[0x1000..0x2000].fill(0);
    let (words, _) = image[0x1000..0x1000 + 4 * boot.len()].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    let Some((root, _)) = build_and_run("e2e-n64-repeat-watch-guard", &image) else {
        return;
    };
    let ram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    let data = &ram[0x34_0000..0x34_0110];
    let word = |at| u32::from_be_bytes(data[at..at + 4].try_into().unwrap());
    let pattern = 0x1234_5678u32.to_be_bytes().repeat(4);
    assert_eq!(word(0x10C), 0x6C17, "all MI Repeat controls ran");
    assert_eq!(&data[0..16], pattern, "ordinary KSEG1 Repeat");
    assert_eq!(word(0x100) & 0x80, 0, "ordinary store consumed Repeat");
    assert_eq!(
        word(0x104) & 0x80,
        0x80,
        "guarded KSEG0 store left Repeat armed"
    );
    assert_eq!(word(0x40), 0x1234_5678, "disarmed KSEG1 store ran");
    assert_eq!(&data[0x44..0x50], &[0; 12], "disarmed store did not repeat");
    assert_eq!(&data[0x20..0x30], pattern, "guarded KSEG1 Repeat");
    assert_eq!(word(0x108) & 0x80, 0, "guarded KSEG1 store consumed Repeat");
}

#[test]
fn vru_read_without_a_result_source_stops_the_lifted_guest() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let boot = [
        lui(T0, 0xA040),
        ori(T1, 0, 3),
        sw(T1, 0, T0),
        lui(T1, 0x2509),
        sw(T1, 4, T0),
        lui(T1, 0x00FE),
        sw(T1, 44, T0),
        ori(T1, 0, 1),
        sw(T1, 60, T0),
        lui(T0, 0xA480),
        lui(T1, 0x0040),
        lui(T2, 0x1FC0),
        ori(T2, T2, 0x07C0),
        sw(T1, 0, T0),
        sw(T2, 0x10, T0),
        lw(T3, 0x18, T0),
        andi(T3, T3, 1),
        bne(T3, 0, -3),
        NOP,
        sw(0, 0x18, T0),
        sw(T1, 0, T0),
        sw(T2, 4, T0),
        bne(T0, 0, -1),
        NOP,
    ];
    image[0x1000..0x2000].fill(0);
    let end = 0x1000 + 4 * boot.len();
    let (words, _) = image[0x1000..end].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    let Some((root, host)) = build("e2e-n64-vru-no-source", &image, &[]) else {
        return;
    };
    let run = |kind| {
        relift_proc::command(host.join("sample"))
            .args([
                "--headless",
                "--no-audio",
                "--frames",
                "1",
                "--relift-set",
                kind,
            ])
            .env("RELIFT_REPORT_DIR", root.join("reports"))
            .output()
            .expect("the program runs")
    };
    assert!(run("n64.p4.device=controller").status.success());
    let out = run("n64.p4.device=vru");
    let error = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(1), "{error}");
    assert!(error.contains("kind: n64-vru"), "{error}");
    assert!(
        error.contains("Joybus 0x09 requires a recognition result source"),
        "{error}"
    );
}

fn fixed_tlb_fixture(dest: u32, large: bool, after_call: &[u32]) -> Vec<u8> {
    let mtc0 = |rt, rd: u16| i(0x10, 4, rt, rd << 11);
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    image[0x1000..0x3000].fill(0);
    let mut boot = vec![
        mtc0(0, 12),
        lui(T1, 0x0040),
        mtc0(T1, 10),
        ori(T2, 0, if large { 1 } else { 0x009F }),
        mtc0(T2, 2),
        ori(T2, 0, if large { 0x011F } else { 1 }),
        mtc0(T2, 3),
        ori(T2, 0, if large { 0x6000 } else { 0 }),
        mtc0(T2, 5),
        mtc0(0, 0),
        0x4200_0002,
        lui(T0, 0xA034),
        lw(T3, if large { 0x6000 } else { 0 }, T1),
        lui(T4, 0x340D),
        ori(T4, T4, 0x245A),
        bne(T3, T4, 6),
        NOP,
        sw(T3, 0, T0),
        lui(T2, (dest >> 16) as u16),
        ori(T2, T2, dest as u16),
        T2 << 21 | RA << 11 | 9,
        NOP,
    ];
    boot.extend_from_slice(after_call);
    boot.extend([bne(T0, 0, -1), NOP]);
    let target = [
        ori(T5, 0, 0x245A),
        RA << 21 | T6 << 11 | 0x21,
        i(1, 0, 17, 5),
        NOP,
        sw(T5, 4, T0),
        sw(RA, 8, T0),
        jr(T6),
        NOP,
        jr(RA),
        NOP,
    ];
    let code = if large { 0x6000 } else { 0x2000 };
    for (offset, words) in [(0x1000, boot.as_slice()), (code, target.as_slice())] {
        for (k, word) in words.iter().enumerate() {
            let at = offset + 4 * k;
            image[at..at + 4].copy_from_slice(&word.to_be_bytes());
        }
    }
    image
}

#[test]
fn fixed_tlb_alias_executes_at_virtual_pc() {
    for (dest, large, name) in [
        (0x8000_2000, false, "tlb-proof-direct"),
        (0x0040_0000, false, "tlb-proof-alias"),
        (0x0040_6000, true, "tlb-proof-16k-odd"),
    ] {
        let image = fixed_tlb_fixture(dest, large, &[]);

        let Some((root, host)) = build(name, &image, &[]) else {
            return;
        };
        let dump = root.join("dump");
        let out = relift_proc::command(host.join("sample"))
            .args([
                "--headless",
                "--no-audio",
                "--frames",
                "1",
                "--stats",
                "--dump",
            ])
            .arg(&dump)
            .env("RELIFT_REPORT_DIR", root.join("reports"))
            .output()
            .expect("authored cartridge runs");
        let err = String::from_utf8_lossy(&out.stderr);
        println!("target={dest:#010x} exit={:?}\n{err}", out.status.code());
        assert!(
            out.status.success(),
            "mapped call at {dest:#010x} did not execute\n{err}"
        );
        let ram = std::fs::read(dump.with_extension("rdram")).expect("RDRAM dump");
        assert_eq!(&ram[0x34_0000..0x34_0004], &[0x34, 0x0D, 0x24, 0x5A]);
        assert_eq!(&ram[0x34_0004..0x34_0008], &[0, 0, 0x24, 0x5A]);
        assert_eq!(&ram[0x34_0008..0x34_000C], &(dest + 16).to_be_bytes());
    }
}

#[test]
fn fixed_tlb_alias_rejects_stale_native_code() {
    let dest = 0x0040_0000;
    for (remap, name) in [(true, "tlb-proof-remap"), (false, "tlb-proof-mutate")] {
        let mut after_call = vec![ori(T4, 0, 0x245A), bne(T5, T4, -1), NOP, ori(T5, 0, 0)];
        if remap {
            after_call.extend([
                ori(T4, 0, 0x00DF),
                sw(T4, 12, T0),
                lw(T4, 12, T0),
                NOP,
                i(0x10, 4, T4, 2 << 11),
                0x4200_0002,
                lw(T3, 0x100, T1),
                ori(T4, 0, 0x1166),
                bne(T3, T4, -1),
                NOP,
            ]);
        } else {
            after_call.extend([lui(T4, 0xA000), sw(0, 0x2000, T4)]);
        }
        after_call.extend([lui(T2, 0x0040), T2 << 21 | RA << 11 | 9, NOP]);
        let mut image = fixed_tlb_fixture(dest, false, &after_call);
        if remap {
            image.copy_within(0x2000..0x2028, 0x3000);
            image[0x3100..0x3104].copy_from_slice(&0x1166u32.to_be_bytes());
        }
        let Some((root, host)) = build(name, &image, &[]) else {
            return;
        };
        let out = relift_proc::command(host.join("sample"))
            .args(["--headless", "--no-audio", "--frames", "1", "--stats"])
            .env("RELIFT_REPORT_DIR", root.join("reports"))
            .output()
            .expect("authored cartridge runs");
        let err = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(1), "{name}: {err}");
        assert!(
            err.contains("mapped code at 0x00400000 no longer matches the lifted run"),
            "{name}: {err}"
        );
        assert!(err.contains("r13 0000000000000000"), "{name}: {err}");
        if remap {
            assert!(err.contains("r11 0000000000001166"), "{name}: {err}");
        }
        assert!(err.contains("interpreted 0"), "{name}: {err}");
    }
}

#[test]
fn the_call_trace_exists_only_in_builds_that_ask_for_it() {
    let r = rom();
    let Some((root, host)) = build("e2e-n64-trace", &r, &[("RELIFT_N64_TRACE", "1")]) else {
        return;
    };
    let trace = root.join("calls.tsv");
    assert!(run_traced(&host, &trace));
    let text = std::fs::read_to_string(&trace).expect("the trace is written");
    assert!(text.starts_with("call\tframe\tcycle\tcount\tlast_frame\n"));
    assert!(text.lines().count() >= 2, "{text}");
    let Some((root, host)) = build("e2e-n64-no-trace", &r, &[]) else {
        return;
    };
    let trace = root.join("calls.tsv");
    assert!(run_traced(&host, &trace));
    assert!(!trace.exists(), "a default build writes no trace");
}

#[test]
fn an_n64_build_records_the_digest_of_the_embedded_normalized_rom() {
    let canonical = rom();
    let swapped = relift_n64_formats::ByteOrder::V64
        .encode(&canonical)
        .expect("encode ROM as v64");
    let Some((_root, host)) = build("e2e-n64-identity", &swapped, &[]) else {
        return;
    };
    let expected: String = relift_switch_formats::sha256(&canonical)
        .iter()
        .map(|byte| format!("{byte:02x}"))
        .collect();
    assert_eq!(std::fs::read(host.join("c/rom.bin")).unwrap(), canonical);
    let rom_c = std::fs::read_to_string(host.join("c/rom.c")).unwrap();
    assert!(
        rom_c.contains(&format!("\"{expected}\"")),
        "rom.c lacks normalized ROM digest"
    );
    let program_c = std::fs::read_to_string(host.join("c/program.c")).unwrap();
    assert!(
        program_c.contains("&rl_n64_embedded_rom"),
        "launcher does not use the embedded identity"
    );
}

#[test]
fn vr4300_wired_write_preserves_random_for_one_instruction() {
    let mut image = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let mtc0_wired = |src| i(0x10, 4, src, 6 << 11);
    let mfc0_random = |dst| i(0x10, 0, dst, 1 << 11);
    let mut boot = vec![lui(T5, 0xA034), ori(T0, 0, 20)];
    for (case, (new_wired, gap)) in [(5, 0), (5, 1), (20, 1)].into_iter().enumerate() {
        boot.extend([ori(T1, 0, new_wired), ori(T4, 0, 2)]);
        let start = boot.len();
        boot.push(mtc0_wired(T0));
        boot.extend([NOP; 11]);
        boot.extend([mfc0_random(T2), NOP, NOP, mtc0_wired(T1)]);
        boot.extend(std::iter::repeat_n(NOP, gap));
        boot.extend([mfc0_random(T3), addiu(T4, T4, -1)]);
        let back = -i16::try_from(boot.len() + 1 - start).unwrap();
        let slot = u16::try_from(case * 8).unwrap();
        boot.extend([
            bne(T4, 0, back),
            NOP,
            sw(T2, slot, T5),
            sw(T3, slot + 4, T5),
        ]);
    }
    while !boot.len().is_multiple_of(8) {
        boot.push(NOP);
    }
    boot.extend([
        mtc0_wired(T0),
        NOP,
        NOP,
        NOP,
        i(0x14, 0, T0, 1),
        mtc0_wired(T0),
        NOP,
        mfc0_random(T2),
        sw(T2, 28, T5),
        ori(T6, 0, 0x6D31),
        sw(T6, 24, T5),
        bne(0, T5, -1),
        NOP,
    ]);
    let end = 0x1000 + boot.len() * 4;
    let (words, _) = image[0x1000..end].as_chunks_mut::<4>();
    for (bytes, word) in words.iter_mut().zip(boot) {
        *bytes = word.to_be_bytes();
    }
    image[end..0x2000].fill(0);
    let Some((root, _)) = build_and_run("e2e-n64-wired-random", &image) else {
        return;
    };
    let ram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    let word = |offset: usize| {
        let at = 0x34_0000 + offset;
        u32::from_be_bytes(ram[at..at + 4].try_into().expect("word"))
    };
    assert_eq!(word(24), 0x6D31, "all Random probes ran");
    assert_eq!(
        [word(0), word(4), word(8), word(12), word(16), word(20)],
        [21, 29, 21, 31, 21, 31],
        "Wired-to-Random readback"
    );
    assert_eq!(word(28), 27, "annulled Wired write did not restart Random");
}

#[test]
fn code_loaded_by_pi_dma_builds_binds_and_runs() {
    let Some((root, err)) = build_and_run("e2e-n64-dma", &rom()) else {
        return;
    };
    assert!(
        err.contains("interpreted 0, pi dmas 1,")
            && err.contains("mismatches 0")
            && err.contains("misses 0"),
        "{err}"
    );
    let rdram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    assert_eq!(&rdram[0x20_0000..0x20_0004], &lui(T4, 0x8030).to_be_bytes());
    assert_eq!(
        &rdram[0x30_0000..0x30_0004],
        &0x42u32.to_be_bytes(),
        "the routine the DMA loaded ran"
    );
}

/// The boot code at `0x80001000` (an SP DMA of the 16-byte routine at
/// RDRAM `0x1800` to IMEM 0, a wait for it, the RSP's start, a wait for its
/// halt, then DMEM word 0 copied to `0x80300000`, a loop) and the routine,
/// which stores `0x1234` at DMEM 0 and breaks.
fn rsp_rom() -> Vec<u8> {
    rsp_rom_with(&[ori(1, 0, 0x1234), sw(1, 0, 0), 0x0000_000D, NOP])
}

fn rsp_rom_with(ucode: &[u32]) -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let boot = [
        lui(T0, 0xA404),
        ori(T1, 0, 0x1000),
        sw(T1, 0, T0),
        ori(T1, 0, 0x1800),
        sw(T1, 4, T0),
        ori(T1, 0, u16::try_from(ucode.len() * 4 - 1).expect("fits")),
        sw(T1, 8, T0),
        lw(T2, 0x18, T0),
        bne(T2, 0, -2),
        NOP,
        ori(T1, 0, 0x5),
        sw(T1, 0x10, T0),
        lw(T2, 0x10, T0),
        andi(T2, T2, 1),
        beq(T2, 0, -3),
        NOP,
        lui(T4, 0xA400),
        lw(T5, 0, T4),
        lui(T6, 0x8030),
        sw(T5, 0, T6),
        bne(0, T0, -1),
        NOP,
    ];

    for (k, w) in boot.iter().enumerate() {
        rom[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom[0x1058..0x3000].fill(0);
    for (k, w) in ucode.iter().enumerate() {
        rom[0x1800 + 4 * k..0x1804 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom
}

#[test]
fn rsp_dpc_clock_distinguishes_independent_sll_from_a_load_consumer() {
    let clock = |dst| i(0x10, 0, dst, 12 << 11);
    let sll = |src: u32| (src << 16) | (T2 << 11) | (5 << 6);
    let mut code = vec![ori(T4, 0, 0x1234), sw(T4, 0, 0), ori(T4, 0, 0x2468), NOP];
    for (probe, body) in [
        &[sll(T4)][..],
        &[lw(T1, 0, 0), sll(T4)][..],
        &[lw(T1, 0, 0), sll(T1)][..],
    ]
    .into_iter()
    .enumerate()
    {
        let at = u16::try_from(4 + 8 * probe).expect("fits");
        code.push(clock(S0));
        code.extend([NOP; 4]);
        code.extend(body);
        code.extend([NOP; 4]);
        code.push(clock(S1));
        code.extend([
            (S1 << 21) | (S0 << 16) | (S2 << 11) | 0x23,
            sw(S2, at, 0),
            sw(T2, at + 4, 0),
        ]);
    }
    code.extend([0xD, NOP]);
    let Some((root, err)) = build_and_run("e2e-n64-rsp-interlock", &rsp_rom_with(&code)) else {
        return;
    };
    let stats = err
        .lines()
        .find(|line| line.starts_with("relift-n64: rsp "));
    let stats = stats.unwrap_or_else(|| panic!("missing RSP stats: {err}"));
    assert!(
        stats.contains("breaks 1,") && stats.contains("misses 0,"),
        "{stats}"
    );
    let binds = stats
        .split_once(" binds ")
        .and_then(|(_, tail)| tail.split_once(','))
        .and_then(|(count, _)| count.parse::<u64>().ok());
    assert!(binds.is_some_and(|count| count > 0), "{stats}");
    let ram = std::fs::read(root.join("dump.dmem")).expect("the DMEM dump");
    let word = |at: usize| u32::from_be_bytes(ram[at..at + 4].try_into().expect("word"));
    let cycles = |at| word(at).wrapping_sub(9) & 0xFF_FFFF;
    assert_eq!([word(8), word(16), word(24)], [0x48D00, 0x48D00, 0x24680]);
    assert_eq!(cycles(4), 1, "unpaired SLL calibration");
    assert_eq!(cycles(12), 2, "independent LW and SLL");
    assert_eq!(cycles(20), 4, "two-cycle LW-to-SLL stall");
}

#[test]
fn rsp_dpc_clock_distinguishes_published_dependency_rules() {
    let clock = |dst| i(0x10, 0, dst, 12 << 11);
    let v = |op: u32, vd: u32, vs: u32, vt: u32, e: u32| {
        (0x25 << 25) | (e << 21) | (vt << 16) | (vs << 11) | (vd << 6) | op
    };
    let mtc2 = (0x12 << 26) | (4 << 21) | (T4 << 16) | (4 << 11) | (2 << 7);
    let tail = v(0x28, 20, 30, 31, 0);
    let probes: &[&[u32]] = &[
        &[lw(T1, 0, 0), NOP, NOP, sw(T4, 48, 0)],
        &[lw(T1, 0, 0), NOP, sw(T4, 48, 0), NOP],
        &[mtc2, v(0x30, 1, 12, 2, 7), tail],
        &[mtc2, v(0x30, 1, 4, 2, 7), tail],
        &[v(0x28, 4, 30, 31, 0), v(0x28, 6, 5, 31, 0), tail],
        &[v(0x28, 4, 30, 31, 0), v(0x28, 6, 4, 31, 0), tail],
    ];
    let mut code = vec![ori(T4, 0, 0x5961)];
    for (probe, body) in probes.iter().enumerate() {
        code.push(clock(S0));
        code.extend([NOP; 4]);
        code.extend(*body);
        code.extend([NOP; 4]);
        code.push(clock(S1));
        code.extend([
            (S1 << 21) | (S0 << 16) | (S2 << 11) | 0x23,
            sw(S2, u16::try_from(4 + probe * 4).unwrap(), 0),
        ]);
    }
    code.extend([0xD, NOP]);
    let Some((root, err)) = build_and_run("e2e-n64-rsp-dependencies", &rsp_rom_with(&code)) else {
        return;
    };
    let stats = err
        .lines()
        .find(|line| line.starts_with("relift-n64: rsp "))
        .unwrap_or_else(|| panic!("missing RSP stats: {err}"));
    assert!(
        stats.contains("breaks 1,") && stats.contains("misses 0,"),
        "{stats}"
    );
    let ram = std::fs::read(root.join("dump.dmem")).expect("the DMEM dump");
    let word = |at: usize| u32::from_be_bytes(ram[at..at + 4].try_into().unwrap());
    assert_eq!(word(48), 0x5961, "the timed stores ran");
    let delta = |a, b| word(a).wrapping_sub(word(b)) & 0xFF_FFFF;
    assert_eq!(delta(8, 4), 1, "load/store at a two-cycle separation");
    assert_eq!(delta(16, 12), 1, "VRCP e4 falsely conflicts; e12 does not");
    assert_eq!(delta(24, 20), 3, "vector results take four cycles");
}

#[test]
fn rsp_single_step_splits_the_branch_from_its_delay_slot() {
    let mut rom = rsp_rom();
    let ucode = [
        ori(1, 0, 0x1234),
        jal(16),
        sw(1, 0, 0),
        0xD,
        sw(RA, 4, 0),
        0x4002_3800,
        sw(2, 8, 0),
        0xD,
    ];
    let mut boot = vec![
        lui(T0, 0xA404),
        ori(T1, 0, 0x1000),
        sw(T1, 0, T0),
        ori(T1, 0, 0x1800),
        sw(T1, 4, T0),
        ori(T1, 0, 31),
        sw(T1, 8, T0),
        lw(T2, 0x18, T0),
        bne(T2, 0, -2),
        NOP,
        lui(T3, 0xA408),
        lui(T4, 0xA400),
        lui(T6, 0xA030),
        sw(0, 0, T4),
        ori(T1, 0, 0x45),
    ];
    for k in 0..7 {
        boot.extend([
            sw(T1, 0x10, T0),
            lw(T2, 0x10, T0),
            andi(T5, T2, 1),
            beq(T5, 0, -3),
            NOP,
            lw(T5, 0, T3),
            sw(T5, 12 * k, T6),
            lw(T5, 0, T4),
            sw(T5, 12 * k + 4, T6),
            sw(T2, 12 * k + 8, T6),
        ]);
    }
    boot.extend([bne(0, T0, -1), NOP]);
    for (k, w) in boot.iter().enumerate() {
        rom[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    for (k, w) in ucode.iter().enumerate() {
        rom[0x1800 + 4 * k..0x1804 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    let Some((root, err)) = build_and_run("e2e-n64-rsp-step", &rom) else {
        return;
    };
    assert!(err.contains("rsp interpreted 0,"), "{err}");
    let ram = std::fs::read(root.join("dump.rdram")).unwrap();
    let word = |a: usize| u32::from_be_bytes(ram[a..a + 4].try_into().unwrap());
    for (k, pc) in [4, 8, 16, 20, 24, 28, 32].into_iter().enumerate() {
        let a = 0x30_0000 + 12 * k;
        assert_eq!(word(a), pc, "PC after step {k}");
        assert_eq!(word(a + 4), if k < 2 { 0 } else { 0x1234 });
        assert_eq!(word(a + 8) & 0x23, if k == 6 { 0x23 } else { 0x21 });
    }
    let dmem = std::fs::read(root.join("dump.dmem")).unwrap();
    assert_eq!(&dmem[4..8], &12u32.to_be_bytes());
    assert_eq!(&dmem[8..12], &6u32.to_be_bytes());
}

#[test]
fn microcode_loaded_by_sp_dma_runs_lifted_on_the_rsp() {
    let Some((root, err)) = build_and_run("e2e-n64-rsp", &rsp_rom()) else {
        return;
    };
    assert!(
        err.contains("rsp interpreted 0,")
            && err.contains("breaks 1,")
            && err.contains("misses 0, dp")
            && err.contains("sp dmas 1,"),
        "{err}"
    );
    let dmem = std::fs::read(root.join("dump.dmem")).expect("the DMEM dump");
    assert_eq!(&dmem[0..4], &0x1234u32.to_be_bytes());
    let rdram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    assert_eq!(
        &rdram[0x30_0000..0x30_0004],
        &0x1234u32.to_be_bytes(),
        "the CPU read what the RSP stored"
    );
}

/// The display list of [`vi_rom`]: a 320 by 240 RGBA5551 color image at
/// `0x300000`, the scissor around it, fill mode, the whole image filled
/// dark blue, a red and then a green rectangle, a full sync.
const VI_DL: [u32; 20] = [
    0xFF10_013F,
    0x0030_0000,
    0xED00_0000,
    0x0050_03C0,
    0xEF30_0000,
    0x0000_0000,
    0xF700_0000,
    0x0843_0843,
    0xF64F_C3BC,
    0x0000_0000,
    0xF700_0000,
    0xF801_F801,
    0xF647_C35C,
    0x0008_0060,
    0xF700_0000,
    0x07C1_07C1,
    0xF61F_C1BC,
    0x0010_00C0,
    0xE900_0000,
    0x0000_0000,
];

/// The VI registers of [`vi_rom`], in order from VI_CONTROL: 16-bit color
/// with the console's filters, origin `0x300000`, NTSC timing.
const VI_REGS: [u32; 14] = [
    0x0000_3002,
    0x0030_0000,
    320,
    0x200,
    0,
    0x03E5_2239,
    0x20D,
    0xC15,
    0x0C15_0C15,
    0x006C_02EC,
    0x0025_01FF,
    0x000E_0204,
    0x200,
    0x400,
];

/// A ROM that draws with the RDP and shows it through VI: boot code at
/// `0x80001000` that stores [`VI_DL`] at `0x280000` through KSEG1, runs it
/// from RDRAM, sets [`VI_REGS`] and loops; and, in the boot code area, a
/// stand-in boot (a PI DMA of the first MiB to `0x1000` and a jump there)
/// for a reference emulator that starts the cartridge's own boot code.
fn vi_rom() -> Vec<u8> {
    vi_rom_with(&VI_DL, false)
}

fn vi_rom_with(dl: &[u32], snapshot_dp: bool) -> Vec<u8> {
    vi_rom_with_texels(dl, snapshot_dp, &[])
}

fn vi_rom_with_texels(dl: &[u32], snapshot_dp: bool, texels: &[(u16, u32)]) -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let stand_in = [
        lui(T0, 0xA460),
        ori(T1, 0, 0x1000),
        sw(T1, 0, T0),
        lui(T1, 0x1000),
        ori(T1, T1, 0x1000),
        sw(T1, 4, T0),
        lui(T1, 0x000F),
        ori(T1, T1, 0xFFFF),
        sw(T1, 0xC, T0),
        lw(T2, 0x10, T0),
        andi(T2, T2, 1),
        bne(T2, 0, -3),
        NOP,
        lui(T4, 0x8000),
        ori(T4, T4, 0x1000),
        T4 << 21 | 8,
        NOP,
    ];
    let mut boot = vec![];
    if !texels.is_empty() {
        boot.push(lui(T0, 0xA001));
        for &(offset, word) in texels {
            boot.extend([
                lui(T1, (word >> 16) as u16),
                ori(T1, T1, word as u16),
                sw(T1, offset, T0),
            ]);
        }
    }
    boot.push(lui(T0, 0xA028));
    for (k, w) in dl.iter().enumerate() {
        let off = u16::try_from(4 * k).expect("fits");
        boot.extend([
            lui(T1, (w >> 16) as u16),
            ori(T1, T1, *w as u16),
            sw(T1, off, T0),
        ]);
    }
    if snapshot_dp {
        boot.extend([lui(T0, 0xA430), ori(T1, 0, 0x0800), sw(T1, 0, T0)]);
    }
    let end = 0x28_0000 + 4 * u32::try_from(dl.len()).expect("fits");
    boot.extend([
        lui(T0, 0xA410),
        ori(T1, 0, 1),
        sw(T1, 0xC, T0),
        lui(T1, 0x0028),
        sw(T1, 0, T0),
        lui(T1, (end >> 16) as u16),
        ori(T1, T1, end as u16),
        sw(T1, 4, T0),
    ]);
    if snapshot_dp {
        boot.extend([
            lw(T1, 0xC, T0),
            lui(T2, 0xA034),
            sw(T1, 0, T2),
            lui(T0, 0xA430),
            lw(T1, 8, T0),
            sw(T1, 4, T2),
            ori(T1, 0, 0x539C),
            sw(T1, 8, T2),
        ]);
    }
    boot.push(lui(T0, 0xA440));
    for (k, w) in VI_REGS.iter().enumerate() {
        let off = u16::try_from(4 * k).expect("fits");
        boot.extend([
            lui(T1, (w >> 16) as u16),
            ori(T1, T1, *w as u16),
            sw(T1, off, T0),
        ]);
    }
    boot.extend([bne(0, T0, -1), NOP]);
    for (k, w) in stand_in.iter().enumerate() {
        rom[0x40 + 4 * k..0x44 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    let code = 0x1000 + 4 * boot.len();
    for (k, w) in boot.iter().enumerate() {
        rom[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom[code..0x2000].fill(0);
    rom
}

/// The hash (FNV-1a over the RGB bytes, as `--frames` prints it) of the
/// 640 by 240 picture ares (commit
/// `0b928930af4cc59ed99e942996f0d3c815379388`, parallel-rdp with its default
/// options, the boot through the stand-in) scans out of [`vi_rom`] at frame
/// 60, when the picture has long been still.
const VI_ARES: &str = "640x240 hash 88f2675215d3ff3d";

#[test]
fn the_rdp_and_vi_draw_the_picture_ares_draws() {
    let Some((_root, host)) = build("e2e-n64-vi", &vi_rom(), &[]) else {
        return;
    };
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--no-audio", "--frames", "40", "--stats"])
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{err}");
    if err.contains("the RDP draws nothing") {
        assert!(
            std::env::var_os("RELIFT_VK_REQUIRE").is_none(),
            "RELIFT_VK_REQUIRE is set but parallel-rdp did not start: {err}"
        );
        relift_build::skip_test(&format!("no Vulkan device for parallel-rdp ({err})"));
        return;
    }
    assert!(err.contains("misses 0"), "{err}");
    assert!(stdout.contains(VI_ARES), "{stdout}{err}");
}

/// With no detail or sharpening and maximum tile level zero, LODFrac is
/// saturated. The first rectangle uses unmultiplied primitive red; the
/// second multiplies that red by LODFrac, without enabling LOD tile selection.
#[test]
fn rdp_one_cycle_combiner_reads_lod_fraction() {
    let dl = [
        0xFF10_013F,
        0x0030_0000,
        0xED00_0000,
        0x0050_03C0,
        0xEF00_00F0,
        0,
        0xFA00_0000,
        0xFF00_00FF,
        0xFC00_0010,
        0x081C_00FB,
        0xE402_0020,
        0,
        0,
        0x0400_0400,
        0xE700_0000,
        0,
        0xFC00_006D,
        0x081C_01FB,
        0xE406_0020,
        0x0004_0000,
        0,
        0x0400_0400,
        0xE900_0000,
        0,
    ];
    let Some(rdram) = rdp_readback("e2e-n64-rdp-lod", &vi_rom_with(&dl, false)) else {
        return;
    };
    assert_eq!(rdp_pixel(&rdram, 4), 0xF801, "primitive-color control");
    assert_eq!(
        rdp_pixel(&rdram, 20),
        0xF801,
        "one-cycle LODFrac at the last tile"
    );
}

/// DETAIL and TexLOD select the next tile when copy-mode batch derivatives
/// indicate minification, even when the primitive has a maximum level of zero.
#[test]
fn rdp_copy_lod_selects_the_detail_tile() {
    let dl: Vec<u32> = [
        [0xFF10_013F, 0x0030_0000],
        [0xED00_0000, 0x0050_03C0],
        [0xFD10_0007, 0x0001_1000],
        [0xF510_0400, 0],
        [0xF400_0000, 0x0001_C000],
        [0xE600_0000, 0],
        [0xFD10_0007, 0x0001_1100],
        [0xF510_0402, 0x0100_0000],
        [0xF400_0000, 0x0101_C000],
        [0xE600_0000, 0],
        [0xEF20_00F0, 0],
        [0xE400_C008, 0],
        [0, 0x1000_0000],
        [0xE402_C008, 0x0102_0000],
        [0, 0x1000_0000],
        [0xE700_0000, 0],
        [0xEF25_00F0, 0],
        [0xE401_C008, 0x0001_0000],
        [0, 0x1000_0000],
        [0xE900_0000, 0],
    ]
    .into_iter()
    .flatten()
    .collect();
    let texels: Vec<_> = (0..16)
        .step_by(4)
        .flat_map(|k| [(0x1000 + k, 0xF801_F801), (0x1100 + k, 0x07C1_07C1)])
        .collect();
    let rom = vi_rom_with_texels(&dl, false, &texels);
    let Some(rdram) = rdp_readback("e2e-n64-rdp-copy-lod", &rom) else {
        return;
    };
    assert_eq!(rdp_pixel(&rdram, 0), 0xF801, "base tile control");
    assert_eq!(rdp_pixel(&rdram, 8), 0x07C1, "detail tile control");
    assert_eq!(
        rdp_pixel(&rdram, 4),
        0x07C1,
        "copy TexLOD selected the detail tile"
    );
}

/// N64brew's copy pipeline rule uses Blend Color alpha for an 8-bit color
/// image with dithering disabled. Equality passes; rejected bytes stay put.
#[test]
fn rdp_copy_compares_eight_bit_pixels_with_blend_alpha() {
    let dl: Vec<u32> = [
        [0xFF88_013F, 0x0030_0000],
        [0xED00_0000, 0x0050_03C0],
        [0xEF30_0000, 0],
        [0xF700_0000, 0x1111_1111],
        [0xF603_C008, 0],
        [0xE700_0000, 0],
        [0xFD88_0007, 0x0001_1000],
        [0xF588_0200, 0],
        [0xF400_0000, 0x0001_C000],
        [0xE600_0000, 0],
        [0xEF20_00F0, 0],
        [0xE401_C008, 0],
        [0, 0x1000_0000],
        [0xE700_0000, 0],
        [0xF900_0000, 0x80],
        [0xEF20_00F0, 1],
        [0xE403_C008, 0x0002_0000],
        [0, 0x1000_0000],
        [0xE900_0000, 0],
    ]
    .into_iter()
    .flatten()
    .collect();
    let rom = vi_rom_with_texels(&dl, false, &[(0x1000, 0x407F_80C0), (0x1004, 0xFFFF_0000)]);
    let Some(rdram) = rdp_readback("e2e-n64-rdp-copy-alpha", &rom) else {
        return;
    };
    let row = 0x30_0000 + 320;
    assert_eq!(&rdram[row..row + 4], &[0x40, 0x7F, 0x80, 0xC0]);
    assert_eq!(&rdram[row + 8..row + 12], &[0x11, 0x11, 0x80, 0xC0]);
}

fn rdp_pixel(rdram: &[u8], x: usize) -> u16 {
    let at = 0x30_0000 + 320 * 2 + 2 * x;
    u16::from_be_bytes(rdram[at..at + 2].try_into().expect("pixel"))
}

fn rdp_readback(name: &str, rom: &[u8]) -> Option<Vec<u8>> {
    let (root, host) = build(name, rom, &[])?;
    let dump = root.join("rdp");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--no-audio", "--frames", "3", "--dump"])
        .arg(&dump)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    if err.contains("the RDP draws nothing") {
        assert!(std::env::var_os("RELIFT_VK_REQUIRE").is_none(), "{err}");
        relift_build::skip_test(&format!("no Vulkan device for parallel-rdp ({err})"));
        return None;
    }
    Some(std::fs::read(dump.with_extension("rdram")).expect("the RDRAM dump"))
}

#[test]
fn the_rdp_worker_reports_a_fault_and_suppresses_the_guest_sync_irq() {
    let mut dl = VI_DL;
    dl[5] = 0x10;
    check_rdp_worker_sync(
        "e2e-n64-rdp-fault",
        &dl,
        Some("Attempted to use Fill mode with depth test."),
    );
}

#[test]
fn rdp_four_bit_fill_suppresses_sync_full_but_sixteen_bit_fill_completes() {
    check_rdp_worker_sync("e2e-n64-rdp-16bpp-fill", &VI_DL, None);
    let mut dl = VI_DL;
    dl[0] &= !(3 << 19);
    check_rdp_worker_sync(
        "e2e-n64-rdp-4bpp-fill",
        &dl,
        Some("Attempted to use Fill mode on 4bpp surface."),
    );
}

fn check_rdp_worker_sync(name: &str, dl: &[u32], fault: Option<&str>) {
    let Some((root, host)) = build(name, &vi_rom_with(dl, true), &[]) else {
        return;
    };
    let dump = root.join("fault").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--no-audio", "--frames", "3", "--dump", &dump])
        .env("PARALLEL_RDP_SINGLE_THREADED_COMMAND", "0")
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    if err.contains("the RDP draws nothing") {
        assert!(std::env::var_os("RELIFT_VK_REQUIRE").is_none(), "{err}");
        relift_build::skip_test(&format!("no Vulkan device for parallel-rdp ({err})"));
        return;
    }
    let rdram = std::fs::read(root.join("fault.rdram")).expect("the RDRAM dump");
    let word = |a: usize| u32::from_be_bytes(rdram[a..a + 4].try_into().expect("word"));
    assert_eq!(word(0x34_0008), 0x539C, "guest reached the fault check");
    if let Some(fault) = fault {
        assert_eq!(err.matches(fault).count(), 1, "first RDP fault: {err}");
        assert_eq!(word(0x34_0000) & 0x22, 0x22, "RDP froze: {err}");
        assert_eq!(word(0x34_0004) & 0x20, 0, "DP IRQ stayed low");
    } else {
        assert_eq!(word(0x34_0000) & 0x02, 0, "valid FILL did not freeze");
        assert_eq!(word(0x34_0004) & 0x20, 0x20, "valid SyncFull raised DP IRQ");
        assert_eq!(rdp_pixel(&rdram, 4), 0x0843, "valid FILL drew the pixel");
    }
}

/// A disk-only title whose boot code stores `0x42` at `0x80300000` and
/// spins: imported, built and run headless; the store shows in RDRAM.
#[test]
fn a_disk_only_title_imports_builds_and_boots() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let words = [
        lui(T4, 0x8030),
        ori(T5, 0, 0x42),
        sw(T5, 0, T4),
        NOP,
        bne(0, T4, -1),
        NOP,
    ];
    let boot: Vec<u8> = words.iter().flat_map(|w| w.to_be_bytes()).collect();
    let disk = synth::disk(0, 0x8000_1000, &boot);
    let root = tiny::scratch("e2e-n64-disk");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("title.ndd");
    relift_cache::write_if_changed(&image, &disk).expect("the disk is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("disk_sha256"), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    let dump = root.join("dump").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "3", "--dump", &dump])
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let rdram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    assert_eq!(&rdram[0x30_0000..0x30_0004], &0x42u32.to_be_bytes());
}

const DD_LOAD: u32 = 0x8010_0000;
const DD_FAR: u32 = 0x8020_0000;
const DD_FAR_LBA: u32 = 30;

/// A chain of `n` functions linked at `base`, each with a frame, filler and
/// a call to the next; the last one only returns. The first stores `value`
/// at `0x80300000 + mark`. The filler length follows a pseudo-random
/// sequence, so no spacing between starts outvotes the link address.
fn dd_overlay_marking(base: u32, n: usize, value: u16, mark: u16) -> Vec<u32> {
    let fill = |k: usize| ((k * k * 7 + k * 3 + 5) % 13) as u32;
    let mut starts = Vec::new();
    let mut at = 0u32;
    for k in 0..n {
        starts.push(base + at);
        at += 4 * (7 + fill(k));
    }
    let mut out = Vec::new();
    for k in 0..n {
        out.extend([addiu(SP, SP, -24), i(0x2B, SP, RA, 20)]);
        if k == 0 {
            out.extend([lui(T4, 0x8030), ori(T5, 0, value), sw(T5, mark, T4)]);
            out.extend((3..fill(k)).map(|f| addiu(T0, T0, f as i16 + 1)));
        } else {
            out.extend((0..fill(k)).map(|f| addiu(T0, T0, f as i16 + 1)));
        }
        let call = if k + 1 < n { jal(starts[k + 1]) } else { NOP };
        out.extend([call, NOP, i(0x23, SP, RA, 20), jr(RA), addiu(SP, SP, 24)]);
    }
    out
}

/// A drive command: the data word, the command, a wait for the MECHA
/// interrupt flag and its acknowledgement; `S0` holds `0xA5000000`.
fn dd_command(command: u16, data: u16) -> Vec<u32> {
    vec![
        lui(T0, data),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x500, S0),
        lui(T0, command),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x508, S0),
        lw(T1, 0x508, S0),
        lui(T2, 0x0200),
        and(T1, T1, T2),
        beq(T1, 0, -4),
        NOP,
        lui(T0, 0x0100),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x510, S0),
    ]
}

/// A cartridge that reads the whole block of disk LBA 30 through the 64DD's
/// data buffer, sector by sector with a PI DMA each, to `0x80200000` and
/// calls it there.
fn dd_rom() -> Vec<u8> {
    dd_rom_reading(1)
}

/// The boot code of [`dd_rom`]'s read of LBA 30 and the call of it.
fn dd_read_block() -> Vec<u32> {
    let mut boot = dd_command(0x0B, 0);
    boot.extend(dd_command(0x01, 15));
    boot.extend([
        lui(T0, 0x00E7),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x528, S0),
        lui(T0, 0x59E7),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x52C, S0),
        lui(T0, 0x1000),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x510, S0),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(0, 0x510, S0),
        lui(T0, 0xC05A),
        lw(T3, 0x10, S1),
        andi(T3, T3, 3),
        bne(T3, 0, -3),
        NOP,
        sw(T0, 0x510, S0),
        ori(S3, 0, 85),
        lui(S2, 0x0020),
    ]);
    boot.extend([
        lw(T1, 0x508, S0),
        lui(T2, 0x0400),
        and(T1, T1, T2),
        beq(T1, 0, -4),
        NOP,
        sw(S2, 0, S1),
        lui(T0, 0x0500),
        ori(T0, T0, 0x0400),
        sw(T0, 4, S1),
        ori(T0, 0, 0xE7),
        sw(T0, 0xC, S1),
        lw(T2, 0x10, S1),
        andi(T2, T2, 1),
        bne(T2, 0, -3),
        NOP,
        addiu(S2, S2, 0xE8),
        addiu(S3, S3, -1),
        bne(S3, 0, -18),
        NOP,
    ]);
    boot.extend([jal(DD_FAR), NOP]);
    boot
}

/// A cartridge that reads LBA 30 and calls it `reads` times; between two
/// reads it waits for the drive to report no disk and then a disk (the
/// swap).
fn dd_rom_reading(reads: usize) -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        entry: 0x8000_1000,
        ..synth::Spec::default()
    });
    let mut boot = vec![lui(S0, 0xA500), lui(S1, 0xA460), lui(SP, 0x8018)];
    for k in 0..reads {
        if k > 0 {
            boot.extend([
                lw(T1, 0x508, S0),
                lui(T2, 0x0100),
                and(T1, T1, T2),
                bne(T1, 0, -4),
                NOP,
                lw(T1, 0x508, S0),
                lui(T2, 0x0100),
                and(T1, T1, T2),
                beq(T1, 0, -4),
                NOP,
            ]);
        }
        boot.extend(dd_read_block());
    }
    boot.extend([beq(0, 0, -1), NOP]);
    rom[0x1000..0x2000].fill(0);
    for (k, w) in boot.iter().enumerate() {
        rom[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    rom
}

/// A disk whose boot LBA holds a return and whose LBA 30 holds the chain of
/// functions linked at [`DD_FAR`], which nothing on the cartridge or the
/// boot calls: only a read of the disk brings them in.
fn dd_disk() -> Vec<u8> {
    dd_disk_marking(0x42, 0)
}

/// [`dd_disk`] whose far code stores `value` at `0x80300000 + at_off`.
fn dd_disk_marking(value: u16, at_off: u16) -> Vec<u8> {
    use relift_n64_formats::disk::lba_size;
    let boot: Vec<u8> = [jr(RA), NOP].iter().flat_map(|w| w.to_be_bytes()).collect();
    let mut ndd = synth::disk(0, DD_LOAD, &boot);
    let far: Vec<u8> = dd_overlay_marking(DD_FAR, 24, value, at_off)
        .iter()
        .flat_map(|w| w.to_be_bytes())
        .collect();
    let at: usize = (0..DD_FAR_LBA).map(|l| lba_size(0, l) as usize).sum();
    let end = at + lba_size(0, DD_FAR_LBA) as usize;
    ndd[at..end].fill(0);
    ndd[at..at + far.len()].copy_from_slice(&far);
    ndd
}

/// A cartridge reads disk code through the drive's data buffer into RDRAM
/// and calls it: the code the analysis found on the disk binds by its hash
/// when the DMA lands it, runs lifted, and the run misses no code.
#[test]
fn a_cartridge_runs_disk_code_it_reads_through_the_drive() {
    let Some((root, host)) = build_with_disk("e2e-n64-cart-disk", &dd_rom(), Some(&dd_disk()), &[])
    else {
        return;
    };
    let dump = root.join("dump").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "300", "--stats", "--dump", &dump])
        .output()
        .expect("the program runs");
    let text = format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(out.status.success(), "{text}");
    assert!(text.contains("misses 0"), "{text}");
    assert!(text.contains("interpreted 0,"), "{text}");
    let rdram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    assert_eq!(
        &rdram[0x30_0000..0x30_0004],
        &0x42u32.to_be_bytes(),
        "{text}"
    );
}

/// A cartridge with two disks reads disk code from the first, a scripted
/// swap takes the disk out and puts the second in, and the cartridge reads
/// and calls different code from the second: both disks' code was lifted
/// ahead of time, nothing is interpreted and no code is missed.
#[test]
fn a_cartridge_swaps_disks_and_runs_code_from_each() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-n64-disk-swap");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("rom.z64");
    relift_cache::write_if_changed(&image, &dd_rom_reading(2)).expect("the ROM is writable");
    let first = root.join("one.ndd");
    relift_cache::write_if_changed(&first, &dd_disk()).expect("the disk is writable");
    let second = root.join("two.ndd");
    let second_bytes = dd_disk_marking(0x43, 4);
    relift_cache::write_if_changed(&second, &second_bytes).expect("the disk is writable");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
            "--disk",
            &first.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let pin: String = relift_stage::sha256(
        &relift_n64_formats::Disk::parse(&second_bytes)
            .expect("the disk parses")
            .physical,
    )
    .iter()
    .map(|b| format!("{b:02x}"))
    .collect();
    let toml_path = project.join("relift.toml");
    let toml = std::fs::read_to_string(&toml_path).expect("relift.toml");
    let toml = toml.replace(
        "[game]\n",
        &format!(
            "[game]\ndisks = [{{ path = \"{}\", sha256 = \"{pin}\" }}]\n",
            second.display()
        ),
    );
    relift_cache::write_if_changed(&toml_path, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    let run = |swap: Option<&str>| {
        let dump = root.join("dump").display().to_string();
        let save = root.join("save").display().to_string();
        let mut args = vec![
            "--headless",
            "--frames",
            "900",
            "--stats",
            "--dump",
            &dump,
            "--save",
            &save,
        ];
        if let Some(swap) = swap {
            args.extend(["--disk-swap", swap]);
        }
        let out = relift_proc::command(host.join("sample"))
            .args(args)
            .output()
            .expect("the program runs");
        let text = format!(
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        assert!(out.status.success(), "{text}");
        (
            text,
            std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump"),
        )
    };
    let (text, rdram) = run(Some("400"));
    assert!(text.contains("misses 0"), "{text}");
    assert!(text.contains("interpreted 0,"), "{text}");
    assert_eq!(
        &rdram[0x30_0000..0x30_0004],
        &0x42u32.to_be_bytes(),
        "{text}"
    );
    assert_eq!(
        &rdram[0x30_0004..0x30_0008],
        &0x43u32.to_be_bytes(),
        "{text}"
    );
    let (text, rdram) = run(None);
    assert_eq!(
        &rdram[0x30_0000..0x30_0004],
        &0x42u32.to_be_bytes(),
        "{text}"
    );
    assert_eq!(&rdram[0x30_0004..0x30_0008], &[0u8; 4], "{text}");
}

/// The browser build of a cartridge with two disks runs in the launcher's own
/// run loop under Node, a swap to the second disk is asked for through the
/// program's `relift_swap_disk` export while it runs, the second disk's file
/// is read only after that, and the run exits cleanly with no missed code.
#[test]
fn a_wasi_cartridge_swaps_disks_through_the_launcher_run_loop() {
    if relift_build::find_tool("clang").is_none() || relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("clang or zig is not on PATH");
        return;
    }
    let Some(node) = relift_build::find_tool("node") else {
        relift_build::skip_test("node is not on PATH");
        return;
    };
    let root = tiny::scratch("e2e-n64-wasi-swap");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("rom.z64");
    relift_cache::write_if_changed(&image, &dd_rom_reading(2)).expect("the ROM is writable");
    let first_bytes = dd_disk();
    let first = root.join("one.ndd");
    relift_cache::write_if_changed(&first, &first_bytes).expect("the disk is writable");
    let second = root.join("two.ndd");
    let second_bytes = dd_disk_marking(0x43, 4);
    relift_cache::write_if_changed(&second, &second_bytes).expect("the disk is writable");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
            "--disk",
            &first.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let physical = |bytes: &[u8]| {
        relift_n64_formats::Disk::parse(bytes)
            .expect("the disk parses")
            .physical
    };
    let pin: String = relift_stage::sha256(&physical(&second_bytes))
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let toml_path = project.join("relift.toml");
    let toml = std::fs::read_to_string(&toml_path).expect("relift.toml");
    let toml = toml.replace(
        "[game]\n",
        &format!(
            "[game]\ndisks = [{{ path = \"{}\", sha256 = \"{pin}\" }}]\n",
            second.display()
        ),
    );
    relift_cache::write_if_changed(&toml_path, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "-j",
            "4",
            "build",
            "--target",
            "wasm32-wasip1",
        ],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    let wasm = project.join("program.wasm");
    assert!(wasm.is_file(), "{stderr}");
    let one = root.join("one.n64dd");
    let two = root.join("two.n64dd");
    relift_cache::write_if_changed(&one, &physical(&first_bytes)).expect("writable");
    relift_cache::write_if_changed(&two, &physical(&second_bytes)).expect("writable");
    let run = relift_proc::command(node)
        .arg("../runtime/host/wasm/tests/n64-swap.mjs")
        .arg(&wasm)
        .arg(&one)
        .arg(&two)
        .output()
        .expect("the launcher fixture runs");
    let stdout = String::from_utf8_lossy(&run.stdout);
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(run.status.success(), "{stdout}{stderr}");
    println!("{stdout}");
}

#[test]
fn a_cartridge_selects_its_next_disk_from_a_bundled_hook() {
    check_disk_selection(false);
}

#[test]
fn a_cartridge_offers_disk_selection_only_when_requested() {
    check_disk_selection(true);
}

fn check_disk_selection(menu: bool) {
    if relift_build::find_tool("clang").is_none() || relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("clang or zig is not on PATH");
        return;
    }
    let Some(node) = relift_build::find_tool("node") else {
        relift_build::skip_test("node is not on PATH");
        return;
    };
    let root = tiny::scratch(if menu {
        "e2e-n64-menu-swap"
    } else {
        "e2e-n64-hook-swap"
    });
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("rom.z64");
    relift_cache::write_if_changed(&image, &dd_rom_reading(2)).expect("the ROM is writable");
    let first_bytes = dd_disk();
    let first = root.join("one.ndd");
    relift_cache::write_if_changed(&first, &first_bytes).expect("the disk is writable");
    let second = root.join("two.ndd");
    let second_bytes = dd_disk_marking(0x43, 4);
    relift_cache::write_if_changed(&second, &second_bytes).expect("the disk is writable");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
            "--disk",
            &first.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let physical = |bytes: &[u8]| {
        relift_n64_formats::Disk::parse(bytes)
            .expect("the disk parses")
            .physical
    };
    let pin: String = relift_stage::sha256(&physical(&second_bytes))
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let toml_path = project.join("relift.toml");
    let toml = std::fs::read_to_string(&toml_path).expect("relift.toml");
    let toml = toml.replace(
        "[game]\n",
        &format!(
            "[game]\ndisks = [{{ path = \"{}\", sha256 = \"{pin}\" }}]\n",
            second.display()
        ),
    );
    let toml = if menu {
        toml.replace("[game]\n", "[game]\ndisk_menu = true\n")
    } else {
        toml
    };
    let site = 0x1000 + 4 * (3 + dd_read_block().len());
    let hook = r#"#include <relift/mod.h>
#include <relift/n64/run.h>
#include <relift/menu.h>
#include <string.h>
RL_HOOK(rdram, SITE) {
    static int once;
    if (once) {
        if (once == 1 && rl_dd_insert(1) == 0) {
            rl_put_u32(0x300008, 2);
            once = 2;
        }
        return;
    }
    once = 1;
    char title[32], rows[16][128];
    rl_menu_open(RL_MENU_PAUSE, false);
    uint32_t count = rl_menu_test_rows(title, sizeof title, rows, 16);
    if (!count || strcmp(title, "Paused")) return;
    if (USE_MENU) {
        if (count < 3 || strncmp(rows[2], "Change disk", 11)) return;
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        count = rl_menu_test_rows(title, sizeof title, rows, 16);
        if (count != 3 || strcmp(title, "Change disk") || strcmp(rows[1], "Disk 2")) return;
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        if (rl_menu_state() != RL_MENU_CLOSED) rl_put_u32(0x300008, 1);
        once = 2;
        return;
    }
    rl_menu_dismiss();
    for (uint32_t i = 0; i < count; i++)
        if (!strncmp(rows[i], "Change disk", 11)) return;
    if (rl_dd_insert(0) != -1 || rl_dd_insert(3) != -1 || rl_dd_insert(1) != 0) return;
    if (rl_dd_insert(2) != 1 || rl_dd_insert(2) != 0 || rl_dd_insert(1) != -2 || rl_dd_insert(3) != -1)
        rl_put_u32(0x300008, 1);
}
"#.replace("SITE", &format!("{site:#x}")).replace("USE_MENU", if menu { "1" } else { "0" });
    relift_cache::write_if_changed(&project.join("select.c"), hook.as_bytes()).expect("hook");
    let toml = format!(
        "{toml}\n[[mods.bundled]]\nname = \"selectdisk\"\nsource = \"select.c\"\ndefault = true\n"
    );
    relift_cache::write_if_changed(&toml_path, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let host = root.join("cache/projects/sample/build/host/sample");
    let staged = root.join("cache/projects/sample/import/disk2.n64dd");
    for (enabled, missing) in [(false, false), (true, false), (true, true)] {
        if menu && missing {
            continue;
        }
        if missing {
            std::fs::rename(&staged, root.join("absent.n64dd")).expect("withhold disk two");
        }
        let dump = root.join("dump");
        let mut cmd = relift_proc::command(&host);
        cmd.args(["--headless", "--frames", "900", "--stats", "--dump"])
            .arg(&dump);
        if !enabled {
            cmd.args(["--relift-set", "mod.selectdisk=false"]);
        }
        let out = cmd.output().expect("native cart");
        let text = format!(
            "{}{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        assert!(
            out.status.success() && text.contains("misses 0") && text.contains("interpreted 0,"),
            "{text}"
        );
        let mem = std::fs::read(dump.with_extension("rdram")).expect("RDRAM");
        if missing {
            std::fs::rename(root.join("absent.n64dd"), &staged).expect("restore disk two");
            assert!(text.contains("cannot open the disk"), "{text}");
        }
        let second = if enabled && !missing { 0x43 } else { 0 };
        let unchanged = if missing { 2 } else { 0 };
        assert_eq!(
            &mem[0x300000..0x30000c],
            &[0, 0, 0, 0x42, 0, 0, 0, second, 0, 0, 0, unchanged],
            "{text}"
        );
        println!(
            "native menu={menu} hook={enabled} missing={missing}: {:?}",
            &mem[0x300000..0x30000c]
        );
    }
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "-j",
            "4",
            "build",
            "--target",
            "wasm32-wasip1",
        ],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    let wasm = project.join("program.wasm");
    assert!(wasm.is_file(), "{stderr}");
    let one = root.join("one.n64dd");
    let two = root.join("two.n64dd");
    relift_cache::write_if_changed(&one, &physical(&first_bytes)).expect("writable");
    relift_cache::write_if_changed(&two, &physical(&second_bytes)).expect("writable");
    let run = relift_proc::command(node)
        .arg("../runtime/host/wasm/tests/n64-hook.mjs")
        .arg(&wasm)
        .arg(&one)
        .arg(&two)
        .output()
        .expect("the launcher fixture runs");
    let stdout = String::from_utf8_lossy(&run.stdout);
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(run.status.success(), "{stdout}{stderr}");
    println!("{stdout}");
}

/// A synthetic 64DD IPL image: boot code at `0x40` that loads `0x100` bytes
/// from `0x06001000` to `0x80100000` by PI DMA and jumps there, and a main
/// block at `0x1000` that stores `0x42` at `0x80300000` and spins.
fn synthetic_ipl() -> Vec<u8> {
    let boot = [
        lui(T0, 0xA460),
        lui(T1, 0x0010),
        sw(T1, 0, T0),
        lui(T1, 0x0600),
        ori(T1, T1, 0x1000),
        sw(T1, 4, T0),
        ori(T1, 0, 0xFF),
        sw(T1, 0xC, T0),
        lw(T2, 0x10, T0),
        andi(T2, T2, 1),
        bne(T2, 0, -3),
        NOP,
        lui(T3, 0x8010),
        jr(T3),
        NOP,
    ];
    let main = [
        lui(T4, 0x8030),
        ori(T5, 0, 0x42),
        sw(T5, 0, T4),
        NOP,
        bne(0, T4, -1),
        NOP,
    ];
    let mut ipl = vec![0u8; 0x2000];
    for (k, w) in boot.iter().enumerate() {
        ipl[0x40 + 4 * k..0x44 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    for (k, w) in main.iter().enumerate() {
        ipl[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    ipl
}

/// A disk-only title with a user-supplied IPL named in `relift.toml`: the
/// build lifts the IPL's boot code and main code, the program boots through
/// them (nothing interpreted, no missed code) and the main code's store
/// shows in RDRAM.
#[test]
fn a_disk_title_boots_through_the_users_ipl() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let disk = synth::disk(0, 0x8000_1000, &[0u8; 8]);
    let root = tiny::scratch("e2e-n64-ipl");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("title.ndd");
    relift_cache::write_if_changed(&image, &disk).expect("the disk is writable");
    let ipl_path = root.join("user.ipl");
    let ipl = synthetic_ipl();
    relift_cache::write_if_changed(&ipl_path, &ipl).expect("the IPL is writable");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml_path = project.join("relift.toml");
    let toml = std::fs::read_to_string(&toml_path).expect("relift.toml");
    assert!(!toml.contains("ipl = "), "{toml}");
    let pin: String = relift_stage::sha256(&ipl)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let toml = toml.replace(
        "[game]\n",
        &format!(
            "[game]\nipl = \"{}\"\nipl_sha256 = \"{pin}\"\n",
            ipl_path.display()
        ),
    );
    relift_cache::write_if_changed(&toml_path, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    let dump = root.join("dump").display().to_string();
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "3", "--stats", "--dump", &dump])
        .output()
        .expect("the program runs");
    let text = format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(out.status.success(), "{text}");
    let rdram = std::fs::read(root.join("dump.rdram")).expect("the RDRAM dump");
    assert_eq!(
        &rdram[0x30_0000..0x30_0004],
        &0x42u32.to_be_bytes(),
        "{text}"
    );
    assert_eq!(&rdram[0x10_0000..0x10_0004], &ipl[0x1000..0x1004], "{text}");
    assert!(
        text.contains("misses 0") || !text.contains("missed"),
        "{text}"
    );
}
