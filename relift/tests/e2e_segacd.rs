mod tiny;

use std::path::{Path, PathBuf};

fn emit_words(image: &mut [u8], address: usize, words: &[u16]) {
    for (target, word) in image[address..address + 2 * words.len()]
        .as_chunks_mut::<2>()
        .0
        .iter_mut()
        .zip(words)
    {
        target.copy_from_slice(&word.to_be_bytes());
    }
}

fn long_words(value: u32) -> [u16; 2] {
    [(value >> 16) as u16, value as u16]
}

const Z80_MARKER: u8 = 0xa7;

fn mode1_firmware(miss: bool) -> Vec<u8> {
    let mut rom = vec![0; 0x20000];
    emit_words(&mut rom, 0, &[0x00ff, 0xff00, 0, 0x0200]);
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001, 0x33fc, 0, 0xa1, 0x2002];
    for (offset, data) in [
        (0, &[0, 0x5e00, 0, 0x0200][..]),
        (
            0x200,
            &[
                0x31fc, 0x0380, 0x006a, 0x21fc, 0, 0x0300, 0x5f18, 0x4eb9, 2, 0x6100, 0x41f8,
                0x6000, 0x2248, 0xd3e8, 0x0018, 0xd2d1, 0x31fc, 0x4ef9, 0x5f28, 0x21c9, 0x5f2a,
                0x2278, 0x5f2a, 0x4e91, 0x60fe,
            ],
        ),
        (0x300, &[0x7002, 0x7201, 0x003c, 1, 0x4e75]),
        (0x380, &[0x4e73]),
        (0x5f16, &[0x4ef9, 0, 0x0300]),
    ] {
        for (index, word) in data.iter().enumerate() {
            main.extend([0x33fc, *word, 2, offset + 2 * index as u16]);
        }
    }
    main.extend([0x33fc, 0x0040, 0xa1, 0x2002]);
    let mut tail = vec![
        0x0c78, 0x0380, 0x006a, 0x66fe, 0x0c78, 0x0300, 0x5f1a, 0x66fe, 0x0c79, 0xa641, 2, 0x6130,
        0x66fe,
    ];
    tail.extend(if miss {
        &[0x4ef9, 7, 0xfff0][..]
    } else {
        &[0x4e75]
    });
    for (offset, data) in [(0x6100, tail.as_slice()), (0x6130, &[0xa641])] {
        for (index, word) in data.iter().enumerate() {
            main.extend([0x33fc, *word, 2, offset + 2 * index as u16]);
        }
    }
    main.extend([0x13fc, 1, 0xa1, 0x2001, 0x60fe]);
    emit_words(&mut rom, 0x200, &main);
    rom
}

