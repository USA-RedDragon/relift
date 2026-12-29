//! `census <shader dir> <device.json> [--spv <dir>] [--probe]`: translates
//! every program of a build's shader folder as `relift shaders` does and
//! prints one line per program: its key, `ok` or `refused`, and the reason.
//! `--spv` writes each translation to `<dir>/<key>.spv` (for spirv-val).
//! `--probe` also translates each refused SM53 program with every lowering
//! stop as a `NOP` and prints the translator's own refusal (`probe` lines):
//! the refusals hidden behind the lowering's.

use std::path::PathBuf;

use relift_gpu_nv::translate::Options;
use relift_gpu_nv::translate::build::{Input, translate_set};
use relift_gpu_table::{Arch, One, Programs, Translator, hex, host_of};

type BoxError = Box<dyn std::error::Error + Send + Sync>;

fn main() -> Result<(), BoxError> {
    let mut args = std::env::args().skip(1);
    let dir = PathBuf::from(
        args.next()
            .ok_or("usage: census <shader dir> <device.json>")?,
    );
    let device = std::fs::read(args.next().ok_or("no device.json")?)?;
    let (mut spv, mut probe) = (None, false);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--spv" => spv = Some(PathBuf::from(args.next().ok_or("--spv <dir>")?)),
            "--probe" => probe = true,
            _ => return Err(format!("unknown argument {a}").into()),
        }
    }
    census(dir, device, spv, probe)
}

fn census(
    dir: PathBuf,
    device: Vec<u8>,
    spv: Option<PathBuf>,
    probe: bool,
) -> Result<(), BoxError> {
    if let Some(d) = &spv {
        std::fs::create_dir_all(d)?;
    }
    let programs = Programs::dir(&dir)?;
    let t = Translator::new(&programs, &device)?;
    let host = host_of(&device)?;
    let keys = programs.keys();
    let results = relift_proc::workers::parallel(keys, |k| -> Result<Vec<String>, BoxError> {
        let mut out = Vec::new();
        let code = programs
            .code(k)
            .map_err(|e| format!("{}: {e}", hex(k)))?
            .ok_or_else(|| format!("missing program {}", hex(k)))?;
        match t.one(*k, code.clone()) {
            One::Done { words, .. } => {
                if let Some(d) = &spv {
                    let b: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
                    let path = d.join(format!("{}.spv", hex(k)));
                    relift_cache::write_if_changed(&path, &b)
                        .map_err(|e| format!("{}: {e}", path.display()))?;
                }
                out.push(format!("{}\tok", hex(k)));
            }
            One::Failed(why) => {
                out.push(format!("{}\trefused\t{why}", hex(k)));
                if probe && programs.arch() == Arch::Sm53 {
                    let r = translate_set(
                        &host,
                        &[Input {
                            key: *k,
                            code: code.clone(),
                            options: Options::default(),
                        }],
                        relift_gpu_sm53::lower::carved_program_lenient,
                    );
                    let why = r.failed.get(k).map_or("ok", String::as_str);
                    out.push(format!("{}\tprobe\t{why}", hex(k)));
                    let (_, every) = relift_gpu_sm53::lower::census(&code);
                    for (i, why) in every {
                        out.push(format!("{}\tinst\t{why}\t{i}", hex(k)));
                    }
                }
            }
        }
        Ok(out)
    });
    for result in results {
        for line in result? {
            println!("{line}");
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn check(dump: bool) {
        let dir = std::env::temp_dir().join(format!("census-{}-{dump}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let programs = dir.join("programs");
        fs::create_dir(&programs).unwrap();
        let exit = 0x14du128 | (4 << 9) | (7 << 12) | (7 << 87) | (7 << 110) | (7 << 113);
        let halt = 0x147u128 | (4 << 9) | (7 << 12) | (0xffff_ffff_fffc << 34) | (7 << 87);
        let code = [exit.to_le_bytes(), halt.to_le_bytes()].concat();
        let key = hex(&relift_gpu_table::sha256(&code));
        let input = programs.join(format!("{key}.bin"));
        let output = dir.join(format!("{key}.spv"));
        if dump {
            relift_cache::write_if_changed(&input, &code).unwrap();
            fs::create_dir(&output).unwrap();
        } else {
            relift_cache::write_if_changed(&input, b"truncated").unwrap();
        }
        let device =
            br#"{"capabilities":{"device":{"extensions":{},"features":{},"properties":{}}}}"#;
        let result = census(dir.clone(), device.to_vec(), Some(dir.clone()), false);
        fs::remove_dir_all(dir).unwrap();
        let expected = if dump {
            output.display().to_string()
        } else {
            key
        };
        let e = result.unwrap_err().to_string();
        assert!(e.contains(&expected), "{e}");
    }

    #[test]
    fn census_reports_invalid_input() {
        check(false);
    }

    #[test]
    fn census_reports_dump_failure() {
        check(true);
    }
}
