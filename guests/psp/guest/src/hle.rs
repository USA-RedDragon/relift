//! The firmware functions the runtime serves high-level, by library and
//! NID. A module's import stubs are resolved against this table when it is
//! lifted: each stub gets an index into a table emitted with the module,
//! whose entries name the runtime's function by a stable identifier
//! (`RL_PSP_HLE_*` in `runtime/guests/psp/include/relift/psp/hle.h`), so
//! the runtime finds the function with no string lookup. An import the
//! table does not know gets [`UNKNOWN`]: reaching it stops the program with
//! a report naming the library and the NID.
//!
//! The NIDs are the ones the PSPSDK stub libraries (BSD) carry in their
//! `.rodata.sceNid` sections.

/// One function the runtime serves.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Known {
    /// The library that exports it.
    pub library: &'static str,
    /// Its NID.
    pub nid: u32,
    /// Its firmware name.
    pub name: &'static str,
    /// The C identifier of its runtime function.
    pub id: &'static str,
}

/// The identifier of an import the runtime does not serve.
pub const UNKNOWN: &str = "RL_PSP_HLE_UNKNOWN";

const fn k(library: &'static str, nid: u32, name: &'static str, id: &'static str) -> Known {
    Known {
        library,
        nid,
        name,
        id,
    }
}

/// Every function the runtime serves.
pub const KNOWN: &[Known] = &[
    k(
        "LoadExecForUser",
        0x0557_2A5F,
        "sceKernelExitGame",
        "RL_PSP_HLE_EXIT_GAME",
    ),
    k(
        "LoadExecForUser",
        0x2AC9_954B,
        "sceKernelExitGameWithStatus",
        "RL_PSP_HLE_EXIT_GAME_WITH_STATUS",
    ),
    k(
        "LoadExecForUser",
        0x4AC5_7943,
        "sceKernelRegisterExitCallback",
        "RL_PSP_HLE_REGISTER_EXIT_CALLBACK",
    ),
    k(
        "ThreadManForUser",
        0xE81C_AF8F,
        "sceKernelCreateCallback",
        "RL_PSP_HLE_CREATE_CALLBACK",
    ),
    k(
        "ThreadManForUser",
        0x8282_6F70,
        "sceKernelSleepThreadCB",
        "RL_PSP_HLE_SLEEP_THREAD_CB",
    ),
    k(
        "ThreadManForUser",
        0x9ACE_131E,
        "sceKernelSleepThread",
        "RL_PSP_HLE_SLEEP_THREAD",
    ),
    k(
        "IoFileMgrForUser",
        0x42EC_03AC,
        "sceIoWrite",
        "RL_PSP_HLE_IO_WRITE",
    ),
    k(
        "StdioForUser",
        0xA6BA_B2E9,
        "sceKernelStdout",
        "RL_PSP_HLE_STDOUT",
    ),
    k(
        "StdioForUser",
        0xF78B_A90A,
        "sceKernelStderr",
        "RL_PSP_HLE_STDERR",
    ),
];

/// The function the runtime serves for `nid` of `library`, if any.
#[must_use]
pub fn find(library: &str, nid: u32) -> Option<&'static Known> {
    KNOWN.iter().find(|f| f.library == library && f.nid == nid)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_known_function_is_unique() {
        for (i, a) in KNOWN.iter().enumerate() {
            for b in &KNOWN[i + 1..] {
                assert!(a.library != b.library || a.nid != b.nid, "{}", a.name);
                assert_ne!(a.id, b.id);
            }
        }
    }

    #[test]
    fn the_known_ids_are_the_runtime_header_s() {
        let h = include_str!("../../../../runtime/guests/psp/include/relift/psp/hle.h");
        for f in KNOWN {
            assert!(h.contains(f.id), "{} is not in hle.h", f.id);
        }
        assert!(h.contains(UNKNOWN));
    }

    #[test]
    fn finds_by_library_and_nid() {
        assert_eq!(
            find("IoFileMgrForUser", 0x42EC_03AC).map(|f| f.name),
            Some("sceIoWrite")
        );
        assert_eq!(find("ThreadManForUser", 0x42EC_03AC), None);
    }
}
