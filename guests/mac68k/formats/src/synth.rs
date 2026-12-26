//! Builders for synthetic inputs: every test and tool fixture is made here.
//! Nothing is copied from software or ROMs; a "ROM" is zeros with a
//! checksum word.

use std::io::Cursor;

use disk_core::filesystem::{
    CreateFileOptions, EditableFilesystem, Filesystem, ResourceForkSource,
};

use crate::code::{LOAD_SEG, MOVE_W_IMM_SP};

/// One resource to put in a synthetic fork.
#[derive(Debug, Clone)]
pub struct Res {
    /// The four-character type.
    pub kind: [u8; 4],
    /// The signed id.
    pub id: i16,
    /// The name, Mac Roman.
    pub name: Option<Vec<u8>>,
    /// The attribute byte.
    pub attrs: u8,
    /// The data.
    pub data: Vec<u8>,
}

impl Res {
    /// A resource with no name and no attributes.
    pub fn new(kind: &[u8; 4], id: i16, data: &[u8]) -> Self {
        Res {
            kind: *kind,
            id,
            name: None,
            attrs: 0,
            data: data.to_vec(),
        }
    }

    /// The same resource with a name.
    pub fn named(mut self, name: &str) -> Self {
        self.name = Some(name.as_bytes().to_vec());
        self
    }

    /// The same resource with an attribute byte.
    pub fn with_attrs(mut self, attrs: u8) -> Self {
        self.attrs = attrs;
        self
    }
}

fn w16(v: &mut Vec<u8>, n: u16) {
    v.extend_from_slice(&n.to_be_bytes());
}

fn w32(v: &mut Vec<u8>, n: u32) {
    v.extend_from_slice(&n.to_be_bytes());
}

/// A resource fork holding `resources`.
pub fn resource_fork(resources: &[Res]) -> Vec<u8> {
    let mut data = Vec::new();
    let mut offsets = Vec::new();
    for r in resources {
        offsets.push(data.len() as u32);
        w32(&mut data, r.data.len() as u32);
        data.extend_from_slice(&r.data);
    }
    let mut kinds: Vec<[u8; 4]> = Vec::new();
    for r in resources {
        if !kinds.contains(&r.kind) {
            kinds.push(r.kind);
        }
    }
    let type_list_len = 2 + kinds.len() * 8;
    let mut names = Vec::new();
    let mut refs = Vec::new();
    let mut entries = Vec::new();
    let mut ref_pos = type_list_len;
    for k in &kinds {
        let members: Vec<usize> = (0..resources.len())
            .filter(|i| &resources[*i].kind == k)
            .collect();
        entries.extend_from_slice(k);
        w16(&mut entries, (members.len() - 1) as u16);
        w16(&mut entries, ref_pos as u16);
        ref_pos += members.len() * 12;
        for i in members {
            let r = &resources[i];
            w16(&mut refs, r.id as u16);
            match &r.name {
                Some(n) => {
                    w16(&mut refs, names.len() as u16);
                    names.push(n.len() as u8);
                    names.extend_from_slice(n);
                }
                None => w16(&mut refs, 0xFFFF),
            }
            w32(&mut refs, (u32::from(r.attrs) << 24) | offsets[i]);
            w32(&mut refs, 0);
        }
    }
    let name_off = 28 + type_list_len + refs.len();
    let mut m = vec![0u8; 16];
    w32(&mut m, 0);
    w16(&mut m, 0);
    w16(&mut m, 0);
    w16(&mut m, 28);
    w16(&mut m, name_off as u16);
    if kinds.is_empty() {
        w16(&mut m, 0xFFFF);
    } else {
        w16(&mut m, (kinds.len() - 1) as u16);
        m.extend_from_slice(&entries);
        m.extend_from_slice(&refs);
        m.extend_from_slice(&names);
    }
    let mut out = vec![0u8; 256];
    out[0..4].copy_from_slice(&256u32.to_be_bytes());
    out[4..8].copy_from_slice(&(256 + data.len() as u32).to_be_bytes());
    out[8..12].copy_from_slice(&(data.len() as u32).to_be_bytes());
    out[12..16].copy_from_slice(&(m.len() as u32).to_be_bytes());
    out.extend_from_slice(&data);
    out.extend_from_slice(&m);
    out
}

