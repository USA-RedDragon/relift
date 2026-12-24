//! The native libraries of an APK: `lib/<abi>/*.so` entries with the ELF
//! machine, class, `DT_NEEDED` and `DT_SONAME` of each.

use crate::apk::{Apk, ApkError};
use relift_objfile::{Machine, WordSize};

/// An application binary interface that has a directory under `lib/`.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Abi {
    /// `arm64-v8a`.
    Arm64V8a,
    /// `x86_64`.
    X86_64,
    /// `armeabi-v7a`.
    ArmeabiV7a,
    /// `x86`.
    X86,
    /// Any other directory name.
    Other(String),
}

impl Abi {
    /// The ABI named by a `lib/` subdirectory.
    #[must_use]
    pub fn from_dir(name: &str) -> Self {
        match name {
            "arm64-v8a" => Self::Arm64V8a,
            "x86_64" => Self::X86_64,
            "armeabi-v7a" => Self::ArmeabiV7a,
            "x86" => Self::X86,
            other => Self::Other(other.to_owned()),
        }
    }

    /// The directory name under `lib/`.
    #[must_use]
    pub fn dir(&self) -> &str {
        match self {
            Self::Arm64V8a => "arm64-v8a",
            Self::X86_64 => "x86_64",
            Self::ArmeabiV7a => "armeabi-v7a",
            Self::X86 => "x86",
            Self::Other(name) => name,
        }
    }

    /// Whether relift lifts libraries of this ABI.
    ///
    /// coverage: android/abis arm64-v8a x86_64
    #[must_use]
    pub fn supported(&self) -> bool {
        matches!(self, Self::Arm64V8a | Self::X86_64)
    }

    fn machine(&self) -> Option<Machine> {
        match self {
            Self::Arm64V8a => Some(Machine::Aarch64),
            Self::X86_64 => Some(Machine::X86_64),
            Self::X86 => Some(Machine::X86),
            Self::ArmeabiV7a | Self::Other(_) => None,
        }
    }
}

/// What the ELF header and dynamic section of a library say.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ElfInfo {
    /// The machine of its code.
    pub machine: Machine,
    /// The ELF class: 32 or 64 bits.
    pub word_size: WordSize,
    /// The libraries it needs (`DT_NEEDED`), in order.
    pub needed: Vec<String>,
    /// Its own name (`DT_SONAME`).
    pub soname: Option<String>,
}

/// One `.so` file of the archive.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Library {
    /// The entry name, such as `lib/arm64-v8a/libgame.so`.
    pub path: String,
    /// The ABI directory it sits in.
    pub abi: Abi,
    /// The file name, such as `libgame.so`.
    pub file: String,
    /// The uncompressed size in bytes.
    pub size: u64,
    /// Whether the entry is stored, so the loader can map it in place.
    pub stored: bool,
    /// The alignment of a stored entry's data in the archive, in bytes.
    pub data_alignment: u64,
    /// The ELF facts, or why the bytes are not a readable ELF file.
    pub elf: Result<ElfInfo, String>,
}

impl Library {
    /// Whether the ELF machine is the one the ABI directory promises.
    #[must_use]
    pub fn machine_matches_abi(&self) -> bool {
        match (&self.elf, self.abi.machine()) {
            (Ok(info), Some(machine)) => info.machine == machine,
            _ => false,
        }
    }
}

/// Every native library of an APK.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Inventory {
    /// The libraries, sorted by ABI directory then file name.
    pub libraries: Vec<Library>,
}

impl Inventory {
    /// Reads every `lib/<abi>/<name>.so` entry of the archive.
    ///
    /// # Errors
    ///
    /// An entry cannot be read from the archive. A file that is not
    /// readable ELF is not an error; it is the library's `elf` field.
    pub fn read(apk: &mut Apk) -> Result<Self, ApkError> {
        let mut found = Vec::new();
        for entry in apk.entries() {
            let Some(rest) = entry.name.strip_prefix("lib/") else {
                continue;
            };
            let Some((dir, file)) = rest.split_once('/') else {
                continue;
            };
            if file.contains('/') || !file.ends_with(".so") {
                continue;
            }
            found.push((
                entry.name.clone(),
                Abi::from_dir(dir),
                file.to_owned(),
                entry.size,
                entry.is_stored(),
                entry.data_alignment(),
            ));
        }
        let mut libraries = Vec::with_capacity(found.len());
        for (path, abi, file, size, stored, data_alignment) in found {
            let bytes = apk.read(&path)?;
            libraries.push(Library {
                path,
                abi,
                file,
                size,
                stored,
                data_alignment,
                elf: elf_info(&bytes),
            });
        }
        libraries.sort_by(|a, b| (&a.abi, &a.file).cmp(&(&b.abi, &b.file)));
        Ok(Self { libraries })
    }

    /// The ABIs that have libraries, in order.
    #[must_use]
    pub fn abis(&self) -> Vec<Abi> {
        let mut abis: Vec<Abi> = self.libraries.iter().map(|l| l.abi.clone()).collect();
        abis.dedup();
        abis
    }

    /// The libraries of one ABI.
    pub fn for_abi<'a>(&'a self, abi: &'a Abi) -> impl Iterator<Item = &'a Library> {
        self.libraries.iter().filter(move |l| &l.abi == abi)
    }

    /// The libraries of ABIs relift does not lift.
    pub fn unsupported(&self) -> impl Iterator<Item = &Library> {
        self.libraries.iter().filter(|l| !l.abi.supported())
    }
}

fn elf_info(bytes: &[u8]) -> Result<ElfInfo, String> {
    let object = relift_objfile::elf::parse(bytes).map_err(|e| e.to_string())?;
    let dynamic = object.dynamic.unwrap_or_default();
    Ok(ElfInfo {
        machine: object.machine,
        word_size: object.word_size,
        needed: dynamic.needed,
        soname: dynamic.soname,
    })
}
