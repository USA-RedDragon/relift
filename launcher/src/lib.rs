//! Standalone launcher UI shell: header, library views and the queue entry point.

#[cfg(test)]
fn fixture_file(
    path: impl AsRef<std::path::Path>,
    bytes: impl AsRef<[u8]>,
) -> std::io::Result<bool> {
    relift_cache::write_if_changed(path.as_ref(), bytes.as_ref())
}

#[cfg(test)]
fn test_frame(
    ctx: &egui::Context,
    input: egui::RawInput,
    draw: impl FnMut(&mut egui::Ui),
) -> egui::FullOutput {
    let mut output = ctx.run_ui(input, draw);
    output.textures_delta.clear();
    output
}

#[cfg(test)]
fn fixture_drop(path: std::path::PathBuf) -> egui::DroppedFileHandle {
    #[derive(Debug)]
    struct File(std::path::PathBuf);

    impl egui::DroppedFile for File {
        fn path(&self) -> &std::path::Path {
            &self.0
        }

        #[cfg(not(target_arch = "wasm32"))]
        fn bytes(&self) -> Result<Vec<u8>, String> {
            std::fs::read(&self.0).map_err(|error| error.to_string())
        }

        #[cfg(target_arch = "wasm32")]
        fn bytes_async(
            &self,
        ) -> std::pin::Pin<Box<dyn std::future::Future<Output = Result<Vec<u8>, String>> + '_>>
        {
            Box::pin(async { Err("fixture has no browser file data".into()) })
        }
    }

    std::sync::Arc::new(File(path))
}

#[cfg(all(test, not(any(target_arch = "wasm32", target_os = "android"))))]
fn test_without_path(name: &str) -> bool {
    if std::env::var_os("RELIFT_TEST_NO_PATH").is_some_and(|value| value == name) {
        assert_eq!(std::env::var_os("PATH").unwrap(), "");
        return true;
    }
    let child = relift_proc::command(std::env::current_exe().unwrap())
        .args(["--exact", name, "--nocapture"])
        .env("PATH", "")
        .env("NO_PROXY", "127.0.0.1,localhost")
        .env("no_proxy", "127.0.0.1,localhost")
        .env("RELIFT_TEST_NO_PATH", name)
        .output()
        .unwrap();
    assert!(
        child.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&child.stdout),
        String::from_utf8_lossy(&child.stderr)
    );
    false
}

mod addons;
#[cfg(target_os = "android")]
mod android;
#[cfg(target_os = "linux")]
mod appimage_runtime;
#[cfg(target_os = "linux")]
pub use appimage_runtime::{AppImageCheck, AppImageRuntime};
mod backend;
mod components;
mod downloads;
mod guest_catalog;
mod inspect;
mod jobs;
mod library;
mod manager;
mod mods;
mod nds_input;
mod notices;
mod options;
mod original_inventory;
pub mod platform;
#[cfg(not(target_arch = "wasm32"))]
pub mod project_git;
mod project_zip;
mod publish_notices;
mod queue;
mod rebuild;
mod releases;
mod scan;
pub mod toolchain;
mod ui;
mod upgrade;
mod web_library;
#[cfg(target_os = "android")]
#[path = "main.rs"]
mod window;
mod worker;

pub use backend::{Backend, Snapshot};
pub use components::{own_host, Catalog, Component, Installed, Kind, Pins, Selection};
pub use downloads::{
    bytes, eta_ms, totals, AnyTransport, DownloadId, DownloadQueue, FileTransport,
    State as DownloadState, Totals, Transport, View as DownloadView,
};
pub use guest_catalog::SOURCE_GUESTS;
pub use inspect::{inspect_in, inspect_source, SourceInspection};
pub use jobs::{BuildQueue, BuildRequest, Job, JobId, JobState};
pub use library::{Entry, LibrarySource, LibraryView};
#[cfg(not(target_arch = "wasm32"))]
pub use manager::screenfx_install_command;
pub use manager::Manager;
pub use nds_input::{
    project_inputs, project_inputs_with_cache, resolve_nds_input, InputError, InputKind,
    InputRequirement,
};
pub use queue::{QueueEvent, QueueSink, Recorder};
pub use rebuild::Inputs;
pub use scan::{inspect, scan, Library};
pub use ui::{
    default_components_root, default_library_root, Gamepads, Launcher, Navigate, NARROW_WIDTH,
};
#[cfg(target_os = "linux")]
#[doc(hidden)]
pub use upgrade::stage_copy;
pub use worker::{CliAdapter, Outcome, Report};
