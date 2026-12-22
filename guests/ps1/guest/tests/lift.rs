//! The clang-built test PS-EXE (`cpus/mips/tests/ps1exe`) lifted to C: the
//! files compile as C against the runtime headers, and twins are emitted
//! only where a computed jump or a load reaches them.

use std::path::PathBuf;

use relift_ps1::program::{Exe, lift, twin_regs};

fn exe() -> Exe {
    let p = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../cpus/mips/tests/ps1exe/t.exe"
    );
    Exe::parse(&std::fs::read(p).expect("reads t.exe")).expect("a PS-EXE")
}

#[test]
fn reports_discovery_for_the_current_round() {
    let mut visits = Vec::new();
    let l = relift_ps1::program::lift_with_progress(&exe(), true, &mut |round, event| {
        if let relift_analyze::Progress::Found { entries, explored } = event {
            visits.push((round, entries, explored));
        }
    });
    assert_eq!(visits.first().map(|v| (v.0, v.2)), Some((1, 1)));
    let &(_, entries, explored) = visits.last().unwrap();
    assert_eq!(entries, explored);
    assert!(entries >= l.functions);
}

#[test]
fn the_test_exe_lifts_with_every_instruction() {
    let e = exe();
    let l = lift(&e, true);
    assert_eq!(l.failed, 0, "{:?}", l.failures);
    assert!(l.plain > 20, "{} instructions", l.plain);
    assert!(l.functions >= 2);
    assert!(!l.output.files.is_empty());
}

/// Takes about two minutes: the unbounded lift has 300,000 instructions.
#[test]
#[ignore = "two minutes: lifts a twin of every word for every register"]
fn twins_only_where_a_load_or_a_computed_jump_reaches() {
    let e = exe();
    let bounded = lift(&e, true);
    let all = lift(&e, false);
    assert!(!twin_regs(&e).is_empty());
    assert!(bounded.twin < all.twin, "{} vs {}", bounded.twin, all.twin);
    assert!(bounded.c_bytes < all.c_bytes);
    let code = 4 * bounded.plain;
    eprintln!(
        "C bytes per guest byte (the prelude header not counted), over {code} bytes of lifted code: bounded twins {:.0} ({} instructions, {} of them twins); a twin of every word for every register {:.0} ({} instructions, {} twins)",
        bounded.c_bytes as f64 / code as f64,
        bounded.plain + bounded.twin,
        bounded.twin,
        all.c_bytes as f64 / code as f64,
        all.plain + all.twin,
        all.twin
    );
}

