//! Synthetic firmware for tests and tools: app and bootloader images,
//! partition tables, otadata and whole flash dumps; never real firmware.

use md5::{Digest, Md5};
use sha2::Sha256;

use crate::image::{APP_DESC_LEN, APP_DESC_MAGIC, CHECKSUM_SEED, HEADER_LEN, MAGIC};
use crate::otadata::{SECTOR, seq_crc};
use crate::partition::{self, Partition};

/// One segment to write.
#[derive(Clone, Debug)]
pub struct Seg {
    /// The load address.
    pub load_addr: u32,
    /// The data.
    pub data: Vec<u8>,
}

impl Seg {
    /// A segment at `load_addr` of `len` pattern bytes.
    #[must_use]
    pub fn filled(load_addr: u32, len: usize) -> Seg {
        Seg {
            load_addr,
            data: (0..len)
                .map(|i| (i as u32 ^ load_addr >> 8).wrapping_mul(31) as u8)
                .collect(),
        }
    }
}

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct ImageSpec {
    /// The segments in order.
    pub segments: Vec<Seg>,
    /// The entry address.
    pub entry: u32,
    /// The SPI mode byte.
    pub spi_mode: u8,
    /// The SPI speed nibble.
    pub spi_speed: u8,
    /// The flash size nibble.
    pub spi_size: u8,
    /// The chip id.
    pub chip_id: u16,
    /// The old minimal chip revision byte.
    pub min_chip_rev: u8,
    /// The minimal chip revision, major * 100 + minor.
    pub min_chip_rev_full: u16,
    /// The maximal chip revision, major * 100 + minor.
    pub max_chip_rev_full: u16,
    /// Append a SHA-256 of the image.
    pub hash_appended: bool,
}

impl Default for ImageSpec {
    fn default() -> ImageSpec {
        ImageSpec {
            segments: Vec::new(),
            entry: 0x4008_0400,
            spi_mode: 2,
            spi_speed: 0,
            spi_size: 2,
            chip_id: 0,
            min_chip_rev: 0,
            min_chip_rev_full: 0,
            max_chip_rev_full: 399,
            hash_appended: true,
        }
    }
}

/// Build an image from `spec`.
#[must_use]
pub fn image(spec: &ImageSpec) -> Vec<u8> {
    let mut v = vec![0u8; HEADER_LEN];
    v[0] = MAGIC;
    v[1] = spec.segments.len() as u8;
    v[2] = spec.spi_mode;
    v[3] = (spec.spi_size << 4) | (spec.spi_speed & 0xF);
    v[4..8].copy_from_slice(&spec.entry.to_le_bytes());
    v[8] = 0xEE;
    v[12..14].copy_from_slice(&spec.chip_id.to_le_bytes());
    v[14] = spec.min_chip_rev;
    v[15..17].copy_from_slice(&spec.min_chip_rev_full.to_le_bytes());
    v[17..19].copy_from_slice(&spec.max_chip_rev_full.to_le_bytes());
    v[23] = u8::from(spec.hash_appended);
    let mut sum = CHECKSUM_SEED;
    for s in &spec.segments {
        v.extend_from_slice(&s.load_addr.to_le_bytes());
        v.extend_from_slice(&(s.data.len() as u32).to_le_bytes());
        v.extend_from_slice(&s.data);
        sum = s.data.iter().fold(sum, |a, &b| a ^ b);
    }
    v.resize((v.len() | 0xF) + 1, 0);
    *v.last_mut().expect("the image has a checksum byte") = sum;
    if spec.hash_appended {
        let h = Sha256::digest(&v);
        v.extend_from_slice(&h);
    }
    v
}

/// The fields of a synthetic `esp_app_desc_t`.
#[derive(Clone, Debug)]
pub struct DescSpec {
    /// The secure version.
    pub secure_version: u32,
    /// The app version.
    pub version: String,
    /// The project name.
    pub project_name: String,
    /// The compile time.
    pub time: String,
    /// The compile date.
    pub date: String,
    /// The IDF version.
    pub idf_ver: String,
    /// The ELF SHA-256.
    pub app_elf_sha256: [u8; 32],
}

impl Default for DescSpec {
    fn default() -> DescSpec {
        DescSpec {
            secure_version: 0,
            version: "1.0.0".to_string(),
            project_name: "synth_app".to_string(),
            time: "12:00:00".to_string(),
            date: "Dec 25 2026".to_string(),
            idf_ver: "v6.1".to_string(),
            app_elf_sha256: core::array::from_fn(|i| i as u8),
        }
    }
}

fn put_str(d: &mut [u8], s: &str) {
    let n = s.len().min(d.len() - 1);
    d[..n].copy_from_slice(&s.as_bytes()[..n]);
}

/// Build a 256-byte `esp_app_desc_t`.
#[must_use]
pub fn app_desc(spec: &DescSpec) -> Vec<u8> {
    let mut d = vec![0u8; APP_DESC_LEN];
    d[0..4].copy_from_slice(&APP_DESC_MAGIC.to_le_bytes());
    d[4..8].copy_from_slice(&spec.secure_version.to_le_bytes());
    put_str(&mut d[16..48], &spec.version);
    put_str(&mut d[48..80], &spec.project_name);
    put_str(&mut d[80..96], &spec.time);
    put_str(&mut d[96..112], &spec.date);
    put_str(&mut d[112..144], &spec.idf_ver);
    d[144..176].copy_from_slice(&spec.app_elf_sha256);
    d
}