/// A file to put on a synthetic volume.
#[derive(Debug, Clone)]
pub struct File {
    /// The name.
    pub name: String,
    /// The file type.
    pub file_type: [u8; 4],
    /// The creator.
    pub creator: [u8; 4],
    /// The data fork.
    pub data: Vec<u8>,
    /// The resource fork.
    pub rsrc: Vec<u8>,
}

fn options(f: &File) -> CreateFileOptions {
    CreateFileOptions {
        os_type: Some(f.file_type),
        os_creator: Some(f.creator),
        resource_fork: (!f.rsrc.is_empty()).then(|| ResourceForkSource::Data(f.rsrc.clone())),
        ..Default::default()
    }
}

/// A 400 KiB MFS volume holding `files`.
///
/// # Panics
///
/// A file cannot be added to the volume.
pub fn mfs_400k(name: &str, files: &[File]) -> Vec<u8> {
    let mut img = fs_mac::mfs::create_blank_mfs(400 * 1024, name).expect("blank MFS");
    {
        let mut fs = fs_mac::mfs::MfsFilesystem::open(Cursor::new(&mut img), 0).expect("open MFS");
        let root = fs.root().expect("root");
        for f in files {
            fs.create_file(
                &root,
                &f.name,
                &mut &f.data[..],
                f.data.len() as u64,
                &options(f),
            )
            .expect("create MFS file");
        }
        fs.sync_metadata().expect("sync MFS");
    }
    img
}

/// An 800 KiB HFS volume holding `files` in the root, and folders for names with `/`.
///
/// # Panics
///
/// A file cannot be added to the volume.
pub fn hfs_800k(name: &str, files: &[File]) -> Vec<u8> {
    let mut img = fs_mac::hfs::create_blank_hfs(800 * 1024, 1024, name).expect("blank HFS");
    {
        let mut fs = fs_mac::hfs::HfsFilesystem::open_for_edit(Cursor::new(&mut img), 0, None)
            .expect("open HFS");
        let root = fs.root().expect("root");
        for f in files {
            let mut parent = root.clone();
            let parts: Vec<&str> = f.name.split('/').collect();
            for dir in &parts[..parts.len() - 1] {
                let found = fs
                    .list_directory(&parent)
                    .expect("list")
                    .into_iter()
                    .find(|e| e.is_directory() && e.name == *dir);
                parent = match found {
                    Some(e) => e,
                    None => fs
                        .create_directory(&parent, dir, &Default::default())
                        .expect("create folder"),
                };
            }
            let leaf = parts[parts.len() - 1];
            fs.create_file(
                &parent,
                leaf,
                &mut &f.data[..],
                f.data.len() as u64,
                &options(f),
            )
            .expect("create HFS file");
        }
        fs.sync_metadata().expect("sync HFS");
    }
    img
}

/// A Disk Copy 4.2 file around `data` (400K, 720K, 800K or 1440K), with correct checksums.
///
/// # Panics
///
/// The size is not one of the standard floppy sizes.
pub fn dc42(name: &str, data: &[u8]) -> Vec<u8> {
    dsk_apple::dc42::encode_dc42(name, data).expect("standard floppy size")
}

/// A Disk Copy 4.2 file with tag bytes.
pub fn dc42_with_tags(name: &str, data: &[u8], tags: &[u8]) -> Vec<u8> {
    dsk_apple::dc42::encode_dc42_with_tags(name, data, tags)
}

/// A MacBinary file of version 1, 2 or 3 (any other value is 3).
///
/// # Panics
///
/// The name is empty or over 63 bytes.
pub fn macbinary(version: u8, f: &File) -> Vec<u8> {
    let name = f.name.as_bytes();
    assert!(!name.is_empty() && name.len() <= 63);
    let mut h = [0u8; 128];
    h[1] = name.len() as u8;
    h[2..2 + name.len()].copy_from_slice(name);
    h[65..69].copy_from_slice(&f.file_type);
    h[69..73].copy_from_slice(&f.creator);
    h[83..87].copy_from_slice(&(f.data.len() as u32).to_be_bytes());
    h[87..91].copy_from_slice(&(f.rsrc.len() as u32).to_be_bytes());
    if version != 1 {
        h[122] = if version == 2 { 129 } else { 130 };
        h[123] = 129;
        let crc = fs_mac::resource_fork::macbinary_crc16(&h[0..124]);
        h[124..126].copy_from_slice(&crc.to_be_bytes());
    }
    let mut out = h.to_vec();
    out.extend_from_slice(&f.data);
    out.resize(128 + f.data.len().div_ceil(128) * 128, 0);
    out.extend_from_slice(&f.rsrc);
    out.resize(out.len().div_ceil(128) * 128, 0);
    out
}

