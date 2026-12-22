//! What the running platform offers. The build picks one value; the app reads
//! fields and never asks which target it was compiled for.

/// Capabilities that change what the launcher shows.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Profile {
    /// The only build target the platform can produce, when there is just one.
    pub only_target: Option<OnlyTarget>,
    /// Where projects live, in words for the Settings step.
    pub project_home: &'static str,
    /// The program the CLI is reached as, when the platform has one of its own.
    pub cli: Option<&'static str>,
    /// The library folder, when the platform fixes one.
    pub library: Option<&'static str>,
    /// Whether the Mods step exists.
    pub mods: bool,
    /// The project folder is managed storage (a link), not a path the user picks.
    pub managed_folder: bool,
    /// Settings shows the Output row.
    pub output_row: bool,
    /// Review is the plain list web-1 draws, built without a process or the disk.
    pub plain_review: bool,
    /// The Review step's main button.
    pub build_label: &'static str,
    /// A build can be paused between its steps and is stopped, not cancelled.
    pub pausable_build: bool,
    /// Memory the page cannot measure: the largest budget offered, in GiB, and the copy that says so.
    pub memory: Option<Memory>,
}

/// How Resources is drawn where free memory is unknown.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Memory {
    pub max_gib: u64,
    pub intro: &'static str,
    pub jobs_help: &'static str,
    pub note: &'static str,
}

/// A build target fixed by the platform.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct OnlyTarget {
    pub id: &'static str,
    pub os: &'static str,
    pub arch: &'static str,
    pub help: &'static str,
}

impl Profile {
    pub const DESKTOP: Self = Self {
        only_target: None,
        project_home: "",
        cli: None,
        library: None,
        mods: true,
        managed_folder: false,
        output_row: false,
        plain_review: false,
        build_label: "Add to queue",
        pausable_build: false,
        memory: None,
    };
    pub const WEB: Self = Self {
        only_target: Some(OnlyTarget {
            id: "wasm32-wasip1",
            os: "WebAssembly",
            arch: "wasm32-wasip1",
            help: "Only WebAssembly is available here.",
        }),
        project_home: "Private storage in this browser.",
        cli: Some("relift"),
        library: Some("library"),
        mods: false,
        managed_folder: true,
        output_row: true,
        plain_review: true,
        build_label: "Build",
        pausable_build: true,
        memory: Some(Memory {
            max_gib: 4,
            intro: "How much RAM can we use? Your browser doesn’t report how much is free.",
            jobs_help: "Fewer jobs use less memory.",
            note: "The budget guides scheduling, not a hard limit. Each wasm32 memory can hold at most 4 GiB. The browser may stop a build sooner.",
        }),
    };
}

#[cfg(not(target_arch = "wasm32"))]
pub const CURRENT: Profile = Profile::DESKTOP;
#[cfg(target_arch = "wasm32")]
pub const CURRENT: Profile = Profile::WEB;