#[test]
fn cartridge_boot_reaches_the_lifted_backup_ram_probe() {
    if relift_build::find_tool("python3").is_none() {
        relift_build::skip_test("python3 is required");
        return;
    }
    let root = tiny::scratch("e2e-segacd-mode1");
    let firmware = root.join("standin.bin");
    relift_cache::write_if_changed(&firmware, &mode1_firmware(false)).unwrap();
    let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/segacd/mode1_probe.py");
    let probe = |firmware: Option<&Path>| {
        relift_proc::command("python3")
            .arg(&script)
            .args(["--relift", env!("CARGO_BIN_EXE_relift")])
            .args(firmware)
            .output()
            .unwrap()
    };
    let missing = probe(None);
    assert_eq!(missing.status.code(), Some(2));
    assert_eq!(
        missing.stdout,
        b"buram.0x0000\tnot run\npass\t0\nfail\t0\nnot run\t1\n"
    );
    assert!(missing.stderr.is_empty());
    let reached = probe(Some(&firmware));
    assert_eq!(
        reached.stdout,
        b"buram.0x0000\tpass\npass\t1\nfail\t0\nnot run\t0\n"
    );
    assert!(reached.stderr.is_empty());
    assert!(reached.status.success());
    let misses = root.join("standin-miss.bin");
    relift_cache::write_if_changed(&misses, &mode1_firmware(true)).unwrap();
    let stopped = probe(Some(&misses));
    assert_eq!(stopped.status.code(), Some(2));
    assert!(stopped.stderr.is_empty());
    let output = std::str::from_utf8(&stopped.stdout).unwrap();
    assert!(output.contains("stop\tmissed code\n"), "{output}");
    assert!(
        output.contains(
            "target_placement\toutside upload\ntarget_recovered\tabsent\ntarget_analysis\tnothing\n"
        ),
        "{output}"
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum SubTableFixture {
    Idle(&'static [u16]),
    Complete,
    Command,
    UnknownCount,
    UnknownSource,
    FontMirror,
    Overwrite,
    MainOverwrite,
}

fn sub_built_call_table_firmware(case: SubTableFixture) -> Vec<u8> {
    let mut rom = vec![0; 0x20000];
    emit_words(&mut rom, 0, &[0x00ff, 0xff00, 0, 0x0200]);
    let mut init = vec![
        0x41f8, 0x6000, 0x2248, 0xd3e8, 0x0018, 0x2449, 0x47f8, 0x5f28,
    ];
    if case == SubTableFixture::Command {
        init.extend([0x7000, 0x3039, 0x00ff, 0x8012, 0x0c40, 3, 0x6702, 0x60fe]);
    } else if case == SubTableFixture::UnknownCount {
        init.extend([0x7000, 0x3039, 0x00ff, 0x8010, 0x5640]);
    } else {
        init.push(0x7003);
    }
    if case == SubTableFixture::FontMirror {
        init.extend([0x33fc, 0x1234, 0x00ff, 0x824e]);
    }
    if case == SubTableFixture::UnknownSource {
        init.extend([0x7200, 0x3238, 0x4010, 0xd4c1]);
    }
    if case == SubTableFixture::Complete {
        init.extend([
            0x33fc, 0x0080, 0x00ff, 0x8020, 0x33fc, 0x0055, 0x00ff, 0x2000,
        ]);
    }
    let entries = init.len() as i16;
    init.extend([0x284a, 0xd8d9, 0x36fc, 0x4ef9, 0x26cc, 0x51c8]);
    init.push((2 * (entries - init.len() as i16)) as u16);
    let call = [0x3039, 0x00ff, 0x8010, 0x41f8, 0x5f28, 0x4eb0, 0x0000];
    if case == SubTableFixture::MainOverwrite {
        init.extend([
            0x33fc, 0x8000, 0x00ff, 0x8020, 0x4a79, 0x00ff, 0x8010, 0x6af8,
        ]);
        init.extend([0x7000, 0x41f8, 0x5f28, 0x4eb0, 0]);
    } else {
        init.extend(call);
    }
    if case == SubTableFixture::Overwrite {
        init.extend([0x31fc, 0x6100, 0x5f2c]);
        init.extend(call);
    }
    init.push(0x60fe);
    if let SubTableFixture::Idle(body) = case {
        init = body.to_vec();
    }
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001, 0x33fc, 0, 0xa1, 0x2002];
    for (base, words) in [
        (0, &[0, 0x5e00, 0, 0x0200][..]),
        (0x0200, &init),
        (0x0300, &[0x7002, 0x7201, 0x003c, 1, 0x4e75]),
        (0x5f16, &[0x4ef9, 0, 0x0300]),
    ] {
        for (index, word) in words.iter().enumerate() {
            main.extend([0x33fc, *word, 2, base + 2 * index as u16]);
        }
    }
    main.extend([0x13fc, 1, 0xa1, 0x2001, 0x60fe]);
    emit_words(&mut rom, 0x200, &main);
    rom
}

#[test]
fn sega_cd_reaches_probe_through_sub_written_indirect_call_table() {
    check_sub_callback(SubTableFixture::Complete, "e2e-segacd-sub-table");
}

#[test]
fn sega_cd_builds_sub_table_from_pre_release_cartridge_command() {
    check_sub_callback(SubTableFixture::Command, "e2e-segacd-sub-command");
}

fn check_sub_callback(case: SubTableFixture, name: &str) {
    if relift_build::find_tool("python3").is_none() {
        relift_build::skip_test("python3 is required");
        return;
    }
    let root = tiny::scratch(name);
    let firmware = root.join("authored-table.bin");
    relift_cache::write_if_changed(&firmware, &sub_built_call_table_firmware(case)).unwrap();
    let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/segacd/mode1_probe.py");
    let mut command = relift_proc::command("python3");
    if case == SubTableFixture::Command {
        command.args([
            "-c",
            r#"
import importlib.util
import sys
spec = importlib.util.spec_from_file_location("probe", sys.argv[1])
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)
original = probe.cartridge

def cartridge():
    rom = original()
    release = probe.words(0x13fc, 1, 0xa1, 0x2001)
    assert rom.count(release) == 1
    write = probe.words(0x33fc, 3, 0xa1, 0x2012)
    return rom.replace(release, write + release)[:len(rom)]

probe.cartridge = cartridge
sys.argv = sys.argv[1:]
raise SystemExit(probe.main())
"#,
        ]);
    }
    let result = command
        .arg(script)
        .args(["--relift", env!("CARGO_BIN_EXE_relift")])
        .arg(firmware)
        .output()
        .unwrap();
    std::fs::remove_dir_all(root).unwrap();
    assert!(result.stderr.is_empty());
    let report = std::str::from_utf8(&result.stdout).unwrap();
    assert_eq!(report, "buram.0x0000\tpass\npass\t1\nfail\t0\nnot run\t0\n");
    assert_eq!(result.status.code(), Some(0));
}

#[test]
fn sega_cd_refuses_unproved_or_overwritten_sub_call_entries() {
    if relift_build::find_tool("python3").is_none() {
        relift_build::skip_test("python3 is required");
        return;
    }
    let root = tiny::scratch("e2e-segacd-sub-table-controls");
    let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/segacd/mode1_probe.py");
    for (i, case, classification) in [
        (0, SubTableFixture::UnknownCount, "unresolved"),
        (1, SubTableFixture::UnknownSource, "unresolved"),
        (2, SubTableFixture::Overwrite, "changed"),
        (3, SubTableFixture::MainOverwrite, "changed"),
        (4, SubTableFixture::FontMirror, "unresolved"),
    ] {
        let firmware = root.join(format!("authored-table-{i}.bin"));
        relift_cache::write_if_changed(&firmware, &sub_built_call_table_firmware(case)).unwrap();
        let mut command = relift_proc::command("python3");
        if case == SubTableFixture::MainOverwrite {
            command.args([
                "-c",
                r#"
import importlib.util
import sys
spec = importlib.util.spec_from_file_location("probe", sys.argv[1])
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)
original = probe.cartridge

def cartridge():
    rom = original()
    release = probe.words(0x33fc, 0, 0xa1, 0x2002, 0x13fc, 1, 0xa1, 0x2001)
    assert rom.count(release) == 1
    offset = rom.index(release) + len(release)
    write = probe.words(
        0x4a79, 0xa1, 0x2020, 0x6af8,
        0x13fc, 3, 0xa1, 0x2001,
        0x33fc, 0x4ef9, 0x42, 0x5f28,
        0x33fc, 0x6100, 0x42, 0x5f2c,
        0x13fc, 1, 0xa1, 0x2001,
        0x33fc, 0x8000, 0xa1, 0x2010,
        0x60fe,
    )
    rom[offset:offset + len(write)] = write
    return rom

probe.cartridge = cartridge
sys.argv = sys.argv[1:]
raise SystemExit(probe.main())
"#,
            ]);
        }
        let result = command
            .arg(&script)
            .args(["--relift", env!("CARGO_BIN_EXE_relift")])
            .arg(firmware)
            .output()
            .unwrap();
        let report = std::str::from_utf8(&result.stdout).unwrap();
        if matches!(
            case,
            SubTableFixture::Overwrite | SubTableFixture::MainOverwrite
        ) {
            assert!(
                matches!(result.status.code(), Some(1 | 2)),
                "case {i}: {report}"
            );
        } else {
            assert_eq!(result.status.code(), Some(2), "case {i}: {report}");
        }
        assert!(result.stderr.is_empty());
        assert!(
            report.contains(if case == SubTableFixture::MainOverwrite {
                "target_sub_area\tcall table\ntarget_writer\tMain and Sub CPUs\n"
            } else {
                "target_sub_area\tcall table\ntarget_writer\tSub CPU\n"
            }),
            "case {i}: {report}"
        );
        assert!(
            report.contains(&format!("table_stop\t{classification}\n")),
            "{report}"
        );
        assert!(report.contains("pass\t0\n"), "{report}");
        match case {
            SubTableFixture::FontMirror => {
                assert!(
                    report.contains("table_boundary\tunmodeled device write\n"),
                    "{report}"
                );
                assert!(report.contains("table_device\tfont\n"), "{report}");
                assert!(!report.contains("824e") && !report.contains("1234"));
            }
            SubTableFixture::UnknownCount => {
                assert!(
                    report.contains("table_boundary\thardware or external input\n"),
                    "{report}"
                );
            }
            SubTableFixture::UnknownSource => {
                assert!(
                    report.contains("table_boundary\tunknown PRG source\n"),
                    "{report}"
                );
            }
            _ => assert!(!report.contains("table_boundary"), "{report}"),
        }
        assert!(!report.contains("5f28"), "{report}");
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn sega_cd_distinguishes_frame_limit_from_sub_execution_state() {
    if relift_build::find_tool("python3").is_none() {
        relift_build::skip_test("python3 is required");
        return;
    }
    let root = tiny::scratch("e2e-segacd-release-only");
    let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/segacd/mode1_probe.py");
    for (n, body, sub) in [
        (0, &[0x60fe][..], "still running"),
        (
            1,
            &[0x4e72, 0x2700, 0x60fe][..],
            "STOP waiting for interrupt",
        ),
    ] {
        let firmware = root.join(format!("authored-release-{n}.bin"));
        relift_cache::write_if_changed(
            &firmware,
            &sub_built_call_table_firmware(SubTableFixture::Idle(body)),
        )
        .unwrap();
        let out = relift_proc::command("python3")
            .arg(&script)
            .args(["--relift", env!("CARGO_BIN_EXE_relift")])
            .arg(firmware)
            .output()
            .unwrap();
        assert_eq!(out.status.code(), Some(2));
        assert!(out.stderr.is_empty());
        let text = std::str::from_utf8(&out.stdout).unwrap();
        assert!(
            text.contains("progress\tSub released\nrun_end\tframe limit\n"),
            "{text}"
        );
        assert!(text.contains(&format!("sub_end\t{sub}\n")), "{text}");
        if n == 0 {
            assert!(
                text.contains("sub_bus_activity\treset range reads only; no flag access\n"),
                "{text}"
            );
        } else {
            assert!(!text.contains("activity\t"), "{text}");
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn sega_cd_labels_both_frame_limit_pollers_without_raw_values() {
    authored_poll_tail("stable", &[0x1039, 0x00ff, 0x800e, 0x67f8], true);
}

#[test]
fn sega_cd_leaves_alternating_reads_and_progress_writes_unclassified() {
    authored_poll_tail(
        "progress",
        &[0x1039, 0x00ff, 0x800e, 0x13c0, 0, 0x3000, 0x67f2],
        false,
    );
}

#[test]
fn sega_cd_labels_absolute_bit_poll() {
    authored_poll_tail("bit", &[0x0839, 0, 0x00ff, 0x800e, 0x67f6], true);
}

#[test]
fn sega_cd_labels_immediate_compare_poll() {
    authored_poll_tail("cmp", &[0x0c39, 0, 0x00ff, 0x800e, 0x67f6], true);
}

#[test]
fn sega_cd_labels_stable_address_register_poll() {
    authored_poll_tail("reg", &[0x41f9, 0x00ff, 0x800e, 0x1010, 0x67fc], true);
}

#[test]
fn sega_cd_labels_poll_with_two_nops() {
    authored_poll_tail(
        "nops",
        &[0x1039, 0x00ff, 0x800e, 0x4e71, 0x4e71, 0x67f4],
        true,
    );
}

#[test]
fn sega_cd_rejects_unproved_poll_address_form() {
    authored_poll_tail(
        "address",
        &[0x41f9, 0x00ff, 0x800e, 0x1028, 0, 0x67fa],
        true,
    );
}

#[test]
fn sega_cd_rejects_poll_without_conditional_back_edge() {
    authored_poll_tail("branch", &[0x1039, 0x00ff, 0x800e, 0x60f8], true);
}

fn authored_poll_tail(name: &str, sub: &'static [u16], stable: bool) {
    if relift_build::find_tool("python3").is_none() {
        relift_build::skip_test("python3 is required");
        return;
    }
    let root = tiny::scratch(&format!("e2e-segacd-poll-{name}"));
    let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/segacd/mode1_probe.py");
    let firmware = root.join("authored-poll.bin");
    relift_cache::write_if_changed(
        &firmware,
        &sub_built_call_table_firmware(SubTableFixture::Idle(sub)),
    )
    .unwrap();
    let out = relift_proc::command("python3")
        .args([
            "-c",
            r#"
import importlib.util
import sys
spec = importlib.util.spec_from_file_location("probe", sys.argv[1])
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)
stable = sys.argv[2] == "stable"
original = probe.cartridge

def cartridge():
    rom = original()
    release = probe.words(0x33fc, 0, 0xa1, 0x2002, 0x13fc, 1, 0xa1, 0x2001)
    assert rom.count(release) == 1
    offset = rom.index(release) + len(release)
    read_flag = (0x1039, 0x00a1, 0x200f)
    poll = probe.words(*read_flag, 0x67f8) if stable else probe.words(*read_flag, 0x1039, 0x00a1, 0x2020, 0x67f2)
    rom[offset:offset + len(poll)] = poll
    return rom

probe.cartridge = cartridge
sys.argv = [sys.argv[1], *sys.argv[3:]]
raise SystemExit(probe.main())
"#,
        ])
        .arg(script)
        .arg(if stable { "stable" } else { "progress" })
        .args(["--relift", env!("CARGO_BIN_EXE_relift")])
        .arg(firmware)
        .output()
        .unwrap();
    std::fs::remove_dir_all(root).unwrap();
    assert_eq!(out.status.code(), Some(2));
    assert!(out.stderr.is_empty());
    let text = std::str::from_utf8(&out.stdout).unwrap();
    assert!(
        text.contains("run_end\tframe limit\nsub_end\tstill running\n"),
        "{text}"
    );
    let main = if stable {
        "Sub communication flag"
    } else {
        "unclassified"
    };
    let reason = match name {
        "address" => Some("address not absolute"),
        "branch" => Some("branch not found"),
        "progress" => Some("write seen in the loop"),
        _ => None,
    };
    let sub = if reason.is_none() {
        "Main communication flag"
    } else {
        "unclassified"
    };
    assert!(text.contains(&format!("main_wait\t{main}\n")), "{text}");
    assert!(text.contains(&format!("sub_wait\t{sub}\n")), "{text}");
    if !stable {
        assert!(
            text.contains("main_wait_reason\tno repeated read\n")
                && text.contains("main_expansion_activity\treads; flag reads\n"),
            "{text}"
        );
    }
    if let Some(reason) = reason {
        assert!(
            text.contains(&format!("sub_wait_reason\t{reason}\n")),
            "{text}"
        );
    }
    assert!(!text.contains("800e") && !text.contains("200f"), "{text}");
}

fn bios(compare: u16, envelope: u16, z80_upload: bool) -> Vec<u8> {
    let mut image = vec![0; 0x20000];
    emit_words(&mut image, 0, &[0x00ff, 0xff00, 0x0000, 0x0200]);
    let mut main = Vec::new();
    if z80_upload {
        main.extend([0x4eb9, 0, 0x0800]);
        let mut driver = Vec::from(z80_marker(Z80_MARKER, 0x0100));
        driver.extend([0x18, 0xfe]);
        emit_z80_upload(&mut image, &driver);
    }
    main.extend([0x13fc, 2, 0x00a1, 0x2001]);
    for (where_, value) in [
        (0x0000, 0x00002000),
        (0x0004, 0x00000200),
        (0x0200, 0x4eb90000),
        (0x0204, 0x5f2260fe),
        (0x5f22, 0x4ef90000),
        (0x5f26, 0x03000000),
    ] {
        main.push(0x23fc);
        main.extend(long_words(value));
        main.extend(long_words(0x020000 + where_));
    }
    let sub = [
        0x1039, 0x00fe, 1, 0x31c0, 0x8022, 0x13fc, 0x005a, 0x00fe, 1, 0x13fc, 0x0080, 0x00ff,
        0x000f, 0x13fc, 0x00bf, 0x00ff, 0x2001, 0x13fc, 0x00c0, 0x00ff, 0x000f, 0x13fc, envelope,
        0x00ff, 0x0001, 0x13fc, 0x00ff, 0x00ff, 0x0003, 0x13fc, 0x00fe, 0x00ff, 0x0011, 0x31fc,
        0xcafe, 0x8020, 0x31fc, 4, 0x8036, 0x31fc, 0x0300, 0x8042, 0x31fc, 0, 0x8044, 0x31fc, 2,
        0x8046, 0x31fc, 4, 0x8048, 0x31fc, 6, 0x804a, 0x4a78, 0x8068, 0x67fa, 0x31f8, 0x8162,
        0x8024, 0x31f8, 0x8110, 0x8026, 0x31f8, 0x8140, 0x8028, 0x31fc, 1, 0x802a, 0x4e75,
    ];
    for (i, word) in sub.into_iter().enumerate() {
        main.extend([0x33fc, word, 0x0002, 0x0300 + 2 * i as u16]);
    }
    main.extend([
        0x13fc, 1, 0x00a1, 0x2001, 0x0c79, compare, 0x00a1, 0x2020, 0x66f6,
    ]);
    if z80_upload {
        main.extend([
            0x33fc, 0x0100, 0x00a1, 0x1100, 0x0839, 0, 0x00a1, 0x1100, 0x66f6, 0x13f9, 0x00a0,
            0x0100, 0x00ff, 0x1000, 0x33fc, 0, 0x00a1, 0x1100,
        ]);
    }
    main.extend([
        0x33fc, 0x8144, 0x00c0, 4, 0x33fc, 0xc000, 0x00c0, 4, 0x33fc, 0, 0x00c0, 4, 0x33fc, 14,
        0x00c0, 0, 0x13f9, 0x00a1, 0x2023, 0x00ff, 1, 0x13f9, 0x00a1, 3, 0x00ff, 0, 0x23f9, 0x00a1,
        0x2024, 0x00ff, 4, 0x23f9, 0x00a1, 0x2028, 0x00ff, 8, 0x60e0,
    ]);
    emit_words(&mut image, 0x200, &main);
    image
}

const REQUEST_Z80_BUS: [u16; 4] = [0x33fc, 0x0100, 0x00a1, 0x1100];
const WAIT_FOR_Z80_BUS: [u16; 5] = [0x0839, 0, 0x00a1, 0x1100, 0x66f6];
const RELEASE_Z80_BUS: [u16; 4] = [0x33fc, 0, 0x00a1, 0x1100];
const ASSERT_Z80_RESET: [u16; 4] = [0x33fc, 0, 0x00a1, 0x1200];
const RELEASE_Z80_RESET: [u16; 4] = [0x33fc, 0x0100, 0x00a1, 0x1200];
const WAIT_FOR_Z80_PROGRESS: [u16; 4] = [0x323c, 0x0040, 0x51c9, 0xfffe];

fn z80_marker(value: u8, address: u16) -> [u8; 5] {
    let [lo, hi] = address.to_le_bytes();
    [0x3e, value, 0x32, lo, hi]
}

fn upload_z80_bytes(image: &mut [u8], main: &mut Vec<u16>, source: u16, dest: u16, code: &[u8]) {
    let start = usize::from(source);
    image[start..start + code.len()].copy_from_slice(code);
    let last = u16::try_from(code.len() - 1).unwrap();
    main.extend([
        0x41f9, 0, source, 0x43f9, 0x00a0, dest, 0x303c, last, 0x12d8, 0x51c8, 0xfffc,
    ]);
}

fn emit_z80_upload(image: &mut [u8], code: &[u8]) {
    let mut main = Vec::from(REQUEST_Z80_BUS);
    main.extend(RELEASE_Z80_RESET);
    main.extend(WAIT_FOR_Z80_BUS);
    upload_z80_bytes(image, &mut main, 0x1000, 0, code);
    main.extend([0x13fc, 0, 0x00a0, 0x0100]);
    main.extend(ASSERT_Z80_RESET);
    main.extend(RELEASE_Z80_RESET);
    main.extend(RELEASE_Z80_BUS);
    main.push(0x4e75);
    emit_words(image, 0x800, &main);
}

fn read_z80_marker(main: &mut Vec<u16>, source: u16, dest: u16) {
    main.extend([0x13f9, 0x00a0, source, 0x00ff, dest]);
}

fn z80_probe_rom(driver: &[u8], probe: impl FnOnce(&mut [u8], &mut Vec<u16>)) -> Vec<u8> {
    let mut image = vec![0; 0x20000];
    emit_words(&mut image, 0, &[0x00ff, 0xff00, 0, 0x0200]);
    emit_z80_upload(&mut image, driver);
    let mut main = vec![0x13fc, 2, 0x00a1, 0x2001];
    for (dest, value) in [(0, 0x0000_2000), (4, 0x0000_0200), (0x0200, 0x60fe_0000)] {
        main.push(0x23fc);
        main.extend(long_words(value));
        main.extend(long_words(0x020000 + dest));
    }
    main.extend([0x13fc, 1, 0x00a1, 0x2001, 0x4eb9, 0, 0x0800]);
    probe(&mut image, &mut main);
    main.push(0x60fe);
    emit_words(&mut image, 0x200, &main);
    image
}

fn disc() -> Vec<u8> {
    let mut image = vec![0; 32 * 2048];
    image[..16].copy_from_slice(b"SEGADISCSYSTEM  ");
    image[0x10..0x1b].copy_from_slice(b"RELIFT PROB");
    image[0x1f0] = b'U';
    image
}

fn success(out: &std::process::Output) {
    assert!(
        out.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

fn build(root: &Path, compare: u16, envelope: u16, graphics: bool) -> PathBuf {
    std::fs::create_dir_all(root).unwrap();
    let image = root.join("test.cue");
    relift_cache::write_if_changed(
        &image,
        b"FILE \"data.bin\" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n\
          FILE \"audio.bin\" BINARY\n TRACK 02 AUDIO\n INDEX 01 00:00:00\n",
    )
    .unwrap();
    relift_cache::write_if_changed(&root.join("data.bin"), &disc()[..2048]).unwrap();
    relift_cache::write_if_changed(&root.join("audio.bin"), &[0; 31 * 2352]).unwrap();
    if graphics {
        let mut sub = [0; 32 * 96];
        let frame = &mut sub[96..192];
        frame[48] = 0x80;
        frame[84] = 0xc0;
        for channel in 2..8 {
            frame[channel * 12 + 5] = 1;
        }
        frame[95] = 1;
        relift_cache::write_if_changed(&root.join("test.sub"), &sub).unwrap();
    }
    compile(root, &image, &bios(compare, envelope, false))
}

fn compile(root: &Path, image: &Path, rom: &[u8]) -> PathBuf {
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let firmware = root.join("own-bios.bin");
    relift_cache::write_if_changed(&firmware, rom).unwrap();
    let cache = root.join("cache");
    let cache = cache.to_str().unwrap();
    success(&tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache,
            "import",
            "--guest",
            "segacd",
            image.to_str().unwrap(),
        ],
    ));
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).unwrap();
    assert!(text.contains("guest = \"segacd\""), "{text}");
    let missing = tiny::relift(&project, &["--cache-dir", cache, "-j", "4", "build"]);
    assert!(!missing.status.success());
    assert!(String::from_utf8_lossy(&missing.stderr).contains("BIOS"));
    relift_cache::write_if_changed(
        &manifest,
        format!(
            "{text}\nbios = {}\n",
            toml::Value::String(firmware.display().to_string())
        )
        .as_bytes(),
    )
    .unwrap();
    success(&tiny::relift(
        &project,
        &["--cache-dir", cache, "-j", "4", "build"],
    ));
    root.join("cache/projects/sample/build/host/sample")
}

struct Frame {
    pixel: [u8; 3],
    pad: u8,
    restored: u8,
    sound: Vec<i16>,
}

fn run(root: &Path, exe: &Path, input: &str) -> Frame {
    let out = relift_proc::command(exe)
        .args([
            "--headless",
            "--frames",
            "3",
            "--dump-frame",
            "frame.ppm",
            "--dump-audio",
            "audio.raw",
            "--dump-ram",
            "ram.bin",
            "--save",
            "backup.bin",
        ])
        .current_dir(root)
        .env("RELIFT_INPUT_SCRIPT", input)
        .env("RELIFT_REPORT_DIR", root)
        .output()
        .expect("the built Sega CD runner starts");
    success(&out);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("frames 3 "), "{stdout}");
    let image = std::fs::read(root.join("frame.ppm")).unwrap();
    let pixels = image.strip_prefix(b"P6\n320 224\n255\n").expect("P6 frame");
    assert_eq!(pixels.len(), 320 * 224 * 3);
    let sample = (320 * 112 + 160) * 3;
    let ram = std::fs::read(root.join("ram.bin")).unwrap();
    let raw = std::fs::read(root.join("audio.raw")).unwrap();
    assert_eq!(raw.len() % 4, 0);
    let sound = raw
        .as_chunks::<4>()
        .0
        .iter()
        .map(|frame| {
            assert_eq!(frame[..2], frame[2..]);
            i16::from_ne_bytes([frame[0], frame[1]])
        })
        .collect();
    Frame {
        pixel: pixels[sample..sample + 3].try_into().unwrap(),
        pad: ram[0],
        restored: ram[1],
        sound,
    }
}

#[test]
fn main_boot_rom_runs_the_z80_driver_uploaded_by_a_byte_loop() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-z80-upload");
    let image = root.join("z80.iso");
    relift_cache::write_if_changed(&image, &disc()).unwrap();
    let ram = run_probe(&root, &image, &bios(0xcafe, 0xff, true));
    assert_eq!(
        ram[0x1000], Z80_MARKER,
        "Main read the Z80 execution marker"
    );
    std::fs::remove_dir_all(&root).unwrap();
}

fn run_z80_probe(name: &str, rom: &[u8]) -> Vec<u8> {
    let root = tiny::scratch(name);
    let image = root.join("z80.iso");
    relift_cache::write_if_changed(&image, &disc()).unwrap();
    let ram = run_probe(&root, &image, rom);
    std::fs::remove_dir_all(&root).unwrap();
    ram
}

#[test]
fn main_boot_rom_reads_the_z80_im1_vertical_interrupt_marker() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    const IRQ_MARKER: u8 = 0xb8;
    const RESUME_MARKER: u8 = 0xc9;
    let mut driver = Vec::from(z80_marker(Z80_MARKER, 0x0100));
    driver.extend([0x31, 0xf0, 0x1f, 0xed, 0x56, 0xfb, 0x76]);
    driver.extend(z80_marker(RESUME_MARKER, 0x0102));
    driver.extend([0x18, 0xfe]);
    driver.resize(0x38, 0);
    driver.extend(z80_marker(IRQ_MARKER, 0x0101));
    driver.extend([0xed, 0x4d]);
    let rom = z80_probe_rom(&driver, |_, main| {
        main.extend([0x33fc, 0x8144, 0x00c0, 4]);
        main.extend([0x0839, 3, 0x00c0, 5, 0x67f6]);
        main.extend([0x0839, 3, 0x00c0, 5, 0x66f6]);
        main.extend(REQUEST_Z80_BUS);
        main.extend(WAIT_FOR_Z80_BUS);
        for n in 0..3 {
            read_z80_marker(main, 0x0100 + n, 0x1000 + n);
        }
        main.extend(RELEASE_Z80_BUS);
    });
    let ram = run_z80_probe("e2e-segacd-z80-im1", &rom);
    assert_eq!(ram[0x1000], Z80_MARKER, "Main read the reset driver marker");
    assert_eq!(ram[0x1001], IRQ_MARKER, "Main read the IM1 handler marker");
    assert_eq!(
        ram[0x1002], RESUME_MARKER,
        "Z80 resumed from HALT after RETI"
    );
}