/// A disk with an Apple Partition Map and one `Apple_HFS` partition holding `volume`.
pub fn apm_disk(volume: &[u8]) -> Vec<u8> {
    let first = 64u32;
    let blocks = (volume.len() / 512) as u32;
    let apm = part_tables::apm::build_minimal_apm(
        &[("Apple_HFS".to_string(), first, blocks)],
        512,
        first + blocks,
    );
    let map = apm.build_apm_blocks(None);
    let mut out = vec![0u8; first as usize * 512];
    out[..map.len()].copy_from_slice(&map);
    out.extend_from_slice(volume);
    out
}

/// A `CODE 0` with the given A5 world sizes and one unloaded entry per
/// `(offset, segment)` pair.
pub fn code0(above: u32, below: u32, entries: &[(u16, u16)]) -> Vec<u8> {
    let mut v = Vec::new();
    w32(&mut v, above);
    w32(&mut v, below);
    w32(&mut v, entries.len() as u32 * 8);
    w32(&mut v, 32);
    for (off, seg) in entries {
        w16(&mut v, *off);
        w16(&mut v, MOVE_W_IMM_SP);
        w16(&mut v, *seg);
        w16(&mut v, LOAD_SEG);
    }
    v
}

/// A near `CODE n` whose body is `body`.
pub fn code_near(first_entry_offset: u16, entry_count: u16, body: &[u8]) -> Vec<u8> {
    let mut v = Vec::new();
    w16(&mut v, first_entry_offset);
    w16(&mut v, entry_count);
    v.extend_from_slice(body);
    v
}

/// A far `CODE n` header followed by `body`.
pub fn code_far(near: (u32, u32), far: (u32, u32), body: &[u8]) -> Vec<u8> {
    let mut v = Vec::new();
    w16(&mut v, 0xFFFF);
    w16(&mut v, 0);
    w32(&mut v, near.0);
    w32(&mut v, near.1);
    w32(&mut v, far.0);
    w32(&mut v, far.1);
    w32(&mut v, 0x28 + body.len() as u32);
    w32(&mut v, 0);
    w32(&mut v, 0x28 + body.len() as u32);
    w32(&mut v, 0);
    w32(&mut v, 0);
    v.extend_from_slice(body);
    v
}

/// A `vers` resource.
pub fn vers(
    major_bcd: u8,
    minor_bugfix: u8,
    stage: u8,
    pre: u8,
    region: u16,
    short: &str,
    long: &str,
) -> Vec<u8> {
    let mut v = vec![major_bcd, minor_bugfix, stage, pre];
    w16(&mut v, region);
    v.push(short.len() as u8);
    v.extend_from_slice(short.as_bytes());
    v.push(long.len() as u8);
    v.extend_from_slice(long.as_bytes());
    v
}

/// A `SIZE` resource.
pub fn size_res(flags: u16, preferred: u32, minimum: u32) -> Vec<u8> {
    let mut v = Vec::new();
    w16(&mut v, flags);
    w32(&mut v, preferred);
    w32(&mut v, minimum);
    v
}

/// Boot blocks with the `LK` signature and the given names, padded to two sectors.
pub fn boot_blocks(system: &str, shell: &str) -> Vec<u8> {
    let mut b = vec![0u8; 1024];
    b[0..2].copy_from_slice(&0x4C4Bu16.to_be_bytes());
    b[2..6].copy_from_slice(&0x6000_0086u32.to_be_bytes());
    b[6..8].copy_from_slice(&0x4418u16.to_be_bytes());
    for (at, name) in [(10, system), (26, shell)] {
        b[at] = name.len() as u8;
        b[at + 1..at + 1 + name.len()].copy_from_slice(name.as_bytes());
    }
    b[122..124].copy_from_slice(&10u16.to_be_bytes());
    b[124..126].copy_from_slice(&20u16.to_be_bytes());
    b
}

/// A ROM-sized zero image whose first four bytes are `checksum`.
pub fn rom(size: usize, checksum: u32) -> Vec<u8> {
    let mut v = vec![0u8; size];
    v[0..4].copy_from_slice(&checksum.to_be_bytes());
    v
}
