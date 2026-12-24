//! A stable text summary of an app.

use crate::bundle::{App, EmbeddedKind};
use crate::macho::{BinaryInfo, version_string};
use std::fmt::Write;

/// One binary of the summary.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BinaryLine {
    pub path: String,
    pub kind: &'static str,
    pub platform: String,
    pub minos: String,
    pub encrypted: bool,
}

/// The summary of an app.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Manifest {
    pub bundle_id: String,
    pub executable: String,
    pub short_version: String,
    pub version: String,
    pub minimum_os: String,
    pub device_families: Vec<&'static str>,
    pub binaries: Vec<BinaryLine>,
    pub resource_count: usize,
    pub resource_bytes: u64,
}

fn platform_name(p: u32) -> String {
    match p {
        2 => "ios".into(),
        6 => "maccatalyst".into(),
        n => format!("platform{n}"),
    }
}

fn line(b: &BinaryInfo, kind: &'static str) -> BinaryLine {
    BinaryLine {
        path: b.path.clone(),
        kind,
        platform: platform_name(b.platform),
        minos: version_string(b.minos),
        encrypted: false,
    }
}

impl Manifest {
    /// Summarises an opened app.
    pub fn of(app: &App) -> Manifest {
        let i = &app.info;
        let mut binaries = vec![line(&app.main, "main")];
        for e in &app.embedded {
            let kind = match e.kind {
                EmbeddedKind::Framework => "framework",
                EmbeddedKind::Dylib => "dylib",
                EmbeddedKind::Appex => "appex",
            };
            match &e.binary {
                Some(b) => binaries.push(line(b, kind)),
                None => binaries.push(BinaryLine {
                    path: e.path.clone(),
                    kind,
                    platform: "unchecked".into(),
                    minos: "-".into(),
                    encrypted: false,
                }),
            }
        }
        Manifest {
            bundle_id: i.identifier.clone(),
            executable: i.executable.clone(),
            short_version: i.short_version.clone().unwrap_or_default(),
            version: i.version.clone().unwrap_or_default(),
            minimum_os: i.minimum_os.clone().unwrap_or_default(),
            device_families: i
                .device_family
                .iter()
                .map(|f| match f {
                    1 => "iphone",
                    2 => "ipad",
                    _ => "other",
                })
                .collect(),
            binaries,
            resource_count: app.resources.len(),
            resource_bytes: app.resources.iter().map(|r| r.size).sum(),
        }
    }

    /// The stable text form.
    pub fn render(&self) -> String {
        let mut s = String::new();
        let _ = writeln!(s, "bundle-id: {}", self.bundle_id);
        let _ = writeln!(s, "executable: {}", self.executable);
        let _ = writeln!(s, "version: {} ({})", self.short_version, self.version);
        let _ = writeln!(s, "minimum-os: {}", self.minimum_os);
        let _ = writeln!(s, "devices: {}", self.device_families.join(","));
        for b in &self.binaries {
            let _ = writeln!(
                s,
                "binary: {} {} {} minos={} encrypted={}",
                b.kind, b.path, b.platform, b.minos, b.encrypted
            );
        }
        let _ = writeln!(
            s,
            "resources: {} files, {} bytes",
            self.resource_count, self.resource_bytes
        );
        s
    }
}