#[test]
fn main_boot_rom_runs_z80_code_uploaded_after_a_second_bus_request() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    const LATER_MARKER: u8 = 0xda;
    const LATER_ENTRY: u16 = 0x0080;

    let [lo, hi] = LATER_ENTRY.to_le_bytes();
    let mut driver = Vec::from(z80_marker(0, 0x0103));
    driver.extend(z80_marker(Z80_MARKER, 0x0100));
    driver.extend([0x3a, 0x03, 0x01, 0xb7, 0x28, 0xfa, 0xc3, lo, hi]);

    let mut later = Vec::from(z80_marker(LATER_MARKER, 0x0101));
    later.extend([0x18, 0xfe]);
    let rom = z80_probe_rom(&driver, |image, main| {
        main.extend(WAIT_FOR_Z80_PROGRESS);
        main.extend(REQUEST_Z80_BUS);
        main.extend(WAIT_FOR_Z80_BUS);
        read_z80_marker(main, 0x0100, 0x1000);
        upload_z80_bytes(image, main, 0x1100, LATER_ENTRY, &later);
        main.extend([0x13fc, 1, 0x00a0, 0x0103]);
        main.extend(RELEASE_Z80_BUS);
        main.extend(WAIT_FOR_Z80_PROGRESS);
        main.extend(REQUEST_Z80_BUS);
        main.extend(WAIT_FOR_Z80_BUS);
        read_z80_marker(main, 0x0101, 0x1001);
        main.extend(RELEASE_Z80_BUS);
    });
    let ram = run_z80_probe("e2e-segacd-z80-later", &rom);
    assert_eq!(ram[0x1000], Z80_MARKER, "Z80 ran before the later upload");
    assert_eq!(
        ram[0x1001], LATER_MARKER,
        "Z80 ran the later upload without reset"
    );
}

