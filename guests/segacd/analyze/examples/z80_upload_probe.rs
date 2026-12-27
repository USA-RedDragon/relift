use std::ffi::OsString;
use std::fmt::Write;
use std::io::Read;
use std::path::Path;
use std::process::ExitCode;

use relift_segacd_analyze::{BIOS_LEN, Config, Z80Moment, analyze};

const ZRAM_LEN: usize = 8192;

#[derive(Debug, Default, PartialEq, Eq)]
enum Evidence {
    #[default]
    Unknown,
    Match,
    NoMatch,
}

impl Evidence {
    fn name(&self) -> &'static str {
        match self {
            Self::Unknown => "unknown",
            Self::Match => "match",
            Self::NoMatch => "no_match",
        }
    }
}

#[derive(Debug, Default, PartialEq, Eq)]
struct Comparison {
    written: usize,
    span: usize,
    replay: Evidence,
    contiguous_rom: Evidence,
}

fn compare(rom: &[u8], snapshot: Option<&[u8]>, bytes: &[u8], mask: &[bool]) -> Comparison {
    if bytes.len() != ZRAM_LEN || mask.len() != ZRAM_LEN {
        return Comparison::default();
    }
    let Some(start) = mask.iter().position(|&written| written) else {
        return Comparison::default();
    };
    let end = mask.iter().rposition(|&written| written).unwrap() + 1;
    let written = mask[start..end].iter().filter(|&&bit| bit).count();
    let mut result = Comparison {
        written,
        span: end - start,
        ..Comparison::default()
    };
    let Some(snapshot) = snapshot.filter(|s| s.len() == ZRAM_LEN) else {
        return result;
    };
    if (start..end).any(|i| mask[i] && bytes[i] != snapshot[i]) {
        result.replay = Evidence::NoMatch;
        return result;
    }
    result.replay = Evidence::Match;
    if written == end - start {
        result.contiguous_rom = if rom
            .windows(written)
            .any(|part| part == &snapshot[start..end])
        {
            Evidence::Match
        } else {
            Evidence::NoMatch
        };
    }
    result
}

struct Candidate<'a> {
    bytes: &'a [u8],
    mask: &'a [bool],
    rom_reads: &'a [(u32, u32)],
    ram_reads: &'a [(u32, u32)],
    write_runs: usize,
    moment: Z80Moment,
}

fn reads_in(reads: &[(u32, u32)], start: u32, end: u32) -> u8 {
    u8::from(reads.iter().any(|&(lo, hi)| lo.max(start) < hi.min(end)))
}

fn render<'a>(
    rom: &[u8],
    snapshot: Option<&[u8]>,
    candidates: impl IntoIterator<Item = Candidate<'a>>,
) -> String {
    let mut summaries = String::new();
    let mut seen = Vec::new();
    for candidate in candidates {
        let comparison = compare(rom, snapshot, candidate.bytes, candidate.mask);
        let shape = match comparison.written {
            0 => continue,
            ZRAM_LEN => "full",
            n if n == comparison.span => "contiguous",
            _ => "sparse",
        };
        if !summaries.is_empty() {
            summaries.push(',');
        }
        let image = (candidate.bytes, candidate.mask);
        let group = seen
            .iter()
            .position(|prior| *prior == image)
            .unwrap_or_else(|| {
                seen.push(image);
                seen.len() - 1
            });
        write!(
            summaries,
            concat!(
                "{{\"written_bytes\":{},\"shape\":\"{}\",\"pre_release_write_runs\":{},",
                "\"replay\":\"{}\",\"contiguous_boot_rom\":\"{}\",",
                "\"boot_rom_reads_observed\":{},\"work_ram_reads_observed\":{},",
                "\"word_ram_reads_observed\":{},\"event\":\"{}\",\"image_group\":{}}}"
            ),
            comparison.written,
            shape,
            candidate.write_runs,
            comparison.replay.name(),
            comparison.contiguous_rom.name(),
            reads_in(candidate.rom_reads, 0, rom.len() as u32),
            reads_in(candidate.ram_reads, 0xe00000, 0x1000000),
            reads_in(candidate.ram_reads, 0x200000, 0x240000),
            candidate.moment.name(),
            group,
        )
        .expect("writing to a String cannot fail");
    }
    let recovery = if summaries.is_empty() {
        "unknown"
    } else {
        "candidate"
    };
    format!("{{\"release_recovery\":\"{recovery}\",\"release_candidates\":[{summaries}]}}")
}

