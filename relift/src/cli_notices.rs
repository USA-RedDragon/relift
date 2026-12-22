//! The standalone `relift --licenses` action runs before project/config loading.
use std::ffi::{OsStr, OsString};
use std::io::{self, Write};

pub fn requested(mut args: impl Iterator<Item = OsString>) -> bool {
    args.next().as_deref() == Some(OsStr::new("--licenses")) && args.next().is_none()
}

pub fn write(mut out: impl Write) -> io::Result<()> {
    let notices = include_bytes!(concat!(env!("OUT_DIR"), "/cli-RUST-NOTICES.txt"));
    if !notices.is_empty() {
        return out.write_all(notices);
    }
    out.write_all(include_bytes!("../../LICENSE"))?;
    out.write_all(b"\nThis development build did not embed the Rust dependency notices.\n")
}
