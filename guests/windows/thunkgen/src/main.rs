//! `relift-win-thunkgen --winmd FILE --config guests/windows/thunkgen/winmd.toml --out FILE`:
//! writes the Win32 part of the Windows guest's callback table.

use std::process::ExitCode;

use sha2::{Digest, Sha256};

fn value<'a>(config: &'a str, key: &str) -> Option<&'a str> {
    config.lines().find_map(|l| {
        let (k, v) = l.split_once('=')?;
        (k.trim() == key).then(|| v.trim().trim_matches('"'))
    })
}

fn run() -> Result<(), String> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let arg = |name: &str| {
        args.iter()
            .position(|a| a == name)
            .and_then(|i| args.get(i + 1))
            .cloned()
            .ok_or_else(|| format!("missing {name}; usage: relift-win-thunkgen --winmd FILE --config FILE --out FILE"))
    };
    let (winmd, config, out) = (arg("--winmd")?, arg("--config")?, arg("--out")?);
    let config = std::fs::read_to_string(&config).map_err(|e| format!("{config}: {e}"))?;
    let bytes = std::fs::read(&winmd).map_err(|e| format!("{winmd}: {e}"))?;
    let got: String = Sha256::digest(&bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let want = value(&config, "sha256").ok_or("the configuration has no sha256")?;
    if got != want {
        return Err(format!(
            "{winmd}: sha256 is {got}, the configuration pins {want}"
        ));
    }
    let source = format!(
        "microsoft/windows-rs {} Windows.Win32.winmd",
        value(&config, "commit").unwrap_or("?")
    );
    let w = relift_windows_thunkgen::Win32::new(bytes).map_err(|e| e.0)?;
    let abi = args
        .iter()
        .any(|a| a == "--abi-out")
        .then(|| {
            let path = arg("--abi-out")?;
            let text = relift_windows_thunkgen::signature::table(&w, &source).map_err(|e| e.0)?;
            Ok::<_, String>((path, text))
        })
        .transpose()?;
    let funcs = w.functions();
    relift_cache::write_if_changed(
        std::path::Path::new(&out),
        relift_windows_thunkgen::table(&funcs, &source).as_bytes(),
    )
    .map_err(|e| format!("{out}: {e}"))?;
    if let Some((path, text)) = abi {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes())
            .map_err(|e| format!("{path}: {e}"))?;
    }
    eprintln!("{} functions with callbacks", funcs.len());
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("relift-win-thunkgen: {e}");
            ExitCode::FAILURE
        }
    }
}
