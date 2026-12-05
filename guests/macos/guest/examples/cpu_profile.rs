//! Prints `runtime/guests/macos/cpu_profile.c`:
//! `cargo run -p relift-macos --example cpu_profile > runtime/guests/macos/cpu_profile.c`.

fn main() {
    print!(
        "{}",
        relift_macos::profile::c_source(relift_macos::profile::MACOS_CPU)
    );
}
