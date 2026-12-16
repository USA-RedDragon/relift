//! Compile a lifted WASI command with the WebAssembly CPU runtime.

use std::path::Path;

use crate::build::{runtime_dir, tool};
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;
use relift_progress::Line;

pub(crate) fn build(settings: &Settings, ui: &mut Ui) -> Result<(), BoxError> {
    let zig = tool(&settings.toolchain.zig, "zig").ok_or("wasm32-wasip1 needs zig cc")?;
    let bytes = std::fs::read("input.wasm").map_err(|e| format!("input.wasm: {e}"))?;
    let built = relift_wasm::build(&bytes, "command")?;
    if let Some((pc, reason)) = built.failed.first() {
        return Err(format!("input.wasm: lift failed at {pc:#x}: {reason}").into());
    }
    if built.undefined != 0 {
        return Err(format!("input.wasm: {} undefined instructions", built.undefined).into());
    }
    let dir = Path::new("build/wasm32-wasip1");
    std::fs::create_dir_all(dir)?;
    let runtime = runtime_dir(settings);
    let mut cc = relift_proc::command(zig);
    cc.args([
        "cc",
        "-target",
        "wasm32-wasi",
        "-std=gnu11",
        "-mtail-call",
        "-O1",
        "-ffp-contract=off",
        "-fno-fast-math",
    ]);
    for include in ["core/include", "cpus/wasm/include", "cpus/wasm"] {
        cc.arg("-I").arg(runtime.join(include));
    }
    for (name, text) in built
        .files
        .iter()
        .map(|f| (f.name.as_str(), f.text.as_str()))
        .chain([("module.c", built.module_c.as_str())])
    {
        let path = dir.join(name);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        if name.ends_with(".c") {
            cc.arg(path);
        }
    }
    cc.arg(runtime.join("cpus/wasm/wasm.c"))
        .arg(runtime.join("guests/wasm/command.c"))
        .args(["-o", "command.wasm"]);
    let status = cc.status()?;
    if !status.success() {
        return Err(format!("zig cc for wasm32-wasip1 failed: {status}").into());
    }
    ui.summary(&Line::new().text("built command.wasm"));
    Ok(())
}
