use std::path::Path;

use relift_objfile::{macho, pe};

type Products = Vec<(String, &'static str, bool)>;

use super::{BoxError, Settings, put};

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Target {
    Linux,
    Macos,
    Windows,
    Wasi,
}

impl Target {
    pub(super) fn select(names: &[String], kinds: &[String]) -> Result<Self, BoxError> {
        let native = match (std::env::consts::OS, std::env::consts::ARCH) {
            ("linux", "x86_64" | "aarch64") => Some(Self::Linux),
            ("macos", "aarch64") => Some(Self::Macos),
            ("windows", "x86_64") => Some(Self::Windows),
            _ => None,
        };
        let target = match names {
            [] => native.ok_or("unsupported native library host; specify --target")?,
            [name] => match name.as_str() {
                "linux-x64" | "linux-arm64"
                    if native == Some(Self::Linux) && Self::Linux.name() == name =>
                {
                    Self::Linux
                }
                "macos-arm64" => Self::Macos,
                "windows-x64" => Self::Windows,
                "wasm32-wasip1" => Self::Wasi,
                _ => return Err(format!("unsupported library target {name}").into()),
            },
            _ => return Err("select one target per library build".into()),
        };
        if target == Self::Wasi && !kinds.is_empty() {
            return Err("wasm32-wasip1 C emission does not accept --crate-type".into());
        }
        if target.extern_shared() && kinds.iter().any(|kind| kind == "static") {
            return Err(format!(
                "library target {} supports only --crate-type shared",
                target.name()
            )
            .into());
        }
        Ok(target)
    }

    pub(super) fn name(self) -> &'static str {
        match self {
            Self::Linux if self.arch() == "aarch64" => "linux-arm64",
            Self::Linux => "linux-x64",
            Self::Macos => "macos-arm64",
            Self::Windows => "windows-x64",
            Self::Wasi => "wasm32-wasip1",
        }
    }

    pub(super) fn arch(self) -> &'static str {
        match self {
            Self::Linux => std::env::consts::ARCH,
            Self::Macos => "aarch64",
            Self::Windows => "x86_64",
            Self::Wasi => "wasm32",
        }
    }

    pub(super) fn extern_shared(self) -> bool {
        matches!(self, Self::Macos | Self::Windows)
    }

    pub(super) fn validate_shared(
        self,
        path: &Path,
        namespace: &str,
        public: &[String],
    ) -> Result<(), BoxError> {
        let bytes = std::fs::read(path)?;
        let mut names = match self {
            Self::Macos => {
                let image = macho::parse_macho(&bytes)?;
                let id = format!("@rpath/lib{namespace}.dylib");
                if image.cpu_type != macho::CPU_TYPE_ARM64
                    || image.file_type != macho::MH_DYLIB
                    || image.flags & 0x80 == 0
                    || image.install_name.as_deref() != Some(&id)
                {
                    return Err(format!(
                        "{} is not a two-level arm64 dylib with install ID {id}",
                        path.display()
                    )
                    .into());
                }
                for lib in &image.dylibs {
                    if lib.name != "/usr/lib/libSystem.B.dylib" {
                        return Err(format!("non-OS dependency {}", lib.name).into());
                    }
                }
                image
                    .exports(bytes.as_slice())
                    .into_iter()
                    .filter(|(name, _, _)| {
                        !matches!(name.as_str(), "__mh_dylib_header" | "___dso_handle")
                    })
                    .map(|(name, address, _)| {
                        if address.is_none() || !name.starts_with('_') {
                            return Err(format!("unexpected Mach-O export {name}").into());
                        }
                        Ok(name[1..].to_owned())
                    })
                    .collect::<Result<Vec<_>, BoxError>>()?
            }
            Self::Windows => {
                let image = pe::Pe::parse(&bytes)?;
                if image.machine != pe::MACHINE_AMD64 || image.characteristics & pe::FILE_DLL == 0 {
                    return Err(format!("{} is not a Windows x64 DLL", path.display()).into());
                }
                for lib in image.imports().into_iter().chain(image.delay_imports()) {
                    let name = lib.dll.to_ascii_lowercase();
                    if !matches!(
                        name.as_str(),
                        "kernel32.dll" | "ucrtbase.dll" | "msvcrt.dll"
                    ) && !name
                        .strip_prefix("api-ms-win-crt-")
                        .and_then(|s| s.strip_suffix("-l1-1-0.dll"))
                        .is_some_and(|s| {
                            matches!(
                                s,
                                "conio"
                                    | "convert"
                                    | "environment"
                                    | "filesystem"
                                    | "heap"
                                    | "locale"
                                    | "math"
                                    | "multibyte"
                                    | "private"
                                    | "process"
                                    | "runtime"
                                    | "stdio"
                                    | "string"
                                    | "time"
                                    | "utility"
                            )
                        })
                    {
                        return Err(format!("non-OS dependency {}", lib.dll).into());
                    }
                }
                image
                    .exports()
                    .1
                    .into_iter()
                    .map(|export| {
                        export
                            .name
                            .filter(|_| export.forward.is_none())
                            .ok_or_else(|| {
                                format!(
                                    "unexpected unnamed or forwarded DLL export ordinal {}",
                                    export.ordinal
                                )
                                .into()
                            })
                    })
                    .collect::<Result<Vec<_>, BoxError>>()?
            }
            _ => {
                return Err(
                    format!("{} does not use the native shared linker", self.name()).into(),
                );
            }
        };
        let mut expected = public.to_vec();
        names.sort_unstable();
        expected.sort_unstable();
        if names != expected {
            return Err(format!(
                "{} exports {names:?}, expected {expected:?}",
                path.display()
            )
            .into());
        }
        Ok(())
    }

    pub(super) fn shared_plan(
        self,
        settings: &Settings,
        work: &Path,
        ns: &str,
        public: &[String],
        plan: &mut relift_build::Plan,
    ) -> Result<Products, BoxError> {
        let zig = crate::build::tool(&settings.toolchain.zig, "zig")
            .ok_or_else(|| format!("{} library builds require zig", self.name()))?;
        let (triple, shared, exports, flags, mut products) = match self {
            Self::Windows => {
                let exports = work.join("exports.def");
                let import = format!("lib{ns}.dll.a");
                put(&exports, format!("EXPORTS\n{}\n", public.join("\n")))?;
                let flags = vec![
                    exports.display().to_string(),
                    "-Xlinker".into(),
                    "--out-implib".into(),
                    "-Xlinker".into(),
                    work.join(&import).display().to_string(),
                ];
                (
                    "x86_64-windows-gnu",
                    format!("{ns}.dll"),
                    exports,
                    flags,
                    vec![(import, "import", true)],
                )
            }
            Self::Macos => {
                let exports = work.join("exports.list");
                let shared = format!("lib{ns}.dylib");
                let names = public
                    .iter()
                    .map(|name| format!("_{name}\n"))
                    .collect::<String>();
                put(&exports, names)?;
                let flags = vec![
                    format!("-Wl,-install_name,@rpath/{shared}"),
                    "-Xlinker".into(),
                    "-exported_symbols_list".into(),
                    "-Xlinker".into(),
                    exports.display().to_string(),
                ];
                ("aarch64-macos", shared, exports, flags, vec![])
            }
            _ => {
                return Err(
                    format!("{} does not use the native shared linker", self.name()).into(),
                );
            }
        };
        plan.cc = vec![
            relift_build::compiler_path(&zig)?,
            "cc".into(),
            "-target".into(),
            triple.into(),
            format!(
                "-mcpu={}",
                if self == Self::Windows {
                    "x86_64"
                } else {
                    "generic"
                }
            ),
        ];
        plan.output = work.join(&shared);
        plan.link_flags = vec!["-shared".into()];
        plan.link_flags.extend(flags);
        plan.link_inputs = vec![exports];
        products.insert(0, (shared, "shared", true));
        Ok(products)
    }
}
