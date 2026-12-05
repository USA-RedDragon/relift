//! Which slice of a fat file a build lifts. A fat file is input only: the
//! build picks one slice and makes one program for the host.
//!
//! By default the slice of the host's own architecture wins, because lifted
//! code of the same architecture needs no memory-order fences (x86 on Arm)
//! and no flag model: on an Arm host arm64e, then arm64; on an x86 host
//! x86_64h when the host has AVX2 (the Haswell slice may use it), then
//! x86_64. A slice of the other architecture is taken only when the file
//! has none of the host's. A project may force a slice by its name (for
//! tests). The two slices of one program are the same source compiled
//! twice, so each is exact only to its own run on the Mac: floating point
//! may differ (arm64 clang fuses multiply-adds), and their functions never
//! mix.

use relift_objfile::macho::{self, Slice};

/// The host a build is for, as the slice choice needs it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Host {
    /// A 64-bit Arm host.
    Arm64,
    /// An x86-64 host, and whether it has AVX2.
    X86_64 {
        /// The host runs AVX2.
        avx2: bool,
    },
}

impl Host {
    /// The host relift runs on, for a build for this host.
    pub fn this() -> Host {
        #[cfg(target_arch = "x86_64")]
        let host = Host::X86_64 {
            avx2: std::arch::is_x86_feature_detected!("avx2"),
        };
        #[cfg(not(target_arch = "x86_64"))]
        let host = Host::Arm64;
        host
    }

    /// The slice names this host prefers, best first, then the others.
    pub fn order(self) -> &'static [&'static str] {
        match self {
            Host::Arm64 => &["arm64e", "arm64", "x86_64h", "x86_64"],
            Host::X86_64 { avx2: true } => &["x86_64h", "x86_64", "arm64e", "arm64"],
            Host::X86_64 { avx2: false } => &["x86_64", "arm64e", "arm64"],
        }
    }
}

/// The slice of `slices` a build for `host` lifts, or the one named
/// `forced`.
///
/// # Errors
///
/// The forced slice is not in the file, or no slice is one relift lifts.
pub fn choose(slices: &[Slice], host: Host, forced: Option<&str>) -> Result<Slice, String> {
    let names: Vec<String> = slices.iter().map(Slice::arch_name).collect();
    if let Some(want) = forced {
        return slices
            .iter()
            .find(|s| s.arch_name() == want)
            .copied()
            .ok_or_else(|| format!("the file has no {want} slice (it has {})", names.join(", ")));
    }
    host.order()
        .iter()
        .find_map(|want| slices.iter().find(|s| s.arch_name() == *want))
        .copied()
        .ok_or_else(|| {
            format!(
                "no slice relift lifts for this host (the file has {})",
                names.join(", ")
            )
        })
}

/// The thin file of `file` (fat or thin) a build for `host` lifts, with its
/// slice.
///
/// # Errors
///
/// As [`choose`], or the bytes are not a Mach-O file.
pub fn thin(file: &[u8], host: Host, forced: Option<&str>) -> Result<(Slice, Vec<u8>), String> {
    let all = macho::thin_files(file).map_err(|e| e.to_string())?;
    let slices: Vec<Slice> = all.iter().map(|(s, _)| *s).collect();
    let s = choose(&slices, host, forced)?;
    let bytes = all
        .iter()
        .find(|(t, _)| *t == s)
        .map(|(_, b)| b.to_vec())
        .unwrap_or_default();
    Ok((s, bytes))
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_objfile::macho::{
        CPU_SUBTYPE_ARM64E, CPU_SUBTYPE_X86_64_H, CPU_TYPE_ARM64, CPU_TYPE_X86_64,
    };

    fn s(cpu_type: u32, cpu_subtype: u32) -> Slice {
        Slice {
            cpu_type,
            cpu_subtype,
            offset: 0,
            size: 0,
        }
    }

    #[test]
    fn each_host_takes_its_own_architecture_first() {
        let fat = [
            s(CPU_TYPE_X86_64, 3),
            s(CPU_TYPE_X86_64, CPU_SUBTYPE_X86_64_H),
            s(CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64E),
        ];
        let name = |h, f| choose(&fat, h, f).map(|s| s.arch_name());
        assert_eq!(name(Host::Arm64, None).as_deref(), Ok("arm64e"));
        assert_eq!(
            name(Host::X86_64 { avx2: true }, None).as_deref(),
            Ok("x86_64h")
        );
        assert_eq!(
            name(Host::X86_64 { avx2: false }, None).as_deref(),
            Ok("x86_64")
        );
        assert_eq!(name(Host::Arm64, Some("x86_64")).as_deref(), Ok("x86_64"));
        assert!(name(Host::Arm64, Some("arm64")).is_err());
    }

    #[test]
    fn a_file_without_the_hosts_architecture_falls_back_to_the_other() {
        let arm = [s(CPU_TYPE_ARM64, 0)];
        assert_eq!(
            choose(&arm, Host::X86_64 { avx2: true }, None).map(|s| s.arch_name()),
            Ok("arm64".to_string())
        );
        let intel = [s(CPU_TYPE_X86_64, 3)];
        assert_eq!(
            choose(&intel, Host::Arm64, None).map(|s| s.arch_name()),
            Ok("x86_64".to_string())
        );
        assert!(choose(&[s(7, 3)], Host::Arm64, None).is_err());
    }
}
