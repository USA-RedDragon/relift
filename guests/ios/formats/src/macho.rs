//! Platform, version and encryption checks of an app's Mach-O files.

use crate::Error;
use relift_objfile::macho::{self, CPU_TYPE_ARM64};

/// `LC_BUILD_VERSION` platform of iOS.
pub const PLATFORM_IOS: u32 = 2;
/// `LC_BUILD_VERSION` platform of macOS.
pub const PLATFORM_MACOS: u32 = 1;
/// `LC_BUILD_VERSION` platform of Mac Catalyst.
pub const PLATFORM_MACCATALYST: u32 = 6;
/// `LC_BUILD_VERSION` platform of the iOS simulator.
pub const PLATFORM_IOS_SIMULATOR: u32 = 7;

/// What the checks learned of one binary.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BinaryInfo {
    /// Path inside the app.
    pub path: String,
    /// Platform number (2 iOS, 6 Mac Catalyst).
    pub platform: u32,
    /// Minimum OS, packed `xxxx.yy.zz`.
    pub minos: u32,
    /// SDK, packed `xxxx.yy.zz`.
    pub sdk: u32,
    /// The slice is arm64e.
    pub arm64e: bool,
    /// File type (2 executable, 6 dylib).
    pub file_type: u32,
}

/// Formats a packed version as `x.y.z`.
pub fn version_string(v: u32) -> String {
    format!("{}.{}.{}", v >> 16, (v >> 8) & 0xff, v & 0xff)
}

/// Reads and checks a binary: arm64 slice, iOS (or Mac Catalyst)
/// platform, not encrypted.
///
/// # Errors
///
/// The file is malformed, has no arm64 slice, names another platform or
/// is encrypted.
pub fn check_binary(path: &str, file: &[u8]) -> Result<BinaryInfo, Error> {
    let bad = |reason: String| Error::MachO {
        path: path.to_string(),
        reason,
    };
    let thin = macho::thin_files(file).map_err(|e| bad(e.to_string()))?;
    let (slice, bytes) = thin
        .into_iter()
        .find(|(s, _)| s.cpu_type == CPU_TYPE_ARM64)
        .ok_or_else(|| Error::NoArm64 {
            path: path.to_string(),
        })?;
    let m = macho::parse_macho(bytes).map_err(|e| bad(e.to_string()))?;
    let (platform, minos, sdk) =
        m.build_version
            .or(m.version_min)
            .ok_or_else(|| Error::NoPlatform {
                path: path.to_string(),
            })?;
    let owned = path.to_string();
    match platform {
        PLATFORM_IOS | PLATFORM_MACCATALYST => {}
        PLATFORM_IOS_SIMULATOR => return Err(Error::Simulator { path: owned }),
        PLATFORM_MACOS => return Err(Error::MacOs { path: owned }),
        platform => {
            return Err(Error::UnsupportedPlatform {
                path: owned,
                platform,
            });
        }
    }
    if m.encryption.is_some_and(|(_, _, id)| id != 0) {
        return Err(Error::Encrypted { path: owned });
    }
    Ok(BinaryInfo {
        path: owned,
        platform,
        minos,
        sdk,
        arm64e: slice.cpu_subtype == macho::CPU_SUBTYPE_ARM64E,
        file_type: m.file_type,
    })
}
