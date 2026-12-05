//! The macOS guest: a Mach-O program and the images of the dyld shared
//! cache it loads, lifted per image for the runtime's macOS layer
//! (`runtime/guests/macos`), which plays the kernel: it maps the cache and
//! the program, starts the cache's own (lifted) dyld and answers BSD
//! system calls and Mach traps.

pub mod cpu;
pub mod image;
pub mod images;
pub mod lift;
pub mod profile;
pub mod program;
pub mod slice;
