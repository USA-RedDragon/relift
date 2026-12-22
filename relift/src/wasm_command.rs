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
    let library = !relift_wasm::library::is_command(&bytes)?;
    let built = relift_wasm::build(&bytes, if library { "library" } else { "command" })?;
    if let Some((pc, reason)) = built.failed.first() {
        return Err(format!("input.wasm: lift failed at {pc:#x}: {reason}").into());
    }
    if built.undefined != 0 {
        return Err(format!("input.wasm: {} undefined instructions", built.undefined).into());
    }
    let dir = Path::new("build/wasm32-wasip1");
    std::fs::create_dir_all(dir)?;
    let runtime = runtime_dir(settings)?;
    let mut cc = relift_proc::command(zig);
    cc.args([
        "cc",
        "-target",
        "wasm32-wasi",
        "-mcpu=generic",
        "-std=gnu11",
        "-mtail-call",
        "-O1",
        "-ffp-contract=off",
        "-fno-fast-math",
    ]);
    for include in ["core/include", "cpus/wasm/include", "cpus/wasm"] {
        cc.arg("-I").arg(runtime.join(include));
    }
    let mut sources = Vec::new();
    for (name, text) in built
        .files
        .iter()
        .map(|f| (f.name.as_str(), f.text.as_str()))
        .chain([("module.c", built.module_c.as_str())])
    {
        let path = dir.join(name);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        if name.ends_with(".c") {
            sources.push(path);
        }
    }
    sources.push(runtime.join("cpus/wasm/wasm.c"));
    let output = if library {
        let surface = relift_wasm::library::surface(&bytes)?;
        let gates = dir.join("gates.c");
        relift_cache::write_if_changed(
            &gates,
            relift_wasm::library::gates_c("library_module", &surface).as_bytes(),
        )?;
        relift_cache::write_if_changed(
            Path::new("library.txt"),
            relift_wasm::library::manifest(&surface).as_bytes(),
        )?;
        sources.extend([gates, runtime.join("guests/wasm/library.c")]);
        cc.arg("-mexec-model=reactor");
        "library.wasm"
    } else {
        sources.extend([
            runtime.join("core/finish.c"),
            runtime.join("guests/wasm/command.c"),
        ]);
        "command.wasm"
    };
    crate::wasm_c::link(&mut cc, dir, &sources, &[], Path::new(output))?;
    ui.summary(&Line::new().text(format!("built {output}")));
    Ok(())
}