#[test]
fn main_boot_rom_runs_z80_opcode_replaced_at_reset_entry() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    const REPLACEMENT_MARKER: u8 = 0xeb;
    let mut first = Vec::from(z80_marker(Z80_MARKER, 0x0100));
    first.extend([0x18, 0xfe]);
    let replacement = [0x06, REPLACEMENT_MARKER, 0x78, 0x32, 1, 1, 0x18, 0xfe];
    let rom = z80_probe_rom(&first, |image, main| {
        main.extend(WAIT_FOR_Z80_PROGRESS);
        main.extend(REQUEST_Z80_BUS);
        main.extend(WAIT_FOR_Z80_BUS);
        read_z80_marker(main, 0x0100, 0x1000);
        upload_z80_bytes(image, main, 0x1100, 0, &replacement);
        main.extend(ASSERT_Z80_RESET);
        main.extend(RELEASE_Z80_RESET);
        main.extend(RELEASE_Z80_BUS);
        main.extend(WAIT_FOR_Z80_PROGRESS);
        main.extend(REQUEST_Z80_BUS);
        main.extend(WAIT_FOR_Z80_BUS);
        read_z80_marker(main, 0x0101, 0x1001);
        main.extend(RELEASE_Z80_BUS);
    });
    let ram = run_z80_probe("e2e-segacd-z80-replace-reset", &rom);
    assert_eq!(ram[0x1000], Z80_MARKER, "the original reset entry ran");
    assert_eq!(
        ram[0x1001], REPLACEMENT_MARKER,
        "the replacement reset entry ran"
    );
}

#[test]
fn lifted_sub_boot_reaches_pixels_sound_input_and_persistent_backup_ram() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-bios");
    let positive_root = root.join("positive");
    let negative_root = root.join("negative");
    let positive_exe = build(&positive_root, 0xcafe, 0xff, true);
    let negative_exe = build(&negative_root, 0xbeef, 0, false);
    let positive = run(&positive_root, &positive_exe, "");
    let negative = run(&negative_root, &negative_exe, "");
    assert_eq!(positive.pixel, [255, 0, 0]);
    assert_eq!(negative.pixel, [0, 0, 0]);
    assert_eq!((positive.pad & 16, positive.restored), (16, 0));
    let saved = std::fs::read(positive_root.join("backup.bin")).unwrap();
    assert_eq!(saved.len(), 8192);
    assert_eq!(saved[0], 0x5a);
    let second = run(&positive_root, &positive_exe, "1+10:p1.b");
    assert_eq!((second.pad & 16, second.restored), (0, 0x5a));
    assert_eq!(positive.sound.len(), negative.sound.len());
    assert!(positive.sound.len() > 1000);
    assert!(
        positive
            .sound
            .iter()
            .zip(&negative.sound)
            .any(|(&a, &b)| i32::from(a) - i32::from(b) > 512)
    );
    let out = relift_proc::command(&positive_exe)
        .args([
            "--headless",
            "--frames",
            "24",
            "--dump-ram",
            "graphics.bin",
            "--save",
            "backup.bin",
        ])
        .current_dir(&positive_root)
        .env("RELIFT_REPORT_DIR", &positive_root)
        .output()
        .unwrap();
    success(&out);
    let ram = std::fs::read(positive_root.join("graphics.bin")).unwrap();
    assert_eq!(&ram[10..12], &[0, 1]);
    assert_eq!(&ram[4..10], &[9, 1, 0, 0x3f, 0, 1]);
    std::fs::remove_dir_all(&root).unwrap();
}
fn install_sub_traps(sub: &mut [u8], handlers: [u32; 16]) {
    const JMP_ABS_LONG: u16 = 0x4ef9;
    assert!(sub.len() >= 0x6000);
    for (n, handler) in (0_u16..16).zip(handlers) {
        let vector = 4 * (32 + usize::from(n));
        let address = 0x5fa0 + 6 * n;
        let stub = usize::from(address);
        sub[vector..vector + 4].copy_from_slice(&u32::from(address).to_be_bytes());
        sub[stub..stub + 2].copy_from_slice(&JMP_ABS_LONG.to_be_bytes());
        sub[stub + 2..stub + 6].copy_from_slice(&handler.to_be_bytes());
    }
}

