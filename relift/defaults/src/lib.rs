//! Defaults used by the real CLI and by the docs. Keep this crate dependency-free
//! so docgen can evaluate them without rebuilding the CLI test suite.

/// The optimization of lifted C in a release build: `relift build` for this
/// host or for any `--target`, and the packages made from it (AppImage,
/// macOS app, APK, iOS app, Windows program). A release build is made
/// rarely and kept, so it pays for the smaller, faster code: a Nintendo DS
/// game's 650 lifted files hold 469 MB of x86-64 code at -O2 against 898 MB
/// at -O0, and run 3000 frames in 21.2 s against 27.4 s, for 4660 CPU
/// seconds of compiling against 1040 at -O0 and 4150 at -O1. A dev build
/// (`relift run`, `relift build --dev`) compiles lifted C at its guest's
/// own choice, the `LIFTED_OPT` of each guest module, which favors compile
/// time.
pub const RELEASE_LIFTED_OPT: &str = "-O2";

/// The default choice: the building computer's own CPU.
pub const THIS_COMPUTER: &str = "this-computer";

/// Optimize each compiled bank for size: in exact mode the device library
/// still does the work at each access and boundary.
pub const GB_LIFTED_OPT: &str = "-Os";

/// The optimization of lifted code in a dev build (`relift run`); a release
/// build uses [`RELEASE_LIFTED_OPT`]. Every access is a bus
/// call, so the lifted bodies are a small part of a run, and -O0 compiles
/// fastest.
pub const GBA_LIFTED_OPT: &str = "-O0";

/// The optimization of lifted CPU code in a dev build (`relift run`): -O1
/// runs a frame about twice as fast as -O0 and within a few percent of -O2,
/// which builds the most. A release build uses
/// [`RELEASE_LIFTED_OPT`].
pub const N64_LIFTED_OPT: &str = "-O1";

/// The optimization of lifted RSP code: its vector instructions are lane
/// helpers that cost nothing only once inlined, and an RSP task runs them
/// for every vertex and every audio sample.
pub const N64_RSP_OPT: &str = "-O2";

/// The optimization of lifted code in a dev build (`relift run`), as on the
/// GBA: every access is a bus call, and -O0 compiles fastest. A release
/// build uses [`RELEASE_LIFTED_OPT`].
pub const NDS_LIFTED_OPT: &str = "-O0";

/// The file an instrumented program writes when `LLVM_PROFILE_FILE` is
/// unset, below the folder of the program; the profile runtime puts the
/// process id for `%p`, so runs never overwrite each other. Giving
/// `--profile-use` this folder merges every run in it.
pub const RAW_NAME: &str = "profile/raw/%p.profraw";

/// The optimization of lifted code in a dev build (`relift run`), as on the
/// GBA: -O0 compiles fastest. A release build uses
/// [`RELEASE_LIFTED_OPT`].
pub const SMS_LIFTED_OPT: &str = "-O0";
