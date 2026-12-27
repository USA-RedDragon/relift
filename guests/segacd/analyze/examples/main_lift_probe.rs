use std::path::Path;

use relift_cpu_m68k::lift::{LiftError, Options, lift_bytes};
use relift_ir::IoMap;
use relift_segacd_analyze::{BIOS_LEN, Config, analyze};

fn refusal(error: LiftError) -> &'static str {
    match error {
        LiftError::Undefined(_) => "undefined_encoding",
        LiftError::Unpredictable(_) => "unpredictable_encoding",
        LiftError::Unsupported(_) => "unsupported_instruction",
        LiftError::Address(_) => "invalid_address",
        LiftError::Truncated(_) => "truncated_instruction",
        LiftError::Variant(_) => "unsupported_cpu_variant",
    }
}

fn address(text: &str, field: &str) -> Option<u32> {
    let mut found = text.lines().filter_map(|line| line.strip_prefix(field));
    let value = found
        .next()?
        .split_ascii_whitespace()
        .next()?
        .strip_prefix("0x")?;
    if found.next().is_some() {
        return None;
    }
    u32::from_str_radix(value, 16).ok()
}

fn inspect(rom: &[u8], stop: &str) -> Option<String> {
    if rom.len() != BIOS_LEN as usize
        || !stop.starts_with("relift stop report 1\n")
        || !stop.lines().any(|line| line == "guest layer: segacd")
        || !stop.lines().any(|line| line == "cpu id: 0")
        || !stop.lines().any(|line| line == "kind: missed code")
    {
        return None;
    }
    let site = address(stop, "site: ");
    let target = address(stop, "target: ")?;
    let report = analyze(rom, Config::default());
    let rom_reads = report
        .runs
        .iter()
        .filter(|run| {
            run.rom_reads
                .iter()
                .any(|&(lo, hi)| (lo..hi).contains(&target))
        })
        .count();
    let release_upload_read = report
        .sub_image
        .as_ref()
        .and_then(|upload| report.runs.get(upload.run))
        .is_some_and(|run| {
            run.rom_reads
                .iter()
                .any(|&(lo, hi)| (lo..hi).contains(&target))
        });
    let position = target as usize;
    let (accepted, reason) = if target & 1 != 0 || position >= rom.len() {
        (false, "not_an_aligned_rom_address")
    } else {
        match lift_bytes(
            &rom[position..],
            u64::from(target),
            &Options::new(IoMap::memory()),
        ) {
            Ok(_) => (true, "none"),
            Err(error) => (false, refusal(error)),
        }
    };
    let site_block_before = site
        .and_then(|pc| {
            let &(start, _) = report
                .main
                .blocks
                .iter()
                .find(|&&(lo, hi)| (lo..hi).contains(&pc))?;
            Some(report.main.instructions.range(start..pc).count())
        })
        .unwrap_or(0);
    let site_stop = site
        .and_then(|pc| report.main.stops.get(&pc))
        .map_or("none", |stop| stop.name());
    Some(format!(
        "{{\"target_lift_accepted\":{},\"target_lift_refusal\":\"{reason}\",\"target_upload_read_runs\":{rom_reads},\"target_release_upload_read\":{},\"target_discovered\":{},\"target_invalid_path\":{},\"main_walk_truncated\":{},\"site_block_prior_instructions\":{site_block_before},\"site_discovery_stop\":\"{site_stop}\",\"target_in_disc_ip_address_space\":{},\"target_is_abstract_data_reference\":{}}}",
        u8::from(accepted),
        u8::from(release_upload_read),
        u8::from(report.main.instructions.contains_key(&target)),
        u8::from(
            report
                .main
                .unresolved
                .get(&target)
                .is_some_and(|items| items.contains(&relift_segacd_analyze::Open::Invalid))
        ),
        u8::from(report.main.truncated),
        u8::from(target >= relift_segacd_analyze::IP_BASE),
        u8::from(report.main_data_refs.contains(&target)),
    ))
}

fn from_paths(rom: &Path, report: &Path) -> Option<String> {
    inspect(
        &std::fs::read(rom).ok()?,
        &std::fs::read_to_string(report).ok()?,
    )
}

fn main() -> std::process::ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    std::panic::set_hook(Box::new(|_| {}));
    let summary = match args.as_slice() {
        [rom, report] => std::panic::catch_unwind(|| from_paths(Path::new(rom), Path::new(report)))
            .ok()
            .flatten(),
        _ => None,
    };
    if let Some(summary) = summary {
        println!("{summary}");
        return std::process::ExitCode::SUCCESS;
    }
    println!("{{\"input_errors\":1}}");
    std::process::ExitCode::from(2)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_classified_fields_for_a_straight_line_rom_site() {
        let mut rom = vec![0; BIOS_LEN as usize];
        rom[4..8].copy_from_slice(&0x200u32.to_be_bytes());
        rom[0x200..0x206].copy_from_slice(&[0x4e, 0x71, 0x20, 0x40, 0x60, 0xfe]);
        let result = inspect(&rom, "relift stop report 1\nkind: missed code\nguest layer: segacd\ncpu id: 0\nsite: 0x202\ntarget: 0x204\n").unwrap();
        assert!(result.contains("\"target_lift_accepted\":1"));
        assert!(result.contains("\"target_discovered\":1"));
        assert!(result.contains("\"site_block_prior_instructions\":1"));
        assert!(!result.contains("0x"));
    }
}