fn trap_rom(toc_fixture: bool) -> Vec<u8> {
    let mut rom = vec![0; 0x20000];
    let mut sub = vec![0; 0x6000];
    emit_words(&mut sub, 0, &[0, 0x5e00, 0, 0x200]);
    install_sub_traps(&mut sub, std::array::from_fn(|i| 0x6400 + 4 * i as u32));
    if toc_fixture {
        emit_words(&mut sub, 0x5f22, &[0x4ef9, 0, 0x0700]);
        emit_words(
            &mut sub,
            0x700,
            &[
                0x0c40, 0x0083, 0x6702, 0x4e75, 0x0c41, 1, 0x660a, 0x203c, 0x0002, 0x0001, 0x72ff,
                0x4e75, 0x0c41, 2, 0x660a, 0x203c, 0x0002, 0x3202, 0x7200, 0x4e75, 0x7000, 0x4e75,
            ],
        );
    }
    let mut loader = Vec::new();
    for (port, data) in [
        (0x8036, 4),
        (0x8004, 10),
        (0x8006, 0x84),
        (0x8006, 0),
        (0x8042, 0x0300),
        (0x8044, 0),
        (0x8046, 2),
        (0x8048, 4),
        (0x804a, 6),
    ] {
        loader.extend([0x31fc, data, port]);
    }
    loader.extend([
        0x4a78, 0x8068, 0x67fa, 0x31fc, 0x0501, 0x8004, 0x31fc, 0x0c00, 0x800a,
    ]);
    for v in [2, 0xff, 7, 0x34, 9, 0] {
        loader.extend([0x31fc, v, 0x8006]);
    }
    loader.extend([
        0x4a78, 0x8004, 0x6afa, 0x21f8, 0x6000, 0x8020, 0x0cb8, 0x4d41, 0x494e, 0x6000, 0x66fe,
        0x4eb8, 0x6030, 0x60fe,
    ]);
    emit_words(&mut sub, 0x200, &loader);
    emit_words(&mut rom, 0, &[0xff, 0xfc00, 0, 0x200]);
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001];
    for (start, size) in [(0, 0xc0), (0x200, 0x100), (0x5fa0, 0x60)]
        .into_iter()
        .chain(toc_fixture.then_some((0x700, 0x80)))
        .chain(toc_fixture.then_some((0x5f22, 6)))
    {
        main.extend([
            0x41f9,
            0,
            0x1000 + start,
            0x43f9,
            2,
            start,
            0x303c,
            size / 2 - 1,
            0x32d8,
            0x51c8,
            0xfffc,
        ]);
    }
    for n in 0..16u16 {
        let slot = 0xfd18 + n * 6;
        let handler = 0x900 + n * 4;
        emit_words(&mut rom, 0x80 + usize::from(n * 4), &[0xff, slot]);
        emit_words(&mut rom, usize::from(handler), &[0x7001 + n, 0x4e73]);
        main.extend([0x31fc, 0x4ef9, slot, 0x21fc, 0, handler, slot + 2]);
    }
    main.extend([0x13fc, 1, 0xa1, 0x2001, 0x7200, 0x244f]);
    for n in 0..16u16 {
        main.extend([
            0x7000,
            0x4e40 + n,
            0x660c,
            0x0c40,
            n + 1,
            0x6606,
            0xb5cf,
            0x6602,
            0x5241,
        ]);
    }
    main.extend([
        0x33c1, 0xff, 0x1004, 0x23f9, 0xa1, 0x2020, 0xff, 0x1000, 0x60f4,
    ]);
    emit_words(&mut rom, 0x200, &main);
    rom[0x1000..0x7000].copy_from_slice(&sub);
    rom
}

fn trap_disc() -> Vec<u8> {
    let mut image = disc();
    emit_words(&mut image, 0x40, &[0, 0x800, 0, 0x800, 0, 0, 0, 0]);
    let sp = &mut image[0x800..0x1000];
    sp[..12].copy_from_slice(b"MAIN    SUB\0");
    emit_words(
        sp,
        12,
        &[
            0x100, 0, 0, 0, 0, 0x800, 0, 0x20, 0, 0, 0x10, 0xc, 0xc, 0xc, 0, 0, 0x4e75,
        ],
    );
    let mut probe = vec![0x31fc, 0xabcd, 0x8020, 0x7200, 0x244f];
    for n in 0..16u16 {
        let slot = 0x5fa0 + n * 6;
        let handler = 0x6400 + n * 4;
        emit_words(sp, usize::from(handler - 0x6000), &[0x7001 + n, 0x4e73]);
        probe.extend([
            0x21fc,
            0,
            handler,
            slot + 2,
            0x31fc,
            0x4ef9,
            slot,
            0x7000,
            0x4e40 + n,
            0x660c,
            0x0c40,
            n + 1,
            0x6606,
            0xb5cf,
            0x6602,
            0x5241,
            0x31c1,
            0x8020,
        ]);
    }
    probe.extend([0x31fc, 0x600d, 0x8022, 0x4e75]);
    emit_words(sp, 0x30, &probe);
    image
}

fn edc_probe_rom() -> Vec<u8> {
    let mut rom = trap_rom(false);
    let at = 0x1200 + words_find(&rom[0x1200..0x1300], &[0x4a78, 0x8068, 0x67fa]);
    emit_words(
        &mut rom,
        at + 6,
        &[
            0x31fc, 0x000c, 0x8004, 0x3038, 0x8006, 0x0240, 0x0080, 0x31c0, 0x8020, 0x31fc, 0x0006,
            0x8004, 0x3238, 0x8006, 0x11c1, 0x8020, 0x31fc, 0x600d, 0x8022, 0x60fe,
        ],
    );
    rom
}

const SECTOR_BYTES: usize = 2352;
const PACK_STRIDE: usize = SECTOR_BYTES + 1 + 96;
const EDC_PROBE_LBA: usize = 1;

fn read_edc_probe(root: &Path, exe: &Path) -> u8 {
    success(
        &relift_proc::command(exe)
            .args(["--headless", "--frames", "180", "--dump-ram", "ram.bin"])
            .current_dir(root)
            .env("RELIFT_REPORT_DIR", root)
            .output()
            .unwrap(),
    );
    let ram = std::fs::read(root.join("ram.bin")).unwrap();
    assert_eq!(&ram[0x1002..0x1004], &[0x60, 0x0d], "sector read completed");
    assert_eq!(ram[0x1000], EDC_PROBE_LBA as u8, "decoded BCD frame");
    ram[0x1001]
}

struct EdcRoot(PathBuf);

impl EdcRoot {
    fn new() -> Self {
        let base = std::env::var_os("RELIFT_TEST_TMP")
            .map_or_else(|| PathBuf::from(env!("CARGO_TARGET_TMPDIR")), PathBuf::from);
        std::fs::create_dir_all(&base).unwrap();
        for n in 0..1024 {
            let dir = base.join(format!("segacd-edc-{}-{n}", std::process::id()));
            match std::fs::create_dir(&dir) {
                Ok(()) => return Self(dir),
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(e) => panic!("cannot create EDC scratch: {e}"),
            }
        }
        panic!("no unused EDC scratch directory");
    }
}

impl Drop for EdcRoot {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn only_sector_pack(host: &Path) -> Result<PathBuf, &'static str> {
    let mut files = std::fs::read_dir(host)
        .unwrap()
        .map(|e| e.unwrap().path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "sectors"));
    let first = files.next().ok_or("missing sector pack")?;
    if files.next().is_some() {
        return Err("ambiguous sector packs");
    }
    Ok(first)
}

#[test]
fn disc_edc_rejects_missing_or_stale_packs_and_cleans_only_its_root() {
    let sibling = EdcRoot::new();
    let path = EdcRoot::new();
    let root = path.0.clone();
    let first = root.join("one.sectors");
    assert_eq!(only_sector_pack(&root), Err("missing sector pack"));
    relift_cache::write_if_changed(&first, &[]).unwrap();
    assert_eq!(only_sector_pack(&root), Ok(first));
    relift_cache::write_if_changed(&root.join("stale.sectors"), &[]).unwrap();
    assert_eq!(only_sector_pack(&root), Err("ambiguous sector packs"));
    drop(path);
    assert!(!root.exists());
    assert!(sibling.0.is_dir());
}