fn inspect(rom: &[u8], snapshot: Option<&[u8]>) -> Option<String> {
    if rom.len() != BIOS_LEN as usize || snapshot.is_some_and(|bytes| bytes.len() != ZRAM_LEN) {
        return None;
    }
    let report = analyze(rom, Config::default());
    let candidates = report
        .z80_uploads
        .iter()
        .filter_map(|upload| match upload.moment {
            Z80Moment::ResetRelease | Z80Moment::BusRelease => Some(Candidate {
                bytes: &upload.bytes,
                mask: &upload.mask,
                rom_reads: &upload.rom_reads,
                ram_reads: &upload.ram_reads,
                write_runs: upload.write_runs,
                moment: upload.moment,
            }),
            Z80Moment::End => None,
        });
    Some(render(rom, snapshot, candidates))
}

const INPUT_ERRORS: &str = "{\"input_errors\":1}";

fn read_exact_file(path: &Path, len: usize) -> Option<Vec<u8>> {
    let metadata = std::fs::metadata(path).ok()?;
    if !metadata.is_file() || metadata.len() != len as u64 {
        return None;
    }
    let mut bytes = Vec::with_capacity(len + 1);
    std::fs::File::open(path)
        .ok()?
        .take(len as u64 + 1)
        .read_to_end(&mut bytes)
        .ok()?;
    (bytes.len() == len).then_some(bytes)
}

fn from_paths(args: &[OsString]) -> Option<String> {
    let (rom, snapshot) = match args {
        [rom] => (rom, None),
        [rom, snapshot] => (rom, Some(read_exact_file(Path::new(snapshot), ZRAM_LEN)?)),
        _ => return None,
    };
    let rom = read_exact_file(Path::new(rom), BIOS_LEN as usize)?;
    inspect(&rom, snapshot.as_deref())
}

