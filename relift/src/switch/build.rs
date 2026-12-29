//! The Switch's part of [`crate::build`]'s pipeline: the runtime layers a
//! Switch program compiles, copies into its build directory and includes.

use crate::layers::Layers;

/// The guest address space a Switch program reserves at start: the
/// compact layout's, about 37 GiB.
pub const RESERVATION: u64 = 37 << 30;

/// The Switch runtime: the directories compiled into the runtime library,
/// the ones copied into the project's build directory and the include
/// directories of lifted code and of the runtime.
pub(crate) const SWITCH_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/arm64", "guests/switch"],
    mirror: &[
        "core",
        "cpus/arm64",
        "gpuapi/vk",
        "guests/switch",
        "host/android_display.c",
        "host/code_failure.h",
        "host/code_lock.h",
        "host/code_park.h",
        "host/code_swap.h",
        "host/code_threads.h",
        "host/code_trap.h",
        "host/metalfx.m",
        "host/android_sdl3.c",
        "host/apple_availability.c",
        "host/audio_sdl3.c",
        "host/av1_dav1d.c",
        "host/data_sdl3.c",
        "host/dav1d",
        "host/ios_sdl3.c",
        "host/keep_awake.h",
        "host/keep_awake_win.h",
        "host/menu_rmlui.cpp",
        "host/opus_libopus.c",
        "host/vp9_libvpx.c",
        "host/vpx",
        "host/window_sdl3.c",
        "third_party/renderdoc",
        "third_party/zstd",
    ],
    lifted_inc: &["core/include", "cpus/arm64/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm64/include",
        "cpus/arm64",
        "guests/switch",
        "gpuapi/vk",
    ],
    ..Layers::BASE
};