#[test]
fn the_emitted_c_passes_clang_syntax_only() {
    let e = exe();
    let l = lift(&e, true);
    let dir: PathBuf = std::env::var_os("RELIFT_PS1_C_OUT")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1c"));
    std::fs::create_dir_all(&dir).expect("makes the output dir");
    for f in &l.output.files {
        relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let rt = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime");
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        let out = relift_proc::command("clang")
            .args([
                "-std=c11",
                "-fsyntax-only",
                "-Wall",
                "-Werror",
                "-Wno-unused-label",
            ])
            .arg(format!("-I{rt}/core/include"))
            .arg(format!("-I{rt}/cpus/r3000a/include"))
            .arg(format!("-I{rt}/guests/ps1/run/include"))
            .arg(format!("-I{}", dir.display()))
            .arg(dir.join(&f.name))
            .output()
            .expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            f.name,
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

/// The test PS-EXE lifted to C, built with the runtime's libraries and run:
/// its stores report the list sum (23), the GTE SQR result (900) and the
/// marker 0xC0FFEE, through lifted code on the runtime, not the IR
/// interpreter.
#[test]
fn the_test_exe_runs_on_the_runtime_with_the_expected_results() {
    let text = run_on_runtime("t", None);
    assert!(text.contains("run: 23 900 0xC0FFEE"), "{text}");
}

/// Writes a one-track Mode 2 disc of 30 sectors whose sector at position
/// p holds data bytes `(p + i) & 0xFF`, and its cue sheet; returns the
/// sheet's path.
fn test_disc(dir: &std::path::Path) -> PathBuf {
    let bcd = |v: u32| (((v / 10) << 4) | (v % 10)) as u8;
    let mut bin = Vec::new();
    for i in 0..30u32 {
        let pos = 150 + i;
        let mut s = vec![0u8; 2352];
        s[1..11].fill(0xFF);
        s[12] = bcd(pos / 4500);
        s[13] = bcd(pos / 75 % 60);
        s[14] = bcd(pos % 75);
        s[15] = 2;
        s[18] = 8;
        s[22] = 8;
        for (j, b) in s[24..24 + 0x800].iter_mut().enumerate() {
            *b = (pos as usize + j) as u8;
        }
        if pos == 154 {
            // The license text a console checks before it reads the disc.
            let text = b"          Licensed  by          Sony Computer Entertainment Inc.";
            s[24..24 + text.len()].copy_from_slice(text);
        }
        bin.extend_from_slice(&s);
    }
    relift_cache::write_if_changed(&dir.join("d.bin"), &bin).expect("writes the bin");
    let cue = dir.join("d.cue");
    relift_cache::write_if_changed(
        &cue,
        b"FILE \"d.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n",
    )
    .expect("writes the cue");
    cue
}

/// The clang-built cd.exe on the runtime with the test disc: Setloc
/// 00:02:05, ReadN, the first sector's 2048 bytes read from RDDATA, Pause;
/// it reports the first data word (bytes 155 to 158), the bytes' sum
/// (each value eight times: 261120) and the marker, through lifted code
/// polling the CD-ROM controller's registers.
#[test]
fn the_cd_exe_reads_a_sector_on_the_runtime() {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1cd");
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let cue = test_disc(&dir);
    let text = run_on_runtime("cd", Some(&cue));
    assert!(text.contains("run: 2661129371 261120 0xC0FFEE"), "{text}");
}

/// The clang-built gpu.exe on the runtime: it sets the display to 320x240,
/// fills the screen, draws a Gouraud triangle, a flat and a
/// semi-transparent rectangle and a line through GP0; the harness writes
/// the displayed picture to a PNG (target/tmp/ps1run-gpu/screen.png) and
/// the test checks pixels the commands define exactly: the fill (0x40 blue
/// becomes 15-bit 8, shown as 0x42), the opaque rectangle's green (C0h,
/// 15-bit 24, shown as 0xC6), the semi-transparent rectangle's average
/// with the fill ((0+31)/2, (0+31)/2, (8+31)/2 = 15, 15, 19), the line's
/// white end, and a triangle pixel that is no longer the fill.
#[test]
fn the_gpu_exe_draws_on_the_runtime() {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1run-gpu");
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let png = dir.join("screen.png");
    let text = run_on_runtime_args("gpu", &["-".as_ref(), png.as_os_str()]);
    assert!(text.contains("run: 1 2 0xC0FFEE"), "{text}");
    assert!(text.contains("display: 320x240"), "{text}");
    let bytes = std::fs::read(&png).expect("reads the screenshot");
    assert!(bytes.starts_with(b"\x89PNG"), "a PNG");
    let raw = std::fs::read(dir.join("screen.png.rgb")).expect("reads the raw picture");
    let px = |x: usize, y: usize| {
        let i = (y * 320 + x) * 3;
        [raw[i], raw[i + 1], raw[i + 2]]
    };
    let wide = |c: u8| (c << 3) | (c >> 2);
    assert_eq!(px(300, 230), [0, 0, wide(8)]);
    assert_eq!(px(12, 12), [0, wide(24), 0]);
    assert_eq!(px(110, 215), [wide(15), wide(15), wide(19)]);
    assert_eq!(px(319, 0), [0xFF, 0xFF, 0xFF]);
    assert_ne!(px(160, 150), [0, 0, wide(8)]);
}

/// The clang-built spu.exe on the runtime: it uploads ADPCM blocks through
/// the FIFO, sets four voices (ADSR, sweep, noise, pitch modulation) and
/// keys them on (spu1 to spu4 key one voice each), runs a delay loop, then
/// stores the marker; spurel and spurel1 to spurel4 key voices off in
/// attack, decay and sustain and on again during release. The harness binaries it leaves
/// (target/tmp/ps1run-<name>/ps1run) are what
/// `check/oracle/mednafen/spu-compare.py` runs against the Mednafen oracle.
#[test]
fn the_spu_exes_run_on_the_runtime() {
    for name in [
        "spu", "spu1", "spu2", "spu3", "spu4", "spurel", "spurel1", "spurel2", "spurel3", "spurel4",
    ] {
        let text = run_on_runtime(name, None);
        assert!(text.contains("run: 1 2 0xC0FFEE"), "{name}: {text}");
    }
}

/// The SIO0 test program (`cpus/mips/tests/ps1exe/sio.c`): pad reads,
/// memory card writes and reads, bad checksum, bad sector, Get ID, an
/// invalid command and the empty port and slot run to the marker; then a
/// poll that acknowledges IRQ7 at once, while /ACK is still low, exchanges
/// 6 bytes with the pad on port 1 (psx-spx's re-trigger fires on the last
/// byte) and 1 with the empty port 2 (the words stored before the marker). The
/// harness it leaves is what `check/oracle/mednafen/sio-compare.py` runs
/// against the Mednafen oracle.
#[test]
fn the_sio_exe_runs_on_the_runtime() {
    let text = run_on_runtime("sio", None);
    assert!(text.contains("run: 6 1 0xC0FFEE"), "{text}");
}

/// PSn00bSDK's SPI pad driver (`examples/io/pads/spi.c`, MPL-2.0, run on
/// real consoles), built unchanged with a small harness outside the
/// repository (its licence is not one relift takes in), named by
/// `RELIFT_PS1_PSN00B_EXE`: over 4 polls of each port it gets 4 bytes
/// (41h 5Ah and the buttons) from the pad on port 1 and none from port 2.
/// Without the variable it prints a note and checks nothing.
#[test]
fn psn00b_pad_driver_on_the_runtime() {
    let Some(exe) = std::env::var_os("RELIFT_PS1_PSN00B_EXE") else {
        eprintln!("skip: RELIFT_PS1_PSN00B_EXE not set; PSn00bSDK pad driver not run");
        return;
    };
    let text = run_exe_on_runtime("psn00bpad", std::path::Path::new(&exe), &[]);
    assert!(
        text.contains(&format!("run: {} {} 0xC0FFEE", 0x5A4104u32, 0)),
        "{text}"
    );
}

/// The kernel in C (`runtime/guests/ps1/run/kernel.c`): `kern.exe` calls
/// the A0h and B0h vectors through Psy-Q's stubs (FlushCache,
/// ChangeClearPad, OpenEvent, EnableEvent, DisableEvent, DeliverEvent,
/// TestEvent, CloseEvent) and Enter/ExitCriticalSection. The low 12 bits
/// of the first word report the event lifecycle; bits 12 and 13 report
/// WaitEvent/UnDeliverEvent and the timer target, IRQ mask, read and restart.
/// The second word reports the critical section and event return values.
/// coverage: ps1/modes bios.A0.44 bios.B0.02 bios.B0.03 bios.B0.04 bios.B0.05 bios.B0.06 bios.B0.07 bios.B0.08 bios.B0.0A bios.B0.0B bios.B0.20 bios.SYS.01 bios.SYS.02
#[test]
fn the_kernel_calls_run_on_the_runtime() {
    let text = run_on_runtime("kern", None);
    assert!(text.contains("run: 13041 251 0xC0FFEE"), "{text}");
}

/// BIOS puts(0) prints exactly "<NULL>". GPU_cw(GP0 NOP) clears stale $v0
/// to 0 and preserves $s0. The remaining result bits check heap metadata,
/// a zero return from longjmp, and the memory, string, random and TTY helpers.
/// coverage: ps1/modes bios.A0.13 bios.A0.14 bios.A0.15 bios.A0.17 bios.A0.19 bios.A0.1B bios.A0.25 bios.A0.26 bios.A0.27 bios.A0.28 bios.A0.2A bios.A0.2B bios.A0.2C bios.A0.2D
/// coverage: ps1/modes bios.A0.2F bios.A0.30 bios.A0.33 bios.A0.34 bios.A0.39 bios.A0.3C bios.A0.3E bios.A0.3F bios.B0.3C bios.B0.3D bios.B0.3F
#[test]
fn bios_null_puts_and_gpu_cw_follow_their_abi() {
    let text = run_on_runtime("libc", None);
    assert_eq!(
        (
            text.contains("[<NULL>]{abcd:7}"),
            text.contains("run: 255 4660 0xC0FFEE"),
        ),
        (true, true),
        "{text}"
    );
}

/// A dense switch (`jt.exe`): clang's bounds check, `sll; lui; addu; lw`,
/// the load delay's `nop`, and `jr` through a table. The load's delay twin
/// sits at another address than the word before the `jr`, and discovery
/// finds the table's targets through it (one used to stop the guest at the
/// first case). It reports the fold `sum * 3 + pick(i)` over inputs 0 to 9
/// (486786) and the default case (1).
#[test]
fn a_jump_table_behind_a_load_delay_is_resolved() {
    let text = run_on_runtime("jt", None);
    assert!(text.contains("run: 486786 1 0xC0FFEE"), "{text}");
}

/// A GCC-style switch (`jt2.exe`): the bound check's branch carries the
/// table offset's `sll` in its delay slot, and the table jump follows a
/// load delay. Discovery runs the branch block with the body to find the
/// index. Reports the fold `sum * 7 + pick(i)` (228348) and the default (1).
#[test]
fn a_jump_table_whose_offset_is_set_in_a_branch_delay_slot_is_resolved() {
    let text = run_on_runtime("jt2", None);
    assert!(text.contains("run: 228348 1 0xC0FFEE"), "{text}");
}

/// Callbacks in a data table, called through a computed `jalr` (`fp.exe`):
/// their addresses appear nowhere in the code, so discovery takes the data
/// words that point at a function's frame setup as entries. Reports the fold
/// `sum * 5 + f[i](i + 10)` (792), and a callback whose address is only
/// built in code (`lui; addiu`) and handed to a function: 4 + 100.
#[test]
fn function_pointers_stored_in_data_are_entries() {
    let text = run_on_runtime("fp", None);
    assert!(text.contains("run: 792 104 0xC0FFEE"), "{text}");
}

/// The kernel's interrupt chains (`irq.exe`): SysEnqIntRP puts a handler in
/// priority chain 1, timer 2 raises IRQ6 every 2000 cycles, and the
/// handler (run in C by the kernel exception, the interrupted loop's
/// registers restored afterwards) acknowledges it and returns nonzero, so
/// the chain element's second function runs too. After three interrupts
/// SysDeqIntRP removes the element. Reports 3 hits and 1 | 3 << 8 (removed,
/// second function ran three times). The custom exception exit then runs
/// once and returns from the exception; restoring the default makes the
/// next interrupt use the chain again. The initial calls verify host frame
/// depth does not grow on repeated returns.
/// coverage: ps1/modes bios.C0.02 bios.C0.03 bios.B0.17 bios.B0.18 bios.B0.19
#[test]
fn the_kernel_runs_interrupt_chains() {
    let text = run_on_runtime("irq", None);
    assert!(text.contains("run: 259 769 0xC0FFEE"), "{text}");
}

/// The kernel's default vblank handling (`vb.exe`): events of class
/// F2000003h spec 2 (root counter 3) and F0000001h spec 2 and 1000h (IRQ0)
/// are opened in mode 2000h, interrupts and I_MASK bit 0 are enabled, and
/// the program polls TestEvent until ten vblanks delivered the first. The
/// console BIOS under the Mednafen oracle gives ten, and none of the other
/// two (`ext` run: RAM words 10, 0, 0). Reports 10 and 0.
#[test]
fn the_default_vblank_handler_delivers_root_counter_3() {
    let text = run_on_runtime("vb", None);
    assert!(text.contains("run: 10 0 0xC0FFEE"), "{text}");
}

#[test]
fn frame_log_records_the_picture_at_each_vblank_through_the_limit() {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1run-frame-log");
    let path = dir.join("frames.log");
    let shot = dir.join("frame.png");
    let exe = fixture_exe("vb");
    let bin = build_runtime_harness("frame-log", &exe);
    let _ = std::fs::remove_file(&path);
    let out = relift_proc::command(bin)
        .arg(exe)
        .arg("-")
        .arg(&shot)
        .env("RELIFT_PS1_FRAME_LOG", &path)
        .env("RELIFT_PS1_FRAME_LIMIT", "3")
        .output()
        .expect("runs the harness");
    assert!(out.status.success(), "{out:?}");
    let log = std::fs::read_to_string(path).expect("writes the vblank log");
    let rows: Vec<Vec<&str>> = log
        .lines()
        .map(|s| s.split_whitespace().collect())
        .collect();
    assert_eq!(rows.len(), 3, "{log}");
    let mut cycle = 0;
    for (i, row) in rows.iter().enumerate() {
        assert_eq!(row.len(), 5, "{log}");
        assert_eq!(row[0].parse::<usize>().expect("frame"), i + 1);
        let next = row[1].parse::<u64>().expect("cycle");
        assert!(next > cycle, "{log}");
        cycle = next;
    }
    let row = &rows[2];
    let rgb = std::fs::read(shot.with_extension("png.rgb")).expect("dumps the final RGB picture");
    let (w, h) = row[2].split_once('x').expect("geometry");
    let pixels = w.parse::<usize>().expect("width") * h.parse::<usize>().expect("height");
    assert!(pixels > 0);
    assert_eq!(rgb.len(), pixels * 3);
    let luma: u64 = rgb
        .as_chunks::<3>()
        .0
        .iter()
        .map(|p| (u64::from(p[0]) * 299 + u64::from(p[1]) * 587 + u64::from(p[2]) * 114) / 1000)
        .sum();
    assert_eq!(row[3], format!("{:.3}", luma as f64 / pixels as f64));
    let hash = rgb.iter().fold(2166136261u32, |h, &b| {
        (h ^ u32::from(b)).wrapping_mul(16777619)
    });
    assert_eq!(row[4], format!("{hash:08x}"));
}

/// A switch whose bound check's branch has a store in its delay slot
/// (`jt3.exe`, a spill the compiler scheduled there): discovery runs the
/// check, which used to fault on the store, and resolves the table. Reports
/// the fold `sum * 7 + pick(i)` (228348) and the default (1).
#[test]
fn a_jump_table_whose_bound_check_stores_in_a_delay_slot_is_resolved() {
    let text = run_on_runtime("jt3", None);
    assert!(text.contains("run: 228348 1 0xC0FFEE"), "{text}");
}

/// The kernel's card function slots (`card.exe`): GetB0Table's entry 91
/// points at a kernel struct, and the functions at +2180 and +2196 (which a
/// libcard init keeps and jumps through) answer 0. Reports 7 (struct found,
/// both calls returned 0).
/// coverage: ps1/modes bios.B0.57
#[test]
fn the_kernel_card_slots_answer() {
    let text = run_on_runtime("card", None);
    assert!(text.contains("run: 7 0 0xC0FFEE"), "{text}");
}

fn check_card_probe(name: &str, bits: u32, previous: &[u32]) {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-image"));
    std::fs::create_dir_all(&dir).unwrap();
    let image = dir.join("slot0.mcd");
    if image.try_exists().unwrap() {
        std::fs::remove_file(&image).unwrap();
    }
    let exe = fixture_exe(name);
    let bin = build_runtime_harness(name, &exe);
    for byte in previous {
        let text = run_runtime_harness(
            &bin,
            &exe,
            &["-".as_ref(), "-".as_ref(), image.as_os_str(), "-".as_ref()],
        );
        assert!(
            text.contains(&format!("run: {bits} {byte} 0xC0FFEE")),
            "{name}: {text}"
        );
        assert!(!text.contains("test card flush failed"), "{text}");
    }
}

#[test]
fn bios_card_reads_before_new_card_and_persists_sector_writes() {
    check_card_probe("card2", 0x1da, &[0, 0xab]);
}

#[test]
fn bios_card_delivers_sector_and_file_events_in_distinct_classes_and_frames() {
    check_card_probe("card4", 0x7ff, &[0]);
}

#[test]
fn bios_card_undelete_byte_io_absent_multitap_and_async_completion() {
    check_card_probe("card5", 0x3fffff, &[0]);
}

/// One guest creates independent persistent BIOS saves in both slots. A
/// fresh process reopens the same images, then erases the saves. A third
/// process leaves slot 2 empty. Each phase reports its first failed check.
/// coverage: ps1/modes bios.A0.00 bios.A0.01 bios.A0.02 bios.A0.03 bios.A0.04 bios.A0.08 bios.A0.09 bios.A0.55 bios.A0.70 bios.A0.AB
/// coverage: ps1/modes bios.B0.32 bios.B0.33 bios.B0.34 bios.B0.35 bios.B0.36 bios.B0.41 bios.B0.42 bios.B0.43 bios.B0.44 bios.B0.45 bios.B0.46 bios.B0.4A bios.B0.4B bios.B0.4C bios.B0.4E bios.B0.4F bios.B0.54
#[test]
fn bios_card_files_share_the_sio_image_and_persist() {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1run-bu");
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let slots = [dir.join("slot0.mcd"), dir.join("slot1.mcd")];
    for p in &slots {
        match std::fs::remove_file(p) {
            Ok(()) => (),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => panic!("cannot remove test image {p:?}: {e}"),
        }
    }
    // Slot 1 begins unformatted and nonzero: a stubbed format cannot pass.
    relift_cache::write_if_changed(&slots[0], &vec![0xCC; 128 * 1024])
        .expect("seeds an unformatted card");
    let exe = fixture_exe("bu");
    let bin = build_runtime_harness("bu", &exe);
    let run = |phase: &str, slot1: &std::ffi::OsStr| {
        let text = run_runtime_harness(
            &bin,
            &exe,
            &[
                "-".as_ref(),
                "-".as_ref(),
                slots[0].as_os_str(),
                slot1,
                phase.as_ref(),
            ],
        );
        assert!(text.contains(&format!("run: 0 {phase} 0xC0FFEE")), "{text}");
        assert!(!text.contains("test card flush failed"), "{text}");
    };
    run("1", slots[1].as_os_str());
    assert_eq!(std::fs::metadata(&slots[0]).unwrap().len(), 128 * 1024);
    assert_eq!(std::fs::metadata(&slots[1]).unwrap().len(), 128 * 1024);
    run("2", slots[1].as_os_str());
    for p in &slots {
        assert_eq!(
            std::fs::read(p).unwrap()[128],
            0xA1,
            "deleted save in {p:?}"
        );
    }
    run("3", "-".as_ref());
}

/// In-memory card operations exercise descriptor isolation, invalidation after
/// erase, stale vblank latches, IRQ-context start, and same-buffer replacement.
#[test]
fn bios_card_rejects_stale_requests_and_preserves_console_fds() {
    run_card_phases("bu-lifecycle", &["4", "5", "6", "7", "8"]);
}

/// Actual raw SIO writes cannot retarget active BIOS descriptors or be lost
/// to a conflicting queued BIOS write. Nonoverlapping writes still both
/// complete on the shared image, and overlong card names notify on failure.
#[test]
fn bios_card_raw_writes_cannot_retarget_or_race_a_bios_file() {
    run_card_phases("bu-conflicts", &["9", "10", "11", "12", "13", "14"]);
}

/// Count conflict-check invocations, rather than trying to time a short
/// transfer. ELF wrapping is specific to Linux; bu.exe exercises the
/// resulting behavior on other hosts too.
#[cfg(target_os = "linux")]
#[test]
fn bios_card_skips_sector_checks_without_new_raw_activity() {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1-card-checks");
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let bin = dir.join("checks");
    let mut cc = runtime_compiler();
    cc.arg("-Wl,--wrap=rl_ps1_card_raw_changed")
        .arg(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/card_checks.c"));
    link_runtime(cc, &bin);
    let out = relift_proc::command(&bin)
        .output()
        .expect("runs card checks");
    eprint!("{}", String::from_utf8_lossy(&out.stdout));
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
}

/// coverage: ps1/modes bios.A0.AC bios.A0.AD bios.A0.AF bios.B0.4D bios.B0.50 bios.B0.58 bios.B0.5C bios.B0.5D bios.C0.1A bios.C0.1D
#[test]
fn bios_card_control_entries() {
    let exe = fixture_exe("cardctl");
    let bin = build_runtime_harness("cardctl", &exe);
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1-cardctl");
    std::fs::create_dir_all(&dir).unwrap();
    let blank = dir.join("blank.mcd");
    relift_cache::write_if_changed(&blank, &vec![0xCC; 128 * 1024]).unwrap();
    let mut failures = Vec::new();
    for phase in ["1", "2", "3", "4", "5"] {
        let slot0 = if phase == "4" {
            blank.as_os_str()
        } else {
            "".as_ref()
        };
        let text = run_runtime_harness(
            &bin,
            &exe,
            &[
                "-".as_ref(),
                "-".as_ref(),
                slot0,
                "-".as_ref(),
                phase.as_ref(),
                if phase == "5" { "1" } else { "0" }.as_ref(),
            ],
        );
        if !text.contains(&format!("run: 0 {phase} 0xC0FFEE")) {
            failures.push(format!("phase {phase}: {text}"));
        }
    }
    assert!(failures.is_empty(), "{}", failures.join("\n"));
    let contents = std::fs::read(blank).unwrap();
    assert_eq!(&contents[..2], b"MC");
    assert!(contents[36 * 128..].iter().all(|&byte| byte == 0xCC));
}

fn run_card_phases(name: &str, phases: &[&str]) {
    let exe = fixture_exe("bu");
    let bin = build_runtime_harness(name, &exe);
    let mut failures = Vec::new();
    for &phase in phases {
        let frame = if phase == "8" { "2" } else { "0" };
        let args = ["-", "-", "", "-", phase, frame].map(std::ffi::OsStr::new);
        let text = run_runtime_harness(&bin, &exe, &args);
        if !text.contains(&format!("run: 0 {phase} 0xC0FFEE")) {
            failures.push(format!("phase {phase}: {text}"));
        }
    }
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}

/// ChangeClearRCnt(3, flag) (`vb2.exe`): the flag is the kernel's own
/// acknowledge of IRQ0 after the program's elements, 1 at start. A
/// priority 1 element that acknowledges on every second call is called
/// twice per vblank with flag 0 and once with flag 1; ten root counter 3
/// events arrive in ten vblanks either way. The console BIOS under the
/// Mednafen oracle gives events 10 and 10, calls 20 and 10, old flags 1
/// and 0 (`ext` run: RAM words 10, 20, 10, 10, 1, 0). A game's own
/// interrupt dispatcher reads I_STAT bit 0 after the chain, so without
/// this its vblank callback was missed on most frames.
/// coverage: ps1/modes bios.C0.0A
#[test]
fn change_clear_rcnt_leaves_irq0_to_the_program() {
    let text = run_on_runtime("vb2", None);
    assert!(
        text.contains(&format!(
            "run: {} {} 0xC0FFEE",
            10 | 10 << 8 | 1 << 16,
            20 | 10 << 8
        )),
        "{text}"
    );
}

/// A homebrew game's PS-EXE (named by `RELIFT_PS1_HOMEBREW_EXE`, its disc
/// by `RELIFT_PS1_HOMEBREW_CUE`; with `RELIFT_PS1_HOMEBREW_C_OUT` it only
/// writes the lifted C there) lifted and run on the runtime until it
/// stops; prints what the harness reports. Without the variable it prints
/// a note and checks nothing. The game's licence decides where it lives:
/// outside the repository.
#[test]
fn homebrew_game_on_the_runtime() {
    let Some(exe) = std::env::var_os("RELIFT_PS1_HOMEBREW_EXE") else {
        eprintln!("skip: RELIFT_PS1_HOMEBREW_EXE not set; no homebrew game run");
        return;
    };
    if let Some(out) = std::env::var_os("RELIFT_PS1_HOMEBREW_C_OUT") {
        // Lift only: the emitted C goes to that folder, for a build elsewhere.
        let e = Exe::parse(&std::fs::read(&exe).expect("reads the exe")).expect("a PS-EXE");
        let l = lift(&e, true);
        eprintln!("{} words did not lift (data the walk reached)", l.failed);
        std::fs::create_dir_all(&out).expect("makes the dir");
        for f in &l.output.files {
            relift_cache::write_if_changed(&PathBuf::from(&out).join(&f.name), f.text.as_bytes())
                .expect("writes");
        }
        return;
    }
    let cue = std::env::var_os("RELIFT_PS1_HOMEBREW_CUE").unwrap_or_else(|| "-".into());
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1run-homebrew");
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let png = dir.join("screen.png");
    let text = run_exe_on_runtime(
        "homebrew",
        std::path::Path::new(&exe),
        &[cue.as_os_str(), png.as_os_str()],
    );
    eprintln!("{text}");
    assert!(text.contains("run:"), "{text}");
}

/// The MDEC test program (`cpus/mips/tests/ps1exe/mdec.c`): eight decodes
/// (mono 4- and 8-bit, colour 15- and 24-bit, qscales 0 to 63, fed and read
/// by the CPU or by DMA0 and DMA1) run to the marker. The harness it leaves
/// is what `check/oracle/mednafen/mdec-compare.py` runs against the
/// Mednafen oracle.
#[test]
fn the_mdec_exe_runs_on_the_runtime() {
    let text = run_on_runtime("mdec", None);
    assert!(text.contains("run: 1 2 0xC0FFEE"), "{text}");
}

#[test]
fn sio1_widths_and_reset_run_on_lifted_code() {
    let text = run_on_runtime("sio1", None);
    assert!(text.contains("run: 261 3 0xC0FFEE"), "{text}");
}

/// Lifts `cpus/mips/tests/ps1exe/<name>.exe`, builds it with the runtime
/// and the harness, runs it (with the disc whose cue sheet is given) and
/// returns its stdout and stderr.
fn run_on_runtime(name: &str, cue: Option<&std::path::Path>) -> String {
    match cue {
        Some(c) => run_on_runtime_args(name, &[c.as_os_str()]),
        None => run_on_runtime_args(name, &[]),
    }
}

fn fixture_exe(name: &str) -> PathBuf {
    PathBuf::from(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../cpus/mips/tests/ps1exe"
    ))
    .join(format!("{name}.exe"))
}

/// [`run_on_runtime`] with the harness's arguments after the PS-EXE given.
fn run_on_runtime_args(name: &str, args: &[&std::ffi::OsStr]) -> String {
    run_exe_on_runtime(name, &fixture_exe(name), args)
}

/// The runtime libraries the harnesses link, built once per test process
/// into one folder that every test shares.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| {
        let rt = PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime"));
        let build = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1run-rtb");
        let libs: Vec<PathBuf> = [
            "librelift_core.a",
            "librelift_ps1_run.a",
            "librelift_ps1.a",
            "librelift_r3000a.a",
        ]
        .iter()
        .map(|n| build.join(n))
        .collect();
        let mk = relift_proc::command("make")
            .arg("-C")
            .arg(&rt)
            .arg("-j2")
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

/// The host libraries the runtime's archives need on this host (MoltenVK
/// on macOS), from the runtime Makefile's `print-ldlibs`.
fn host_ldlibs() -> Vec<String> {
    let rt = PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime"));
    let out = relift_proc::command("make")
        .arg("-s")
        .arg("-C")
        .arg(&rt)
        .arg("print-ldlibs")
        .output()
        .expect("runs make");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stdout)
        .split_whitespace()
        .map(str::to_owned)
        .collect()
}

/// [`run_on_runtime_args`] for the PS-EXE at `exe_path`.
fn run_exe_on_runtime(name: &str, exe_path: &std::path::Path, args: &[&std::ffi::OsStr]) -> String {
    let bin = build_runtime_harness(name, exe_path);
    run_runtime_harness(&bin, exe_path, args)
}

fn build_runtime_harness(name: &str, exe_path: &std::path::Path) -> PathBuf {
    let e = Exe::parse(&std::fs::read(exe_path).expect("reads the exe")).expect("a PS-EXE");
    let l = lift(&e, true);
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("ps1run-{name}"));
    std::fs::create_dir_all(&tmp).expect("makes the dir");
    for f in &l.output.files {
        relift_cache::write_if_changed(&tmp.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let bin = tmp.join("ps1run");
    let mut cc = runtime_compiler();
    cc.arg(format!("-I{}", tmp.display()))
        .arg(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/harness.c"));
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        cc.arg(tmp.join(&f.name));
    }
    link_runtime(cc, &bin);
    bin
}

fn runtime_compiler() -> std::process::Command {
    let rt = PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime"));
    let mut cc = relift_proc::command("clang");
    cc.args([
        "-std=c11",
        "-O1",
        "-D_GNU_SOURCE",
        "-Wall",
        "-Wno-unused-label",
    ])
    .arg(format!("-I{}", rt.join("core/include").display()))
    .arg(format!("-I{}", rt.join("core").display()))
    .arg(format!("-I{}", rt.join("cpus/r3000a/include").display()))
    .arg(format!("-I{}", rt.join("cpus/r3000a").display()))
    .arg(format!("-I{}", rt.join("guests/ps1").display()))
    .arg(format!("-I{}", rt.join("guests/ps1/run").display()))
    .arg(format!("-I{}", rt.join("guests/ps1/run/include").display()));
    cc
}

fn link_runtime(mut cc: std::process::Command, bin: &std::path::Path) {
    let libs = runtime_libs();
    cc.args(libs)
        .args(libs)
        .args(host_ldlibs())
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(bin);
    let out = cc.output().expect("runs clang");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
}

fn run_runtime_harness(
    bin: &std::path::Path,
    exe_path: &std::path::Path,
    args: &[&std::ffi::OsStr],
) -> String {
    let mut child = relift_proc::command(bin)
        .arg(exe_path)
        .args(args)
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .expect("runs");
    let start = std::time::Instant::now();
    while child.try_wait().expect("waits").is_none() {
        if start.elapsed() > std::time::Duration::from_secs(120) {
            child.kill().expect("stops the harness after 120 s");
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    let out = child.wait_with_output().expect("reads its output");
    format!(
        "stdout {} stderr {}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    )
}

/// Lifts every PS-EXE under `RELIFT_PS1_SUITE_DIR` (the ps1-tests release,
/// MIT, fetched into the lane or CI work dir, never committed) to
/// `RELIFT_PS1_SUITE_OUT/<path with / as _>/`, for `check/ps1-tests/run.sh`
/// to build and run. Without the variables it prints a note and checks
/// nothing.
#[test]
fn ps1_tests_suite_lifts() {
    let (Some(dir), Some(out)) = (
        std::env::var_os("RELIFT_PS1_SUITE_DIR"),
        std::env::var_os("RELIFT_PS1_SUITE_OUT"),
    ) else {
        eprintln!("skip: RELIFT_PS1_SUITE_DIR and RELIFT_PS1_SUITE_OUT not set");
        return;
    };
    let mut exes = Vec::new();
    let mut todo = vec![PathBuf::from(&dir)];
    while let Some(d) = todo.pop() {
        for e in std::fs::read_dir(&d).expect("reads the dir").flatten() {
            let p = e.path();
            if p.is_dir() {
                todo.push(p);
            } else if p.extension().is_some_and(|x| x == "exe")
                && !p.to_string_lossy().contains("/tools/")
            {
                exes.push(p);
            }
        }
    }
    exes.sort();
    let only = std::env::var("RELIFT_PS1_SUITE_ONLY").unwrap_or_default();
    let skip = std::env::var("RELIFT_PS1_SUITE_SKIP").unwrap_or_default();
    for p in exes {
        let rel = p.strip_prefix(&dir).expect("under the dir");
        let name = rel.with_extension("").to_string_lossy().replace('/', "_");
        if !only.is_empty() && !only.split(',').any(|it| it == name) {
            continue;
        }
        let o = PathBuf::from(&out).join(&name);
        std::fs::create_dir_all(&o).expect("makes the dir");
        if skip.split(',').any(|it| it == name) {
            relift_cache::write_if_changed(&o.join("skip"), b"lift exceeds the CI budget\n")
                .expect("records skip");
            continue;
        }
        let bytes = std::fs::read(&p).expect("reads the exe");
        let e = Exe::parse(&bytes).expect("parses the PS-EXE");
        let l = lift(&e, true);
        eprintln!("{name}: {} words did not lift", l.failed);
        relift_cache::write_if_changed(&o.join("prog.exe"), &bytes).expect("copies the exe");
        for f in &l.output.files {
            relift_cache::write_if_changed(&o.join(&f.name), f.text.as_bytes()).expect("writes");
        }
    }
}
