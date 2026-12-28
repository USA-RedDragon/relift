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
            "\"snapshot_supplied\":{},\"snapshot_matching_candidates\":{},\"snapshot_differing_candidates\":{}}}}}"
        ),
        class,
        reset_releases,
        bus_releases,
        distinct.len(),
        unsupported_writers,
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
        for (chunk, word) in rom[0x200..].chunks_exact_mut(2).zip(words) {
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

    #[test]
    fn changed_release_images_do_not_hide_unproved_writer_sites() {
        let rom = boot_rom_with(&[
            0x33fc, 0x7654, 0x00a0, 0, 0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1,
            0x1200, 0x13fc, 0x003e, 0x00a0, 9, 0x33fc, 0, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1,
            0x1100, 0x13fc, 0x00c9, 0x00a0, 9, 0x33fc, 0, 0x00a1, 0x1200, 0x33fc, 0x0100, 0x00a1,
            0x1200, 0x33fc, 0, 0x00a1, 0x1100, 0x60fe,
        ]);
        let line = inspect(&rom, &report(9), None).unwrap();
        assert!(line.contains(concat!(
            "\"reset_release_candidates\":1,\"bus_release_candidates\":1,\"distinct_candidates\":2,",
            "\"writer_sites_without_candidate_evidence\":1,"
        )), "{line}");
    }

    #[test]
    fn authored_release_and_snapshot_keep_runtime_and_reanalysis_separate() {
        let rom = boot_rom();
        let mut snapshot = [0x44; 8192];
        snapshot[9..12].copy_from_slice(&rom[0x1800..0x1803]);
        let line = inspect(&rom, &report(10), Some(&snapshot)).unwrap();
        assert_eq!(
            line,
            concat!(
                "{\"runtime_report\":{\"emitted_guard_entry\":1,\"guarded_opcode_mismatch\":1},",
                "\"boot_rom_reanalysis\":{\"pc_class\":\"inside_initial_written_span\",",
                "\"reset_release_candidates\":0,\"bus_release_candidates\":1,\"distinct_candidates\":1,",
                "\"writer_sites_without_candidate_evidence\":0,",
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