fn main() -> ExitCode {
    std::panic::set_hook(Box::new(|_| {
        let _ = std::io::Write::write_fmt(&mut std::io::stdout(), format_args!("{INPUT_ERRORS}\n"));
        std::process::exit(2);
    }));
    let args: Vec<_> = std::env::args_os().skip(1).take(3).collect();
    match from_paths(&args) {
        Some(summary) => {
            println!("{summary}");
            ExitCode::SUCCESS
        }
        None => {
            println!("{INPUT_ERRORS}");
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compares_only_the_contiguous_written_span_at_its_real_offset() {
        let mut replay = [0; ZRAM_LEN];
        let mut mask = [false; ZRAM_LEN];
        let mut snapshot = [0x55; ZRAM_LEN];
        replay[9..12].copy_from_slice(&[0x21, 0x32, 0x43]);
        mask[9..12].fill(true);
        snapshot[9..12].copy_from_slice(&replay[9..12]);
        let rom = [0x77, 0x21, 0x32, 0x43, 0x88];
        assert_eq!(
            compare(&rom, Some(&snapshot), &replay, &mask),
            Comparison {
                written: 3,
                span: 3,
                replay: Evidence::Match,
                contiguous_rom: Evidence::Match
            },
        );
    }

    #[test]
    fn matched_replay_noncontiguous_in_rom_only_reports_read_observations() {
        let mut replay = [0; ZRAM_LEN];
        let mut mask = [false; ZRAM_LEN];
        replay[123..126].copy_from_slice(&[0x81, 0x82, 0x83]);
        mask[123..126].fill(true);
        assert_eq!(
            render(
                &[0x81, 0x7e, 0x82, 0x7f, 0x83],
                Some(&replay),
                [Candidate {
                    bytes: &replay,
                    mask: &mask,
                    rom_reads: &[(1, 4)],
                    ram_reads: &[(0x23ffff, 0x240000), (0xffffff, 0x1000000)],
                    write_runs: 2,
                    moment: Z80Moment::ResetRelease,
                }],
            ),
            concat!(
                "{\"release_recovery\":\"candidate\",\"release_candidates\":[{",
                "\"written_bytes\":3,\"shape\":\"contiguous\",\"pre_release_write_runs\":2,",
                "\"replay\":\"match\",\"contiguous_boot_rom\":\"no_match\",",
                "\"boot_rom_reads_observed\":1,\"work_ram_reads_observed\":1,",
                "\"word_ram_reads_observed\":1,\"event\":\"reset-release\",\"image_group\":0}]}"
            )
        );
    }

    #[test]
    fn authored_boot_rom_copy_is_recovered_at_bus_release() {
        let mut rom = vec![0; BIOS_LEN as usize];
        rom[0..4].copy_from_slice(&0x00ff_fff0_u32.to_be_bytes());
        rom[4..8].copy_from_slice(&0x200u32.to_be_bytes());
        let words: [u16; 24] = [
            0x33fc, 0x0100, 0x00a1, 0x1100, 0x33fc, 0x0100, 0x00a1, 0x1200, 0x41f9, 0, 0x1800,
            0x43f9, 0x00a0, 9, 0x7002, 0x12d8, 0x51c8, 0xfffc, 0x33fc, 0, 0x00a1, 0x1100, 0x60fe,
            0x4e71,
        ];
        for (chunk, word) in rom[0x200..].chunks_exact_mut(2).zip(words) {
            chunk.copy_from_slice(&word.to_be_bytes());
        }
        rom[0x1800..0x1803].copy_from_slice(&[0xab, 0xcd, 0xef]);
        let mut snapshot = [0x44; ZRAM_LEN];
        snapshot[9..12].copy_from_slice(&rom[0x1800..0x1803]);
        assert_eq!(
            inspect(&rom, Some(&snapshot)).as_deref(),
            Some(concat!(
                "{\"release_recovery\":\"candidate\",\"release_candidates\":[{",
                "\"written_bytes\":3,\"shape\":\"contiguous\",\"pre_release_write_runs\":1,",
                "\"replay\":\"match\",\"contiguous_boot_rom\":\"match\",",
                "\"boot_rom_reads_observed\":1,\"work_ram_reads_observed\":0,",
                "\"word_ram_reads_observed\":0,\"event\":\"bus-release\",\"image_group\":0}]}"
            ))
        );
    }

    #[test]
    fn groups_equal_images_without_exposing_their_bytes() {
        let first = [0; ZRAM_LEN];
        let second = [1; ZRAM_LEN];
        let mask = [true; ZRAM_LEN];
        let candidate = |bytes, moment| Candidate {
            bytes,
            mask: &mask,
            rom_reads: &[],
            ram_reads: &[],
            write_runs: 1,
            moment,
        };
        let summary = render(
            &[],
            None,
            [
                candidate(&first, Z80Moment::ResetRelease),
                candidate(&first, Z80Moment::BusRelease),
                candidate(&second, Z80Moment::ResetRelease),
            ],
        );
        assert_eq!(summary.matches("\"image_group\":0").count(), 2);
        assert_eq!(summary.matches("\"image_group\":1").count(), 1);
    }

    #[test]
    fn no_recovery_is_unknown_even_if_snapshot_is_in_rom() {
        let snapshot = [0; ZRAM_LEN];
        assert_eq!(
            render(&snapshot, Some(&snapshot), []),
            "{\"release_recovery\":\"unknown\",\"release_candidates\":[]}"
        );
    }
}
