//! `relift-f8asm SOURCE -o OUT [--base ADDR] [--size BYTES] [--fill BYTE]
//! [--list FILE]`: assembles an F8 source file to a flat image of `--size`
//! bytes from `--base` (default: from the lowest to the highest byte
//! placed), `--fill` (default 0xFF) where nothing was placed, and writes a
//! listing (address, bytes, source line) when asked.

use std::process::ExitCode;

fn number(s: &str) -> Result<i64, String> {
    relift_cpu_f8_asm::expr::eval(s, &Default::default(), 0).map_err(|e| format!("{s}: {e:?}"))
}

fn run() -> Result<(), String> {
    let mut args = std::env::args().skip(1);
    let mut source = None;
    let mut out = None;
    let mut list = None;
    let mut base = None;
    let mut size = None;
    let mut fill = 0xFFu8;
    while let Some(a) = args.next() {
        let mut value = || args.next().ok_or_else(|| format!("{a} needs a value"));
        match a.as_str() {
            "-o" => out = Some(value()?),
            "--list" => list = Some(value()?),
            "--base" => base = Some(number(&value()?)?),
            "--size" => size = Some(number(&value()?)?),
            "--fill" => fill = number(&value()?)? as u8,
            _ if a.starts_with('-') => return Err(format!("unknown option {a}")),
            _ => source = Some(a),
        }
    }
    let usage = "usage: relift-f8asm SOURCE -o OUT [--base ADDR] [--size BYTES] [--fill BYTE] [--list FILE]";
    let (Some(source), Some(out)) = (source, out) else {
        return Err(usage.to_owned());
    };
    let text = std::fs::read_to_string(&source).map_err(|e| format!("{source}: {e}"))?;
    let image = relift_cpu_f8_asm::assemble(&text).map_err(|e| format!("{source}: {e}"))?;
    let lo = image.bytes.keys().next().copied().unwrap_or(0);
    let hi = image.bytes.keys().next_back().copied().unwrap_or(0);
    let base = base.map_or(lo, |b| b as u16);
    let size = size.map_or(usize::from(hi) + 1 - usize::from(base), |s| s as usize);
    let flat = image
        .flat(base, size, fill)
        .map_err(|e| format!("{source}: {e}"))?;
    relift_cache::write_if_changed(std::path::Path::new(&out), &flat)
        .map_err(|e| format!("{out}: {e}"))?;
    if let Some(list) = list {
        let lines: Vec<&str> = text.lines().collect();
        let mut s = String::new();
        for l in &image.listing {
            let hex: Vec<String> = l.bytes.iter().take(8).map(|b| format!("{b:02X}")).collect();
            let src = lines.get(l.line - 1).copied().unwrap_or("");
            s.push_str(&format!(
                "{:04X}  {:<24}{}\n",
                l.addr,
                hex.join(" "),
                src.trim_end()
            ));
        }
        relift_cache::write_if_changed(std::path::Path::new(&list), s.as_bytes())
            .map_err(|e| format!("{list}: {e}"))?;
    }
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("relift-f8asm: {e}");
            ExitCode::FAILURE
        }
    }
}