#[test]
fn disc_edc_preserves_a_legacy_pack_and_detects_changes_to_a_checked_pack() {
    let guard = EdcRoot::new();
    let root = guard.0.clone();
    let image = root.join("edc.iso");
    relift_cache::write_if_changed(&image, &disc()).unwrap();
    let exe = compile(&root, &image, &edc_probe_rom());
    let asset = only_sector_pack(exe.parent().unwrap()).unwrap();
    let original = std::fs::read(&asset).unwrap();
    assert_eq!(read_edc_probe(&root, &exe), 0x80, "new cooked pack");

    let mut legacy = original.clone();
    let (records, tail) = legacy.as_chunks_mut::<PACK_STRIDE>();
    assert!(tail.is_empty());
    for record in records {
        record[2064..2068].fill(0);
        record[SECTOR_BYTES] &= 1;
    }
    if let Some(old) = std::env::var_os("RELIFT_TEST_SEGACD_OLD_PACK") {
        let archived = std::fs::read(old).unwrap();
        assert_eq!(legacy, archived, "old packer output");
        legacy = archived;
    }
    relift_cache::write_if_changed(&asset, &legacy).unwrap();
    assert_eq!(read_edc_probe(&root, &exe), 0x80, "legacy cooked pack");

    let mut changed = original;
    changed[EDC_PROBE_LBA * PACK_STRIDE + 0x180] ^= 1;
    relift_cache::write_if_changed(&asset, &changed).unwrap();
    assert_eq!(read_edc_probe(&root, &exe), 0, "changed checked sector");

    let raw_root = root.join("raw");
    std::fs::create_dir(&raw_root).unwrap();
    let cue = raw_root.join("edc.cue");
    relift_cache::write_if_changed(
        &cue,
        b"FILE \"edc.bin\" BINARY\n TRACK 01 MODE1/2352\n INDEX 01 00:00:00\n",
    )
    .unwrap();
    let (records, tail) = changed.as_chunks::<PACK_STRIDE>();
    assert!(tail.is_empty());
    let raw: Vec<u8> = records
        .iter()
        .flat_map(|record| record[..SECTOR_BYTES].iter().copied())
        .collect();
    relift_cache::write_if_changed(&raw_root.join("edc.bin"), &raw).unwrap();
    let exe = compile(&raw_root, &cue, &edc_probe_rom());
    let asset = only_sector_pack(exe.parent().unwrap()).unwrap();
    let packed = std::fs::read(asset).unwrap();
    assert_eq!(packed[SECTOR_BYTES], 2, "raw good EDC remains checked");
    assert_eq!(packed[EDC_PROBE_LBA * PACK_STRIDE + SECTOR_BYTES], 4);
    assert_eq!(
        read_edc_probe(&raw_root, &exe),
        0x80,
        "raw mismatch compatibility"
    );
}

fn toc_disc() -> Vec<u8> {
    let mut image = trap_disc();
    let mut probe = vec![0x7400, 0x244f];
    for (track, time, kind) in [(1, 0x0002_0001, 0xff), (2, 0x0002_3202, 0)] {
        probe.extend([0x303c, 0x0083, 0x323c, track, 0x4eb8, 0x5f22, 0x0c80]);
        probe.extend(long_words(time));
        probe.extend([0x660c, 0x0c01, kind, 0x6606, 0xb5cf, 0x6602, 0x5242]);
    }
    probe.extend([
        0x303c, 0x0083, 0x323c, 3, 0x4eb8, 0x5f22, 0x4a00, 0x6606, 0xb5cf, 0x6602, 0x5242, 0x31c2,
        0x8020, 0x31fc, 0x600d, 0x8022, 0x4e75,
    ]);
    emit_words(&mut image, 0x830, &probe);
    image
}

#[test]
fn disc_calls_authored_cdbios_for_toc_entries() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-toc");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("toc.cue");
    relift_cache::write_if_changed(
        &image,
        b"FILE \"data.bin\" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n\
          FILE \"audio.bin\" BINARY\n TRACK 02 AUDIO\n INDEX 01 00:00:00\n",
    )
    .unwrap();
    relift_cache::write_if_changed(&root.join("data.bin"), &toc_disc()).unwrap();
    relift_cache::write_if_changed(&root.join("audio.bin"), &[0; 32 * 2352]).unwrap();
    let ram = run_probe(&root, &image, &trap_rom(true));
    assert_eq!(&ram[0x1002..0x1004], &[0x60, 0x0d], "TOC probe returned");
    assert_eq!(&ram[0x1000..0x1002], &[0, 3], "TOC ABI matches");
    std::fs::remove_dir_all(&root).unwrap();
}

fn group_probe_rom(receiver: &[u8]) -> Vec<u8> {
    let mut rom = trap_rom(true);
    let mut dispatcher = Vec::new();
    for (selector, body) in [
        (0x0080, &[0x023c, 0x00fe, 0x4e75][..]),
        (0x0081, &[0x41f8, 0x5e80, 0x4e75]),
        (
            0x0083,
            &[
                0x0c41, 1, 0x660a, 0x203c, 0x0002, 0x0001, 0x72ff, 0x4e75, 0x0c41, 2, 0x660a,
                0x203c, 0x0002, 0x3202, 0x7200, 0x4e75, 0x7000, 0x4e75,
            ],
        ),
        (
            0x0089,
            &[
                0x31fc, 0x000a, 0x8004, 0x31fc, 0, 0x8006, 0x31fc, 0x000f, 0x8004, 0x3038, 0x8006,
                0x4e75,
            ],
        ),
        (0x008a, &[0x003c, 0x0001, 0x4e75]),
        (
            0x008b,
            &[
                0x31fc, 0x000f, 0x8004, 0x3038, 0x8006, 0x0800, 7, 0x6704, 0x003c, 1, 0x4e75,
            ],
        ),
        (0x008e, &[0x4210, 0x31fc, 1, 0x7800, 0x4e75]),
        (0x0092, &[0x4a78, 0x7800, 0x6704, 0x003c, 1, 0x4e75]),
        (0x0093, &[0x4a78, 0x7800, 0x6704, 0x003c, 1, 0x4e75]),
        (0x0094, &[0x4a78, 0x7800, 0x6704, 0x003c, 1, 0x4e75]),
    ] {
        dispatcher.extend([0x0c40, selector, 0x6600 | (2 * body.len()) as u16]);
        dispatcher.extend_from_slice(body);
    }
    dispatcher.push(0x4e75);
    assert!(dispatcher.len() <= 0x80);
    emit_words(&mut rom, 0x1700, &dispatcher);
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001];
    for (start, size) in [(0, 8), (0x200, 0x100), (0x700, 0x100), (0x5f22, 6)] {
        main.extend([
            0x41f9,
            0,
            0x1000 + start,
            0x43f9,
            2,
            start,
            0x303c,
            size / 2 - 1,
            0x32d8,
            0x51c8,
            0xfffc,
        ]);
    }
    main.extend([0x13fc, 1, 0xa1, 0x2001]);
    emit_words(&mut rom, 0x200, &main);
    let entry = 0x200 + 2 * main.len();
    rom[entry..entry + receiver.len()].copy_from_slice(receiver);
    rom
}

#[test]
fn disc_records_a_cdbios_group_in_main_ram() {
    if relift_build::find_tool("clang").is_none() || relift_build::find_tool("python3").is_none() {
        relift_build::skip_test("clang and python3 are required");
        return;
    }
    let root = tiny::scratch("e2e-segacd-cdbios-group");
    let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/segacd/abi_probe.py");
    success(
        &relift_proc::command("python3")
            .arg(&script)
            .args(["generate", "cdbios"])
            .arg(&root)
            .output()
            .unwrap(),
    );
    let receiver = std::fs::read(root.join("receiver.bin")).unwrap();
    let ram = run_probe(&root, &root.join("probe.cue"), &group_probe_rom(&receiver));
    assert_eq!(
        &ram[0x111e..0x1120],
        &[0xa5, 0x5a],
        "all group calls returned"
    );
    let compared = relift_proc::command("python3")
        .arg(&script)
        .args(["compare-authored", "cdbios"])
        .arg(root.join("ram.bin"))
        .output()
        .unwrap();
    assert!(
        compared.status.success(),
        "CD-BIOS ABI matches: {}",
        String::from_utf8_lossy(&compared.stdout)
    );
    std::fs::remove_dir_all(&root).unwrap();
}

#[test]
fn disc_system_program_returns_from_each_sub_trap() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-traps");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("traps.iso");
    relift_cache::write_if_changed(&image, &trap_disc()).unwrap();
    let ram = run_probe(&root, &image, &trap_rom(false));
    assert_eq!(&ram[0x1004..0x1006], &[0, 16]);
    assert_eq!(&ram[0x1000..0x1004], &[0, 16, 0x60, 0x0d]);
    std::fs::remove_dir_all(&root).unwrap();
}

fn handoff_disc() -> Vec<u8> {
    let mut image = disc();
    emit_words(
        &mut image,
        0x30,
        &[
            0, 0x0c00, 0, 0x40, 0, 0x600, 0, 0, 0, 0x800, 0, 0x300, 0, 0, 0, 0,
        ],
    );
    image[0x800..0x80c].copy_from_slice(b"MAIN    SUB\0");
    emit_words(
        &mut image,
        0x80c,
        &[
            0x100, 0, 0, 0, 0, 0, 0, 0x20, 0, 0, 0x10, 0x18, 0x20, 0x28, 0,
        ],
    );
    for n in 0..4u16 {
        emit_words(
            &mut image,
            0x830 + usize::from(n) * 8,
            &[0x31fc, 0x1230 + n, 0x8024 + n * 2, 0x4e75],
        );
    }
    emit_words(
        &mut image,
        0xc00,
        &[
            0x33fc, 0xabcd, 0xff, 0x1008, 0x33fc, 1, 0xa1, 0x2010, 0x0c79, 0x600d, 0xa1, 0x2022,
            0x66f6, 0x23f9, 0xa1, 0x2024, 0xff, 0x1000, 0x23f9, 0xa1, 0x2028, 0xff, 0x1004, 0x60fe,
        ],
    );
    image
}

