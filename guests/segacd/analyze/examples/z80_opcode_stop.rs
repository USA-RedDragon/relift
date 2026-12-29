use std::ffi::OsString;
use std::io::Read;
use std::path::Path;
use std::process::ExitCode;

use relift_segacd_analyze::{BIOS_LEN, Config, Z80Moment, analyze};

const ZRAM_LEN: usize = 8192;
const REPORT_LIMIT: usize = 96 * 1024;
const INPUT_ERROR: &str = "{\"input_errors\":1}";

fn report_pc(report: &str) -> Option<u16> {
    let mut lines = report.lines();
    if lines.next()? != "relift stop report 1" || lines.next()? != "kind: genesis" {
        return None;
    }
    let token = lines
        .next()?
        .strip_prefix("summary: unlifted Z80 upload at 0x")?;
    if token.len() != 4
        || !token
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
    {
        return None;
    }
    let pc = u16::from_str_radix(token, 16).ok()?;
    if usize::from(pc) >= 2 * ZRAM_LEN || lines.next_back()? != "end of report" {
        return None;
    }
    let mut layer = lines.filter(|line| line.starts_with("guest layer: "));
    (layer.next()? == "guest layer: segacd" && layer.next().is_none()).then_some(pc)
}

fn pc_class(pc: u16, initial_mask: &[bool]) -> &'static str {
    let offset = usize::from(pc) % ZRAM_LEN;
    let span = initial_mask
        .iter()
        .position(|&written| written)
        .zip(initial_mask.iter().rposition(|&written| written));
    match pc {
        0 => "reset",
        0x38 => "im1",
        0x66 => "nmi",
        _ if span.is_some_and(|(start, end)| (start..=end).contains(&offset)) => {
            "inside_initial_written_span"
        }
        _ => "outside_initial_written_span",
    }
}