/// The segments of a typical app: DROM with the app description, DRAM,
/// IRAM, IROM, RTC fast and RTC slow.
#[must_use]
pub fn app_segments(desc: &DescSpec) -> Vec<Seg> {
    let mut drom = app_desc(desc);
    drom.extend((0..0x100u32).map(|i| i as u8));
    vec![
        Seg {
            load_addr: 0x3F40_0020,
            data: drom,
        },
        Seg::filled(0x3FFB_0000, 0x80),
        Seg::filled(0x4008_0000, 0x404),
        Seg::filled(0x400D_0020, 0x800),
        Seg::filled(0x400C_0000, 0x20),
        Seg::filled(0x5000_0000, 0x10),
    ]
}

/// An app image with the description `desc`.
#[must_use]
pub fn app(desc: &DescSpec) -> Vec<u8> {
    image(&ImageSpec {
        segments: app_segments(desc),
        entry: 0x4008_0404,
        ..ImageSpec::default()
    })
}

/// A bootloader image: IRAM and DRAM segments only, no appended hash.
#[must_use]
pub fn bootloader() -> Vec<u8> {
    image(&ImageSpec {
        segments: vec![
            Seg::filled(0x3FFF_0030, 0x60),
            Seg::filled(0x4007_8000, 0x300),
            Seg::filled(0x4008_0400, 0x200),
        ],
        entry: 0x4008_0400,
        hash_appended: false,
        ..ImageSpec::default()
    })
}

/// A partition with the given fields and no flags.
#[must_use]
pub fn part(ptype: u8, subtype: u8, offset: u32, size: u32, label: &str) -> Partition {
    Partition {
        ptype,
        subtype,
        offset,
        size,
        label: label.to_string(),
        flags: 0,
    }
}

/// The partitions of a 4 MB flash with NVS, otadata, PHY data, a factory
/// app and two OTA slots.
#[must_use]
pub fn partitions() -> Vec<Partition> {
    vec![
        part(1, 0x02, 0x9000, 0x4000, "nvs"),
        part(1, 0x00, 0xD000, 0x2000, "otadata"),
        part(1, 0x01, 0xF000, 0x1000, "phy_init"),
        part(0, 0x00, 0x1_0000, 0x10_0000, "factory"),
        part(0, 0x10, 0x11_0000, 0x10_0000, "ota_0"),
        part(0, 0x11, 0x21_0000, 0x10_0000, "ota_1"),
    ]
}

/// Build a partition table sector (4 KiB, erased after the end marker),
/// with the MD5 entry when `md5` is set.
#[must_use]
pub fn table(parts: &[Partition], md5: bool) -> Vec<u8> {
    let mut v = Vec::new();
    for p in parts {
        v.extend_from_slice(&partition::MAGIC.to_le_bytes());
        v.push(p.ptype);
        v.push(p.subtype);
        v.extend_from_slice(&p.offset.to_le_bytes());
        v.extend_from_slice(&p.size.to_le_bytes());
        let mut label = [0u8; 16];
        let n = p.label.len().min(16);
        label[..n].copy_from_slice(&p.label.as_bytes()[..n]);
        v.extend_from_slice(&label);
        v.extend_from_slice(&p.flags.to_le_bytes());
    }
    if md5 {
        let h = Md5::digest(&v);
        v.extend_from_slice(&partition::MAGIC_MD5.to_le_bytes());
        v.extend_from_slice(&[0xFF; 14]);
        v.extend_from_slice(&h);
    }
    v.resize(0x1000, 0xFF);
    v
}

/// One otadata entry: sequence and state, with the CRC IDF writes.
#[must_use]
pub fn ota_entry(seq: u32, state: u32) -> [u8; 32] {
    let mut e = [0xFFu8; 32];
    e[0..4].copy_from_slice(&seq.to_le_bytes());
    e[24..28].copy_from_slice(&state.to_le_bytes());
    e[28..32].copy_from_slice(&seq_crc(seq).to_le_bytes());
    e
}

/// The two otadata sectors, erased where `entries` has `None`.
#[must_use]
pub fn otadata(entries: [Option<[u8; 32]>; 2]) -> Vec<u8> {
    let mut v = vec![0xFFu8; 2 * SECTOR];
    for (i, e) in entries.iter().enumerate() {
        if let Some(e) = e {
            v[i * SECTOR..i * SECTOR + 32].copy_from_slice(e);
        }
    }
    v
}

/// An erased flash of `size` bytes with each `(offset, bytes)` written.
#[must_use]
pub fn flash(size: usize, parts: &[(u32, &[u8])]) -> Vec<u8> {
    let mut v = vec![0xFFu8; size];
    for (at, b) in parts {
        let at = *at as usize;
        v[at..at + b.len()].copy_from_slice(b);
    }
    v
}

/// A 4 MB flash with the bootloader, [`partitions`] with MD5, the given
/// otadata, a factory app and an app in each OTA slot (project names
/// `factory`, `ota_0`, `ota_1`).
#[must_use]
pub fn full_flash(ota: Option<Vec<u8>>) -> Vec<u8> {
    let boot = bootloader();
    let pt = table(&partitions(), true);
    let named = |n: &str| {
        app(&DescSpec {
            project_name: n.to_string(),
            ..DescSpec::default()
        })
    };
    let (f, a, b) = (named("factory"), named("ota_0"), named("ota_1"));
    let mut w: Vec<(u32, &[u8])> = vec![
        (0x1000, &boot),
        (0x8000, &pt),
        (0x1_0000, &f),
        (0x11_0000, &a),
        (0x21_0000, &b),
    ];
    if let Some(o) = &ota {
        w.push((0xD000, o));
    }
    flash(4 << 20, &w)
}