fn handoff_rom(overwrite: bool) -> Vec<u8> {
    handoff_rom_with_ip_words(overwrite, 32)
}

fn handoff_rom_with_ip_words(overwrite: bool, ip_words: u16) -> Vec<u8> {
    let mut rom = trap_rom(false);
    let target = words_find(&rom[0x1200..0x1300], &[0x4eb8, 0x6030, 0x60fe]);
    emit_words(
        &mut rom,
        0x1200 + target,
        &[
            0x4a78, 0x8010, 0x67fa, 0x2878, 0x6018, 0xd9fc, 0, 0x6000, 0x264c, 0x7603, 0x301b,
            0x41f4, 0x0000, 0x4e90, 0x51cb, 0xfff6, 0x31fc, 0x600d, 0x8022, 0x60fe,
        ],
    );
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001];
    for (source, destination, words) in [(0x1000, 0x20000, 4), (0x1200, 0x20200, 0x80)] {
        main.push(0x41f9);
        main.extend(long_words(source));
        main.push(0x43f9);
        main.extend(long_words(destination));
        main.extend([0x303c, words - 1, 0x32d8, 0x51c8, 0xfffc]);
    }
    main.extend([
        0x13fc,
        1,
        0xa1,
        0x2001,
        0x0cb9,
        0x4d41,
        0x494e,
        0xa1,
        0x2020,
        0x66f4,
        0x13fc,
        3,
        0xa1,
        0x2001,
        0x41f9,
        2,
        0x6400,
        0x43f9,
        0xff,
        0x600,
        0x303c,
        ip_words - 1,
        0x32d8,
        0x51c8,
        0xfffc,
        0x13fc,
        1,
        0xa1,
        0x2001,
    ]);
    if overwrite {
        main.extend([0x33fc, 0x60fe, 0xff, 0x600]);
    }
    main.extend([0x4ef9, 0xff, 0x600]);
    emit_words(&mut rom, 0x200, &main);
    rom
}

fn words_find(image: &[u8], words: &[u16]) -> usize {
    let bytes: Vec<_> = words.iter().flat_map(|word| word.to_be_bytes()).collect();
    image
        .windows(bytes.len())
        .position(|row| row == bytes)
        .unwrap()
}

#[test]
fn disc_boot_runs_the_loaded_main_ip_and_sub_callbacks() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-handoff");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("handoff.iso");
    relift_cache::write_if_changed(&image, &handoff_disc()).unwrap();
    let ram = run_probe(&root, &image, &handoff_rom(false));
    assert_eq!(
        &ram[0x1000..0x100a],
        &[0x12, 0x30, 0x12, 0x31, 0x12, 0x32, 0x12, 0x33, 0xab, 0xcd]
    );
    std::fs::remove_dir_all(&root).unwrap();
}

fn disc_sound_programs(unknown: bool) -> Vec<u8> {
    let mut image = handoff_disc();
    emit_words(&mut image, 0x34, &[0, 0x240]);
    let ip = &mut image[0xc00..0xe40];
    ip.fill(0);
    let first = [0x3e, 0xa7, 0x32, 0, 1, 0x18, 0xfe];
    let second = [0x06, 0xdc, 0x78, 0x32, 1, 1, 0x18, 0xfe];
    let mut main = vec![0x7000, 0x7200];
    main.extend(REQUEST_Z80_BUS);
    main.extend(RELEASE_Z80_RESET);
    main.extend(WAIT_FOR_Z80_BUS);
    main.extend([0x13fc, 0, 0x00a0, 0x0100, 0x13fc, 0, 0x00a0, 0x0101]);
    for (offset, driver, marker, dest) in [
        (0x200usize, first.as_slice(), 0x0100, 0x1000),
        (0x210, second.as_slice(), 0x0101, 0x1001),
    ] {
        ip[offset..offset + driver.len()].copy_from_slice(driver);
        main.extend([
            0x41f9,
            0x00ff,
            0x0600 + offset as u16,
            0x43f9,
            0x00a0,
            0,
            0x303c,
            driver.len() as u16 - 1,
            0x12d8,
            0x51c8,
            0xfffc,
        ]);
        main.extend(ASSERT_Z80_RESET);
        main.extend(RELEASE_Z80_RESET);
        main.extend(RELEASE_Z80_BUS);
        main.extend(WAIT_FOR_Z80_PROGRESS);
        main.extend(REQUEST_Z80_BUS);
        main.extend(WAIT_FOR_Z80_BUS);
        read_z80_marker(&mut main, marker, dest);
    }
    if unknown {
        main.extend([0x13f9, 0x00a1, 0x0003, 0x00a0, 0]);
        main.extend(ASSERT_Z80_RESET);
        main.extend(RELEASE_Z80_RESET);
    }
    main.extend(RELEASE_Z80_BUS);
    main.push(0x60fe);
    assert!(main.len() * 2 < 0x200);
    emit_words(ip, 0, &main);
    image
}

#[test]
fn disc_ip_uploads_two_z80_programs_at_one_address_and_stops_on_an_unknown_version() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let rom = handoff_rom_with_ip_words(false, 0x120);
    let root = tiny::scratch("e2e-segacd-ip-sound");
    let image = root.join("sound.iso");
    relift_cache::write_if_changed(&image, &disc_sound_programs(false)).unwrap();
    let ram = run_probe(&root, &image, &rom);
    assert_eq!(&ram[0x1000..0x1002], &[0xa7, 0xdc]);
    std::fs::remove_dir_all(&root).unwrap();

    let root = tiny::scratch("e2e-segacd-ip-sound-unknown");
    let image = root.join("unknown.iso");
    relift_cache::write_if_changed(&image, &disc_sound_programs(true)).unwrap();
    let out = execute_probe(&root, &image, &rom);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "an unproved version ran: {err}");
    assert!(err.contains("unlifted Z80 upload at 0x0000"), "{err}");
    std::fs::remove_dir_all(&root).unwrap();
}

#[test]
fn disc_boot_stops_at_an_overwritten_main_ip() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-handoff-changed");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("handoff.iso");
    relift_cache::write_if_changed(&image, &handoff_disc()).unwrap();
    let out = execute_probe(&root, &image, &handoff_rom(true));
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "stale code ran: {err}");
    assert!(
        err.contains("missed code") && err.contains("disc IP"),
        "{err}"
    );
    assert!(err.contains("0xff0600"), "{err}");
    std::fs::remove_dir_all(&root).unwrap();
}

fn replacing_sp_rom(size: u16, corrupt: bool) -> Vec<u8> {
    let mut rom = trap_rom(false);
    let source = rom[0x1200..0x1300].to_vec();
    emit_words(&mut rom, 0x1200, &[0x4eb8, 0x6030]);
    rom[0x1204..0x1304].copy_from_slice(&source);
    let count = words_find(&rom[0x1200..0x1304], &[0x31fc, 7, 0x8006]);
    emit_words(&mut rom, 0x1200 + count + 2, &[(size - 1) >> 8]);
    if corrupt {
        let at = words_find(&rom[0x1200..0x1304], &[0x4eb8, 0x6030, 0x60fe]);
        emit_words(
            &mut rom,
            0x1200 + at,
            &[0x31fc, 0x7001, 0x6030, 0x4eb8, 0x6030, 0x60fe],
        );
    }
    emit_words(
        &mut rom,
        0x7030,
        &[0x4eb9, 1, 0x8000, 0x4eb8, 0x6502, 0x4e75],
    );
    emit_words(&mut rom, 0x7500, &[0x1234, 0x31fc, 0x1f10, 0x8026, 0x4e75]);
    emit_words(&mut rom, 0x18000, &[0x31fc, 0xcafe, 0x8024, 0x4e75]);
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001];
    for (source, offset, size) in [
        (0x1000u32, 0u32, 0x5400),
        (0x7000, 0x6000, 0x600),
        (0x18000, 0x18000, 0x8000),
    ] {
        main.push(0x41f9);
        main.extend(long_words(source));
        main.push(0x43f9);
        main.extend(long_words(0x20000 + offset));
        main.extend([0x303c, size / 2 - 1, 0x32d8, 0x51c8, 0xfffc]);
    }
    main.extend([
        0x13fc, 1, 0xa1, 0x2001, 0x23f9, 0xa1, 0x2020, 0xff, 0x1000, 0x23f9, 0xa1, 0x2024, 0xff,
        0x1004, 0x60ea,
    ]);
    emit_words(&mut rom, 0x200, &main);
    rom
}

fn replacing_sp_disc(size: u16) -> Vec<u8> {
    let mut image = handoff_disc();
    emit_words(&mut image, 0x46, &[size]);
    emit_words(&mut image, 0x822, &[0]);
    emit_words(
        &mut image,
        0x830,
        &[
            0x31f8, 0x6500, 0x8020, 0x4278, 0x8026, 0x4eb8, 0x6502, 0x31fc, 0x600d, 0x8022, 0x4e75,
        ],
    );
    emit_words(&mut image, 0xd00, &[0x5678, 0x31fc, 0x2f20, 0x8026, 0x4e75]);
    image
}

