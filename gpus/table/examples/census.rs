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
    if let Some(d) = &spv {
        std::fs::create_dir_all(d)?;
    }
    let programs = Programs::dir(&dir)?;
    let t = Translator::new(&programs, &device)?;
    let host = host_of(&device)?;
    let keys = programs.keys();
    let threads = std::thread::available_parallelism().map_or(8, |n| n.get());
    let chunk = keys.len().div_ceil(threads).max(1);
    let lines: Vec<String> = std::thread::scope(|s| {
        let hs: Vec<_> = keys
            .chunks(chunk)
            .map(|ks| {
                let (t, programs, spv, host) = (&t, &programs, &spv, &host);
                s.spawn(move || {
                    let mut out = Vec::new();
                    for k in ks {
                        let Ok(Some(code)) = programs.code(k) else {
                            continue;
                        };
                        match t.one(*k, code.clone()) {
                            One::Done { words, .. } => {
                                if let Some(d) = spv {
                                    let b: Vec<u8> =
                                        words.iter().flat_map(|w| w.to_le_bytes()).collect();
                                    let _ = relift_cache::write_if_changed(
                                        &d.join(format!("{}.spv", hex(k))),
                                        &b,
                                    );
                                }
                                out.push(format!("{}\tok", hex(k)));
                            }
                            One::Failed(why) => {
                                out.push(format!("{}\trefused\t{why}", hex(k)));
                                if probe && programs.arch() == Arch::Sm53 {
                                    let r = translate_set(
                                        host,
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
                    }
                    out
                })
            })
            .collect();
        hs.into_iter()
            .flat_map(|h| h.join().unwrap_or_default())
            .collect()
    });
    for l in lines {
        println!("{l}");
    }
    Ok(())
}
