//! Standalone launcher UI shell: header, library views and the queue entry point.

#[cfg(test)]
fn fixture_file(
    path: impl AsRef<std::path::Path>,
    bytes: impl AsRef<[u8]>,
) -> std::io::Result<bool> {
    relift_cache::write_if_changed(path.as_ref(), bytes.as_ref())
}

mod addons;
#[cfg(target_os = "android")]
mod android;
mod backend;
mod components;
mod downloads;
mod inspect;
mod jobs;
mod library;
mod manager;
mod mods;
mod options;
mod publish_notices;
mod queue;
mod rebuild;
mod releases;
mod scan;
mod ui;
mod upgrade;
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
pub use inspect::{inspect_source, SourceInspection, SOURCE_GUESTS};
pub use jobs::{BuildQueue, BuildRequest, Job, JobId, JobState};
pub use library::{Entry, LibrarySource, LibraryView};
pub use manager::Manager;
pub use queue::{QueueEvent, QueueSink, Recorder};
pub use rebuild::Inputs;
pub use scan::{inspect, scan, Library};
pub use ui::{default_components_root, Gamepads, Launcher, Navigate, NARROW_WIDTH};
#[cfg(target_os = "linux")]
#[doc(hidden)]
pub use upgrade::stage_copy;
pub use worker::{CliAdapter, Outcome, Report};