#[test]
fn disc_replaces_the_running_bios_module_without_clearing_its_tail() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    for (size, result, tail) in [
        (0x400, [0x12, 0x34], [0x1f, 0x10]),
        (0x800, [0x56, 0x78], [0x2f, 0x20]),
    ] {
        let root = tiny::scratch(&format!("e2e-segacd-replace-sp-{size:x}"));
        std::fs::create_dir_all(&root).unwrap();
        let image = root.join("replacement.iso");
        relift_cache::write_if_changed(&image, &replacing_sp_disc(size)).unwrap();
        let ram = run_probe(&root, &image, &replacing_sp_rom(size, false));
        assert_eq!(&ram[0x1000..0x1002], &result);
        assert_eq!(&ram[0x1002..0x1006], &[0x60, 0x0d, 0xca, 0xfe]);
        assert_eq!(&ram[0x1006..0x1008], &tail);
        std::fs::remove_dir_all(&root).unwrap();
    }
}

#[test]
fn replaced_sub_program_stops_on_an_unknown_instruction() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-replace-sp-changed");
    std::fs::create_dir_all(&root).unwrap();
    let image = root.join("replacement.iso");
    relift_cache::write_if_changed(&image, &replacing_sp_disc(0x400)).unwrap();
    let out = execute_probe(&root, &image, &replacing_sp_rom(0x400, true));
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "stale code ran: {err}");
    assert!(
        err.contains("missed code") && err.contains("disc SP") && err.contains("0x6030"),
        "{err}"
    );
    std::fs::remove_dir_all(&root).unwrap();
}

fn later_loader(sector: u16, entry: u16, status: u16) -> Vec<u16> {
    let mut sub = Vec::new();
    fn writes(words: &mut Vec<u16>, pairs: &[(u16, u16)]) {
        words.extend(
            pairs
                .iter()
                .flat_map(|&(addr, value)| [0x31fc, value, addr]),
        );
    }
    writes(
        &mut sub,
        &[
            (status, 0x1101),
            (0x8004, 0x000f),
            (0x8006, 0),
            (0x8004, 0x000f),
        ],
    );
    sub.extend([0x3038, 0x8006]);
    writes(
        &mut sub,
        &[
            (0x8004, 0x000c),
            (0x8006, 0),
            (0x8006, 0),
            (0x8004, 0x000a),
            (0x8006, 0x84),
            (0x8006, 0),
            (0x8042, 0x0300),
            (0x8044, 0),
            (0x8046, 2),
            (0x8048, 0x0100 | (sector - 7)),
            (0x804a, 16 - sector),
        ],
    );
    sub.extend([0x31fc, 0x000f, 0x8004, 0x3038, 0x8006, 0x0800, 7, 0x66f0]);
    writes(
        &mut sub,
        &[(0x8004, 0x000a), (0x8006, 0), (status, 0x1102), (0x8004, 4)],
    );
    for byte in [0, 2, sector, 1, 0x30, 9] {
        sub.extend([0x3038, 0x8006, 0x0c00, byte, 0x66fe]);
    }
    writes(
        &mut sub,
        &[
            (status, 0x1103),
            (0x8004, 0x0501),
            (0x800a, entry >> 3),
            (0x8006, 2),
            (0x8006, 7),
            (0x8006, 0),
            (0x8006, 0x34),
            (0x8006, 9),
            (0x8006, 0),
        ],
    );
    sub.extend([
        0x4a78, 0x8004, 0x6afa, 0x0c78, 0x31fc, entry, 0x66fe, 0x31fc, 0x7dac, status, 0x4eb8,
        entry, 0x4e75,
    ]);
    assert!(sub.len() <= 0xa0);
    sub
}

fn cdc_later_disc() -> Vec<u8> {
    let mut image = handoff_disc();
    emit_words(&mut image, 0x830, &[0x4ef9, 0, 0x6100]);
    emit_words(&mut image, 8 * 2048, &[0x31fc, 0xbeef, 0x8024, 0x4e75]);
    emit_words(
        &mut image,
        0xc00,
        &[
            0x33fc, 0xabcd, 0xff, 0x1008, 0x33fc, 1, 0xa1, 0x2010, 0x33f9, 0xa1, 0x2024, 0xff,
            0x1010, 0x0c79, 0x600d, 0xa1, 0x2022, 0x66ec, 0x23f9, 0xa1, 0x2024, 0xff, 0x1000,
            0x23f9, 0xa1, 0x2028, 0xff, 0x1004, 0x60fe,
        ],
    );
    emit_words(&mut image, 0x900, &later_loader(8, 0x7000, 0x8024));
    image
}

fn two_later_disc(second: u16) -> Vec<u8> {
    let mut image = cdc_later_disc();
    emit_words(&mut image, 0x830, &[0x4ef9, 0, 0x6080]);
    emit_words(&mut image, 0x880, &later_loader(8, 0x7000, 0x8024));
    emit_words(&mut image, 0x838, &[0x4ef9, 0, 0x61c0]);
    emit_words(&mut image, 0x9c0, &later_loader(9, second, 0x8026));
    emit_words(&mut image, 9 * 2048, &[0x31fc, 0xcafe, 0x8026, 0x4e75]);
    image
}

#[test]
fn disc_runs_two_disjoint_later_programs() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-two-later");
    let image = root.join("later.iso");
    relift_cache::write_if_changed(&image, &two_later_disc(0x7200)).unwrap();
    let exe = compile(&root, &image, &handoff_rom(false));
    let report = std::fs::read_to_string(exe.with_file_name("bios-discovery.txt")).unwrap();
    assert_eq!(report.matches("Sub CDC load:").count(), 2);
    assert!(report.contains("Sub CDC load: sector 8, size 8, entry 007000"));
    assert!(report.contains("Sub CDC load: sector 9, size 8, entry 007200"));
    let out = run_probe_exe(&root, &exe, "160");
    success(&out);
    let ram = std::fs::read(root.join("ram.bin")).unwrap();
    assert_eq!(
        &ram[0x1000..0x1004],
        &[0xbe, 0xef, 0xca, 0xfe],
        "last: {:?}",
        &ram[0x1010..0x1012]
    );
    check_later_mutation(&root, &exe, 9, 0xcafe, 0x7200);
    std::fs::remove_dir_all(&root).unwrap();
}

#[test]
fn disc_runs_no_guessed_version_of_conflicting_later_programs() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-overlap-later");
    let image = root.join("later.iso");
    relift_cache::write_if_changed(&image, &two_later_disc(0x7000)).unwrap();
    let exe = compile(&root, &image, &handoff_rom(false));
    let report = std::fs::read_to_string(exe.with_file_name("bios-discovery.txt")).unwrap();
    assert!(!report.contains("Sub CDC load:"));
    let out = run_probe_exe(&root, &exe, "160");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        !out.status.success() && err.contains("missed code") && err.contains("0x7000"),
        "{err}"
    );
    std::fs::remove_dir_all(&root).unwrap();
}

#[test]
fn disc_runs_code_loaded_later_by_sub_cdc_dma() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-segacd-later-cdc");
    let image = root.join("later.iso");
    relift_cache::write_if_changed(&image, &cdc_later_disc()).unwrap();
    let exe = compile(&root, &image, &handoff_rom(false));
    let report = std::fs::read_to_string(exe.with_file_name("bios-discovery.txt")).unwrap();
    assert!(report.contains("Sub CDC load: sector 8, size 8, entry 007000"));
    let out = run_probe_exe(&root, &exe, "96");
    success(&out);
    let ram = std::fs::read(root.join("ram.bin")).unwrap();
    assert_eq!(
        &ram[0x1000..0x1004],
        &[0xbe, 0xef, 0x12, 0x31],
        "last Sub checkpoint: {:?}",
        &ram[0x1010..0x1012]
    );
    check_later_mutation(&root, &exe, 8, 0xbeef, 0x7000);
    std::fs::remove_dir_all(&root).unwrap();
}

fn check_later_mutation(root: &Path, exe: &Path, sector: usize, expected: u16, pc: u32) {
    let build = exe.parent().unwrap();
    let launcher = std::fs::read_to_string(build.join("c/launcher.c")).unwrap();
    let (_, asset) = launcher.split_once(".disc_asset = \"").unwrap();
    let (asset, _) = asset.split_once('"').unwrap();
    assert!(asset.starts_with("segacd-") && asset.ends_with(".sectors"));
    let asset = build.join(asset);
    let mut packed = std::fs::read(&asset).unwrap();
    let operand = sector * (2352 + 1 + 96) + 18;
    assert_eq!(&packed[operand..operand + 2], &expected.to_be_bytes());
    packed[operand..operand + 2].copy_from_slice(&0x5a5au16.to_be_bytes());
    relift_cache::write_if_changed(&asset, &packed).unwrap();
    let out = run_probe_exe(root, exe, "160");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "stale code ran: {err}");
    assert!(
        err.contains(&format!("later disc SP bytes do not match at {pc:#x}")),
        "{err}"
    );
}

fn execute_probe(root: &Path, image: &Path, rom: &[u8]) -> std::process::Output {
    let exe = compile(root, image, rom);
    run_probe_exe(root, &exe, "24")
}

fn run_probe_exe(root: &Path, exe: &Path, frames: &str) -> std::process::Output {
    relift_proc::command(exe)
        .args([
            "--headless",
            "--frames",
            frames,
            "--dump-ram",
            "ram.bin",
            "--save",
            "backup.bin",
        ])
        .current_dir(root)
        .env("RELIFT_REPORT_DIR", root)
        .output()
        .unwrap()
}

fn run_probe(root: &Path, image: &Path, rom: &[u8]) -> Vec<u8> {
    let out = execute_probe(root, image, rom);
    assert!(
        !String::from_utf8_lossy(&out.stderr).contains("missed code"),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    success(&out);
    std::fs::read(root.join("ram.bin")).unwrap()
}