fn json_counts(counts: impl Iterator<Item = (&'static str, usize)>) -> String {
    counts
        .map(|(name, count)| format!("\"{name}\":{count}"))
        .collect::<Vec<_>>()
        .join(",")
}

fn inspect(rom: &[u8], stop: &str, snapshot: Option<&[u8]>) -> Option<String> {
    let pc = report_pc(stop)?;
    if rom.len() != BIOS_LEN as usize || snapshot.is_some_and(|ram| ram.len() != ZRAM_LEN) {
        return None;
    }
    let report = analyze(rom, Config::default());
    let mut reset_releases = 0;
    let mut bus_releases = 0;
    let mut distinct = Vec::new();
    for upload in &report.z80_uploads {
        if !upload.mask.contains(&true) {
            continue;
        }
        match upload.moment {
            Z80Moment::ResetRelease => reset_releases += 1,
            Z80Moment::BusRelease => bus_releases += 1,
            Z80Moment::End => continue,
        }
        let image = (upload.bytes.as_slice(), upload.mask.as_slice());
        if !distinct.contains(&image) {
            distinct.push(image);
        }
    }
    let class = pc_class(pc, distinct.first().map_or(&[], |image| image.1));
    let unsupported_writers = report
        .z80_writer_sites
        .difference(&report.z80_candidate_writer_sites)
        .count();
    let failures = &report.z80_writer_failure_counts;
    let failure_counts = json_counts(failures.counts());
    let device_counts = json_counts(failures.device_read_counts());
    let (matching, differing) = snapshot.map_or((0, 0), |ram| {
        let matching = distinct
            .iter()
            .filter(|(bytes, mask)| {
                bytes
                    .iter()
                    .zip(*mask)
                    .zip(ram)
                    .all(|((&expected, &written), &actual)| !written || expected == actual)
            })
            .count();
        (matching, distinct.len() - matching)
    });

    Some(format!(
        concat!(
            "{{\"runtime_report\":{{\"emitted_guard_entry\":1,\"guarded_opcode_mismatch\":1}},",
            "\"boot_rom_reanalysis\":{{\"pc_class\":\"{}\",",
            "\"reset_release_candidates\":{},\"bus_release_candidates\":{},\"distinct_candidates\":{},",
            "\"writer_sites_without_candidate_evidence\":{},",
            "\"writer_failure_reason_counts_can_overlap\":true,\"writer_failure_reason_counts\":{{{}}},",
            "\"failed_device_read_writer_counts\":{{{}}},\"missing_work_ram_with_unknown_write_provenance\":{},",
            "\"snapshot_supplied\":{},\"snapshot_matching_candidates\":{},\"snapshot_differing_candidates\":{}}}}}"
        ),
        class,
        reset_releases,
        bus_releases,
        distinct.len(),
        unsupported_writers,
        failure_counts,
        device_counts,
        failures.work_ram_unknown_write_provenance(),
        usize::from(snapshot.is_some()),
        matching,
        differing
    ))
}

fn read_bounded(path: &OsString, limit: usize) -> Option<Vec<u8>> {
    let path = Path::new(path);
    let metadata = std::fs::metadata(path).ok()?;
    if !metadata.is_file() || metadata.len() > limit as u64 {
        return None;
    }
    let mut bytes = Vec::new();
    std::fs::File::open(path)
        .ok()?
        .take(limit as u64 + 1)
        .read_to_end(&mut bytes)
        .ok()?;
    (bytes.len() <= limit).then_some(bytes)
}

fn from_paths(args: &[OsString]) -> Option<String> {
    let (rom, stop, snapshot) = match args {
        [rom, stop] => (rom, stop, None),
        [rom, stop, snapshot] => (rom, stop, Some(read_bounded(snapshot, ZRAM_LEN)?)),
        _ => return None,
    };
    let stop = read_bounded(stop, REPORT_LIMIT)?;
    let rom = read_bounded(rom, BIOS_LEN as usize)?;
    inspect(&rom, std::str::from_utf8(&stop).ok()?, snapshot.as_deref())
}

fn main() -> ExitCode {
    std::panic::set_hook(Box::new(|_| {
        let _ = std::io::Write::write_fmt(&mut std::io::stdout(), format_args!("{INPUT_ERROR}\n"));
        std::process::exit(2);
    }));
    let args: Vec<_> = std::env::args_os().skip(1).take(4).collect();
    if let Some(result) = from_paths(&args) {
        println!("{result}");
        ExitCode::SUCCESS
    } else {
        println!("{INPUT_ERROR}");
        ExitCode::from(2)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn report(pc: u16) -> String {
        format!(
            "relift stop report 1\nkind: genesis\nsummary: unlifted Z80 upload at 0x{pc:04x}\nguest layer: segacd\ncpu id: 0\nend of report\n"
        )
    }

    fn boot_rom_with(words: &[u16]) -> Vec<u8> {
        let mut rom = vec![0; 128 * 1024];
        rom[0..4].copy_from_slice(&0x00ff_fff0_u32.to_be_bytes());
        rom[4..8].copy_from_slice(&0x200u32.to_be_bytes());
        for (chunk, word) in rom[0x200..].as_chunks_mut::<2>().0.iter_mut().zip(words) {
            chunk.copy_from_slice(&word.to_be_bytes());
        }
        rom[0x1800..0x1803].copy_from_slice(&[0xab, 0xcd, 0xef]);
        rom
    }

    fn boot_rom() -> Vec<u8> {
        boot_rom_with(&[
            0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200, 0x41f9, 0, 0x1800,
            0x43f9, 0x00a0, 9, 0x7002, 0x12d8, 0x51c8, 0xfffc, 0x33fc, 0, 0x00a1, 0x1100, 0x60fe,
            0x4e71,
        ])
    }

    fn assert_writer_and_startup_releases(rom: &[u8], expected: &[(Z80Moment, u8)]) {
        let analysis = analyze(rom, Config::default());
        assert_eq!(analysis.z80_runs.len(), 2);
        for (index, run) in analysis.z80_runs.iter().enumerate() {
            assert_eq!(run.entry, 0x200);
            let releases: Vec<_> = analysis
                .z80_uploads
                .iter()
                .filter(|upload| upload.run == index)
                .map(|upload| {
                    assert!(upload.mask[9]);
                    (upload.moment, upload.bytes[9])
                })
                .collect();
            assert_eq!(releases, expected);
        }
    }

    #[test]
    fn changed_release_images_do_not_hide_unproved_writer_sites() {
        let rom = boot_rom_with(&[
            0x33fc, 0x7654, 0x00a0, 0, 0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1,
            0x1200, 0x13fc, 0x003e, 0x00a0, 9, 0x33fc, 0, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1,
            0x1100, 0x13fc, 0x00c9, 0x00a0, 9, 0x33fc, 0, 0x00a1, 0x1200, 0x33fc, 0x0100, 0x00a1,
            0x1200, 0x33fc, 0, 0x00a1, 0x1100, 0x60fe,
        ]);
        assert_writer_and_startup_releases(
            &rom,
            &[
                (Z80Moment::BusRelease, 0x3e),
                (Z80Moment::ResetRelease, 0xc9),
            ],
        );
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(line.contains(concat!(
            "\"reset_release_candidates\":2,\"bus_release_candidates\":2,\"distinct_candidates\":2,",
            "\"writer_sites_without_candidate_evidence\":1,"
        )), "{line}");
        assert!(line.contains("\"unknown_blocked_or_other\":1"), "{line}");
    }

    #[test]
    fn step_limited_replay_reports_the_bound() {
        let rom = boot_rom_with(&[
            0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200, 0x13fc, 0x00c9, 0x00a0,
            9, 0x6002, 0x4e71, 0x60fa,
        ]);
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(
            line.contains("\"writer_sites_without_candidate_evidence\":1"),
            "{line}"
        );
        assert!(line.contains("\"step_limit\":1"), "{line}");
    }

    #[test]
    fn failed_replay_reads_classify_missing_contents_and_unmodeled_devices() {
        for (hi, lo, reason) in [
            (0x00ff, 0x3ace, "missing_work_ram_contents"),
            (0x0020, 0x3ace, "missing_word_ram_contents"),
            (0x00a1, 0x3ace, "unknown_or_unmodeled_device_read"),
        ] {
            let rom = boot_rom_with(&[
                0x1039, hi, lo, 0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200,
                0x13c0, 0x00a0, 9, 0x33fc, 0, 0x00a1, 0x1100, 0x4e75,
            ]);
            let line = inspect(&rom, &report(9), None).unwrap();
            assert!(
                line.contains("\"writer_sites_without_candidate_evidence\":1"),
                "{line}"
            );
            assert!(line.contains(&format!("\"{reason}\":1")), "{line}");
            assert!(!line.contains("3ace"), "{line}");
        }
    }

    #[test]
    fn failed_device_read_categories_use_the_decoded_port() {
        for (hi, lo, category) in [
            (0x00c0, 0x0104, "vdp_status"),
            (0x00a1, 0x0023, "controller"),
            (0x00a1, 0x2043, "gate_array"),
            (0x00a1, 0x1102, "z80_busreq_or_grant"),
            (0x00a1, 0x0021, "version_register"),
            (0x00a1, 0x3ace, "other"),
        ] {
            let rom = boot_rom_with(&[0x1039, hi, lo, 0x13fc, 0x00c9, 0x00a0, 9, 0x4e75]);
            let line = inspect(&rom, &report(9), None).unwrap();
            assert!(
                line.contains("\"unknown_or_unmodeled_device_read\":1"),
                "{line}"
            );
            assert!(line.contains(&format!("\"{category}\":1")), "{line}");
        }
    }

    #[test]
    fn missing_work_ram_does_not_prove_write_provenance() {
        let rom = boot_rom_with(&[0x1039, 0x00ff, 0x3ace, 0x13fc, 0x00c9, 0x00a0, 9, 0x4e75]);
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(line.contains("\"missing_work_ram_contents\":1"), "{line}");
        assert!(
            line.contains("\"missing_work_ram_with_unknown_write_provenance\":1"),
            "{line}"
        );
    }

    #[test]
    fn returned_replay_without_release_has_a_typed_reason() {
        let rom = boot_rom_with(&[
            0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200, 0x13fc, 0x00c9, 0x00a0,
            9, 0x4e75,
        ]);
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(
            line.contains("\"writer_sites_without_candidate_evidence\":1"),
            "{line}"
        );
        assert!(line.contains("\"returned_without_release\":1"), "{line}");
    }

    #[test]
    fn caller_replay_can_add_a_second_reason_for_one_writer() {
        let mut rom = boot_rom_with(&[
            0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200, 0x4eb9, 0, 0x0300,
            0x1039, 0x0020, 0x3ace, 0x33fc, 0, 0x00a1, 0x1100, 0x4e75,
        ]);
        for (chunk, word) in rom[0x300..]
            .as_chunks_mut::<2>()
            .0
            .iter_mut()
            .zip([0x13fc_u16, 0x00c9, 0x00a0, 9, 0x4e75])
        {
            chunk.copy_from_slice(&word.to_be_bytes());
        }
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(
            line.contains("\"writer_sites_without_candidate_evidence\":1"),
            "{line}"
        );
        assert!(line.contains("\"returned_without_release\":1"), "{line}");
        assert!(line.contains("\"missing_word_ram_contents\":1"), "{line}");
    }

    #[test]
    fn capped_replay_counts_only_writers_at_omitted_changed_releases() {
        let mut words = vec![0x33fc, 0x0100, 0x00a1, 0x1200];
        for byte in (1..=64).chain([64, 65]) {
            words.extend([
                0x33fc, 0x0100, 0x00a1, 0x1100, 0x13fc, byte, 0x00a0, 9, 0x33fc, 0, 0x00a1, 0x1100,
            ]);
        }
        words.push(0x4e75);
        let rom = boot_rom_with(&words);
        let retained: Vec<_> = (1..=64).map(|byte| (Z80Moment::BusRelease, byte)).collect();
        assert_writer_and_startup_releases(&rom, &retained);
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(
            line.contains("\"bus_release_candidates\":128,\"distinct_candidates\":64"),
            "{line}"
        );
        assert!(
            line.contains("\"writer_sites_without_candidate_evidence\":2"),
            "{line}"
        );
        assert!(line.contains("\"snapshot_cap\":2"), "{line}");
        assert!(line.contains("\"returned_without_release\":0"), "{line}");
    }

    #[test]
    fn authored_release_and_snapshot_keep_runtime_and_reanalysis_separate() {
        let rom = boot_rom();
        assert_writer_and_startup_releases(&rom, &[(Z80Moment::BusRelease, 0xab)]);
        let mut snapshot = [0x44; 8192];
        snapshot[9..12].copy_from_slice(&rom[0x1800..0x1803]);
        let line = inspect(&rom, &report(10), Some(&snapshot)).unwrap();
        assert_eq!(
            line,
            concat!(
                "{\"runtime_report\":{\"emitted_guard_entry\":1,\"guarded_opcode_mismatch\":1},",
                "\"boot_rom_reanalysis\":{\"pc_class\":\"inside_initial_written_span\",",
                "\"reset_release_candidates\":0,\"bus_release_candidates\":2,\"distinct_candidates\":1,",
                "\"writer_sites_without_candidate_evidence\":0,",
                "\"writer_failure_reason_counts_can_overlap\":true,\"writer_failure_reason_counts\":{",
                "\"missing_work_ram_contents\":0,\"missing_word_ram_contents\":0,",
                "\"unknown_or_unmodeled_device_read\":0,\"returned_without_release\":0,",
                "\"step_limit\":0,\"snapshot_cap\":0,\"unknown_blocked_or_other\":0},",
                "\"failed_device_read_writer_counts\":{\"vdp_status\":0,\"controller\":0,\"gate_array\":0,",
                "\"z80_busreq_or_grant\":0,\"version_register\":0,\"other\":0},",
                "\"missing_work_ram_with_unknown_write_provenance\":0,",
                "\"snapshot_supplied\":1,\"snapshot_matching_candidates\":1,\"snapshot_differing_candidates\":0}}"
            )
        );
        snapshot[10] ^= 1;
        let line = inspect(&rom, &report(10), Some(&snapshot)).unwrap();
        assert!(
            line.contains("\"snapshot_matching_candidates\":0,\"snapshot_differing_candidates\":1")
        );
    }

    #[test]
    fn vector_and_outside_classes_do_not_require_a_snapshot() {
        let rom = boot_rom();
        for (pc, class) in [
            (0, "reset"),
            (0x38, "im1"),
            (0x66, "nmi"),
            (12, "outside_initial_written_span"),
            (0x2009, "inside_initial_written_span"),
        ] {
            let line = inspect(&rom, &report(pc), None).unwrap();
            assert!(line.contains(&format!("\"pc_class\":\"{class}\"")));
            assert!(line.contains("\"emitted_guard_entry\":1,\"guarded_opcode_mismatch\":1"));
            assert!(line.contains("\"snapshot_supplied\":0,\"snapshot_matching_candidates\":0,\"snapshot_differing_candidates\":0"));
            assert!(!line.contains("0x"));
        }
    }

    #[test]
    fn malformed_or_unrelated_reports_do_not_qualify() {
        let good = report(0x1234);
        assert_eq!(report_pc(&good), Some(0x1234));
        for invalid in [
            good.replace("report 1", "report 10"),
            good.replace("kind: genesis", "kind: segacd"),
            good.replace("0x1234", "reset"),
            good.replace("0x1234", "0x002"),
            good.replace("0x1234", "0x4000"),
            good.replace("0x1234", "0x1234 trailing"),
            good.replace("kind: genesis\n", "other: kind: genesis\n"),
            good.replace("guest layer: segacd\n", ""),
            good.replace("guest layer: segacd", "guest layer: genesis"),
            good.replace(
                "guest layer: segacd",
                "guest layer: segacd\nguest layer: segacd",
            ),
            good.replace("end of report\n", ""),
            format!("{good}trailing\n"),
        ] {
            assert_eq!(report_pc(&invalid), None);
        }
        assert!(inspect(&boot_rom(), &good, Some(&[0; 8191])).is_none());
    }
}
