//! A static x86-64 Linux executable lifted to a WASI command.

use std::path::Path;
use std::sync::Mutex;

use relift_linux::{cpu::Arch, lift, program};
use relift_progress::Line;
use relift_stage::{BoxError, Built, Toolkit, Ui, WasiRuntime};

/// The `wasm32-wasip1` command of the project's static x86-64 executable,
/// `command.wasm` in the project.
pub(crate) fn build(
    tk: &mut dyn Toolkit,
    _: &[std::path::PathBuf],
    _: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let project = super::project(&*tk)?;
    let zig = tk.zig().ok_or("wasm32-wasip1 needs zig cc")?;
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
    let row = ui.row(&main.name);
    let units = super::discover_elf(ui, &[row], |on| {
        lift::lift_program_progress(
            std::slice::from_ref(main),
            (program.arch, project.cpu),
            relift_stage::sha256(&main.file),
            &lift::Emit::default(),
            &|_, file| {
                files
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner)
                    .push(file)
            },
            on,
        )
    })?;
    if let Some(u) = units[0].unlifted.first() {
        return Err(format!("lift failed at {:#x}: {}", u.at, u.failure.message).into());
    }
    ui.done(
        row,
        Line::new().text(relift_progress::noun(
            units[0].instructions as u64,
            "instruction",
        )),
    );
    let dir = Path::new("build/wasm32-wasip1/linux");
    std::fs::create_dir_all(dir)?;
    relift_cache::write_if_changed(&dir.join("image.bin"), &image.bytes)?;
    relift_cache::write_if_changed(
        &dir.join(relift_emit::PRELUDE_NAME),
        relift_emit::PRELUDE.as_bytes(),
    )?;
    let runtime = tk.runtime_dir()?;
    let mut cc = relift_proc::command(zig);
    cc.args([
        "cc",
        "-target",
        "wasm32-wasi",
        "-mcpu=generic",
        "-std=gnu23",
        "-mtail-call",
        "-O2",
        "-ffp-contract=off",
    ]);
    for inc in WASI_RUNTIME.include {
        cc.arg("-I").arg(runtime.join(inc));
    }
    cc.arg("--embed-dir=build/wasm32-wasip1/linux")
        .arg(format!("-DRL_IMAGE_BASE={}", image.base))
        .arg(format!("-DRL_IMAGE_ENTRY={}", main.object.entry));
    let mut sources = Vec::new();
    for file in files
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
    {
        let path = dir.join(&file.name);
        relift_cache::write_if_changed(&path, file.text.as_bytes())?;
        if file.name.ends_with(".c") {
            sources.push(path);
        }
    }
    sources.extend(WASI_RUNTIME.files(&runtime)?);
    tk.wasi_link(&mut cc, dir, &sources, &[], Path::new("command.wasm"))?;
    ui.summary(&Line::new().text(format!(
        "built command.wasm ({} Linux instructions)",
        units[0].instructions
    )));
    Ok(Built {
        exe: std::path::PathBuf::from("command.wasm"),
        source: std::path::PathBuf::new(),
        title: String::new(),
        screenfx_llvm: false,
    })
}

/// The runtime of a Linux `wasm32-wasip1` command.
pub(crate) const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    list: "",
    include: &["core/include", "cpus/x64/include"],
    sources: &["core/finish.c", "host/wasm/linux.c"],
    globs: &[],
    external_includes: &[],
};
