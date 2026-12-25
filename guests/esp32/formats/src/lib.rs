//! The ESP32 firmware formats: the app and bootloader image
//! (`esp_image_header_t`, its segments, checksum and appended SHA-256, and
//! the `esp_app_desc_t` in the first DROM segment), the partition table at
//! flash offset `0x8000`, the two-sector otadata that picks the running app,
//! and the raw flash dump that holds them all. Only plain images are read:
//! an image with flash encryption is refused, never decrypted. Every test
//! builds its input with [`synth`]; no firmware of anyone else is involved.

pub mod detect;
pub mod error;
pub mod flash;
pub mod image;
pub mod otadata;
pub mod partition;
pub mod synth;

pub use detect::{Kind, detect};
pub use error::{Error, Result};
pub use flash::{Boot, Flash};
pub use image::{AppDesc, Header, Image, SegClass, Segment};
pub use otadata::{OtaData, OtaEntry};
pub use partition::{Partition, Table};
