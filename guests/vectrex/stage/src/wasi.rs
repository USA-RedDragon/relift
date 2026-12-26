//! Build the lifted Vectrex program with the shared WASI console host.

use std::path::{Path, PathBuf};

use relift_progress::Line;
use relift_stage::{BoxError, Built, Toolkit, Ui, WasiHost, WasiRuntime};

pub(super) const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    include: &[
        "core/include",
        "core",
        "cpus/m6809/include",
        "cpus/m6809",
        "chips/via6522",
        "guests/vectrex",
        "guests/vectrex/run",
        "host/wasm",
        "third_party/emu2149",
    ],
    sources: &[
        "core/desc.c",
        "core/dispatch.c",
        "core/crash.c",
        "core/sched.c",
        "core/sync.c",
        "core/finish.c",
        "core/input_record.c",
        "core/thread.c",
        "cpus/m6809/m6809.c",
        "chips/via6522/via6522.c",
        "guests/vectrex/run/vectrexmain.c",
        "third_party/emu2149/emu2149.c",
    ],
    list: "",
    globs: &["guests/vectrex/*.c"],
    external_includes: &[],
};

pub(super) fn build(
    tk: &dyn Toolkit,
    out: &Path,
    (files, program): (&[PathBuf], &[PathBuf]),
    title: String,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let exe = match tk.compile_wasi((out, files, program), WasiHost::Console, &WASI_RUNTIME)? {
        Some(exe) => {
            ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
            exe
        }
        None => {
            ui.summary(&Line::new().text(relift_stage::stopped_at_c(out)));
            PathBuf::new()
        }
    };
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title,
        screenfx_llvm: false,
    })
}
