//! A static x86-64 Linux executable lifted to a WASI command.

use std::path::Path;
use std::sync::Mutex;

use relift_linux::{cpu::Arch, lift, program};
use relift_progress::Line;

use crate::build::{runtime_dir, tool};
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;

pub(crate) fn build(settings: &Settings, ui: &mut Ui) -> Result<(), BoxError> {
    let zig = tool(&settings.toolchain.zig, "zig").ok_or("wasm32-wasip1 needs zig cc")?;
    let project = crate::linux::project()?;
    if project.inputs.len() != 1 {
        return Err("wasm32-wasip1 needs a statically linked Linux executable".into());
    }
    let program = program::place(project.inputs, Vec::new())?;
    if program.arch != Arch::X64 {
        return Err("wasm32-wasip1 supports only x86_64 Linux executables".into());
    }
    let main = &program.modules[0];
    let image = &main.image;
    let end = image.base.checked_add(image.bytes.len() as u64);
    if end.is_none_or(|v| v > 64 << 20) {
        return Err("Linux WASI needs a fixed-address image below 64 MiB".into());
    }
    let files = Mutex::new(Vec::new());
    let units = lift::lift_program(
        std::slice::from_ref(main),
        (program.arch, project.cpu),
        relift_switch_formats::sha256(&main.file),
        &lift::Emit::default(),
        &|_, file| {
            files
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .push(file)
        },
    )?;
    if let Some(u) = units[0].unlifted.first() {
        return Err(format!("lift failed at {:#x}: {}", u.at, u.failure.message).into());
    }
    let dir = Path::new("build/wasm32-wasip1/linux");
    std::fs::create_dir_all(dir)?;
    relift_cache::write_if_changed(&dir.join("image.bin"), &image.bytes)?;
    relift_cache::write_if_changed(
        &dir.join(relift_emit::PRELUDE_NAME),
        relift_emit::PRELUDE.as_bytes(),
    )?;
    let runtime = runtime_dir(settings);
    let mut cc = relift_proc::command(zig);
    cc.args([
        "cc",
        "-target",
        "wasm32-wasi",
        "-std=gnu23",
        "-mtail-call",
        "-O2",
        "-ffp-contract=off",
    ])
    .arg("-I")
    .arg(runtime.join("core/include"))
    .arg("-I")
    .arg(runtime.join("cpus/x64/include"))
    .arg("--embed-dir=build/wasm32-wasip1/linux")
    .arg(format!("-DRL_IMAGE_BASE={}", image.base))
    .arg(format!("-DRL_IMAGE_ENTRY={}", main.object.entry));
    for file in files
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
    {
        let path = dir.join(&file.name);
        relift_cache::write_if_changed(&path, file.text.as_bytes())?;
        if file.name.ends_with(".c") {
            cc.arg(path);
        }
    }
    let status = cc
        .arg(runtime.join("core/finish.c"))
        .arg(runtime.join("host/wasm/linux.c"))
        .args(["-o", "command.wasm"])
        .status()?;
    if !status.success() {
        return Err(format!("zig cc for wasm32-wasip1 failed: {status}").into());
    }
    ui.summary(&Line::new().text(format!(
        "built command.wasm ({} Linux instructions)",
        units[0].instructions
    )));
    Ok(())
}
