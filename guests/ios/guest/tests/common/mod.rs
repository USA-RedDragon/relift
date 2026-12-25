#![allow(dead_code)]

//! Synthetic shared caches and Mach-O files, built byte by byte.

use std::path::{Path, PathBuf};

pub const ARM64: u32 = 0x0100_000c;
pub const LOAD: u32 = 0xc;
pub const WEAK: u32 = 0x8000_0018;
pub const REEXPORT: u32 = 0x8000_001f;
const BASE: u64 = 0x1_8000_0000;

pub fn scratch(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("ios-guest-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn pad8(mut v: Vec<u8>) -> Vec<u8> {
    v.push(0);
    while !v.len().is_multiple_of(8) {
        v.push(0);
    }
    v
}

pub fn words(cmd: u32, words: &[u32]) -> Vec<u8> {
    let mut c = Vec::new();
    c.extend(cmd.to_le_bytes());
    c.extend(((words.len() as u32 + 2) * 4).to_le_bytes());
    for w in words {
        c.extend(w.to_le_bytes());
    }
    c
}

pub fn dylib(cmd: u32, name: &str) -> Vec<u8> {
    let s = pad8(name.as_bytes().to_vec());
    let mut c = Vec::new();
    c.extend(cmd.to_le_bytes());
    c.extend(((24 + s.len()) as u32).to_le_bytes());
    for w in [24u32, 0, 0x0001_0000, 0x0001_0000] {
        c.extend(w.to_le_bytes());
    }
    c.extend(s);
    c
}

pub fn rpath(path: &str) -> Vec<u8> {
    let s = pad8(path.as_bytes().to_vec());
    let mut c = Vec::new();
    c.extend(0x8000_001cu32.to_le_bytes());
    c.extend(((12 + s.len()) as u32).to_le_bytes());
    c.extend(12u32.to_le_bytes());
    c.extend(s);
    c
}

pub fn build_version(platform: u32) -> Vec<u8> {
    words(0x32, &[platform, 0x000f_0000, 0x0010_0100, 0])
}

pub fn thin(file_type: u32, cmds: &[Vec<u8>]) -> Vec<u8> {
    let size: usize = cmds.iter().map(Vec::len).sum();
    let mut h = Vec::new();
    for w in [
        0xfeed_facfu32,
        ARM64,
        0,
        file_type,
        cmds.len() as u32,
        size as u32,
        0,
        0,
    ] {
        h.extend(w.to_le_bytes());
    }
    for c in cmds {
        h.extend(c);
    }
    h
}

/// A program or library linking `links` (command, name) on `platform`.
pub fn binary(file_type: u32, platform: u32, links: &[(u32, &str)], rpaths: &[&str]) -> Vec<u8> {
    let mut cmds = vec![build_version(platform)];
    cmds.extend(links.iter().map(|(c, n)| dylib(*c, n)));
    cmds.extend(rpaths.iter().map(|r| rpath(r)));
    thin(file_type, &cmds)
}

/// A shared cache of images `(install path, links)`, each a header with
/// a `__TEXT` segment and its link commands; returns the main file.
pub fn cache(name: &str, images: &[(&str, &[(u32, &str)])]) -> PathBuf {
    cache_init(name, images, &[])
}

/// Like [`cache`], the images in `inits` also have an `__init_offsets`
/// section.
pub fn cache_init(name: &str, images: &[(&str, &[(u32, &str)])], inits: &[&str]) -> PathBuf {
    let dir = scratch(&format!("{name}-cache"));
    let mut file = vec![0u8; 0x4000 + images.len() * 0x1000];
    let put32 =
        |f: &mut Vec<u8>, at: usize, v: u32| f[at..at + 4].copy_from_slice(&v.to_le_bytes());
    let put64 =
        |f: &mut Vec<u8>, at: usize, v: u64| f[at..at + 8].copy_from_slice(&v.to_le_bytes());
    file[..16].copy_from_slice(b"dyld_v1  arm64e\0");
    put64(&mut file, 0xE0, BASE);
    put64(&mut file, 0xE8, 0x10_0000);
    put32(&mut file, 0x138, 0x1000);
    put32(&mut file, 0x13C, 1);
    put32(&mut file, 0x1C0, 0x1100);
    put32(&mut file, 0x1C4, images.len() as u32);
    let len = file.len() as u64;
    put64(&mut file, 0x1000, BASE);
    put64(&mut file, 0x1008, len);
    put32(&mut file, 0x1000 + 52, 5);
    let mut names = 0x2000usize;
    for (i, (path, links)) in images.iter().enumerate() {
        let off = 0x4000 + i * 0x1000;
        let addr = BASE + off as u64;
        let e = 0x1100 + i * 32;
        put64(&mut file, e, addr);
        put32(&mut file, e + 24, names as u32);
        file[names..names + path.len()].copy_from_slice(path.as_bytes());
        names += path.len() + 1;
        let mut seg = Vec::new();
        seg.extend(0x19u32.to_le_bytes());
        let with_init = inits.contains(path);
        seg.extend((if with_init { 152u32 } else { 72 }).to_le_bytes());
        let mut n = [0u8; 16];
        n[..6].copy_from_slice(b"__TEXT");
        seg.extend(n);
        for w in [addr, 0x1000, off as u64, 0x1000] {
            seg.extend(w.to_le_bytes());
        }
        for w in [5u32, 5, u32::from(with_init), 0] {
            seg.extend(w.to_le_bytes());
        }
        if with_init {
            for name in ["__init_offsets", "__TEXT"] {
                let mut n = [0u8; 16];
                n[..name.len()].copy_from_slice(name.as_bytes());
                seg.extend(n);
            }
            for w in [addr + 0x100, 4] {
                seg.extend(w.to_le_bytes());
            }
            for w in [off as u32 + 0x100, 2, 0, 0, 0x16, 0, 0, 0] {
                seg.extend(w.to_le_bytes());
            }
        }
        let mut cmds = vec![seg];
        cmds.extend(links.iter().map(|(c, n)| dylib(*c, n)));
        let m = thin(6, &cmds);
        file[off..off + m.len()].copy_from_slice(&m);
    }
    let path = dir.join("dyld_shared_cache_arm64e");
    relift_cache::write_if_changed(&path, &file).unwrap();
    path
}

pub fn write(root: &Path, rel: &str, bytes: &[u8]) {
    let p = root.join(rel);
    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&p, bytes).unwrap();
}

pub fn info_plist(exec: &str) -> Vec<u8> {
    format!(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>\
         <key>CFBundleIdentifier</key><string>dev.test.app</string>\
         <key>CFBundleExecutable</key><string>{exec}</string></dict></plist>"
    )
    .into_bytes()
}

pub fn framework_plist(exec: &str) -> Vec<u8> {
    format!(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>\
         <key>CFBundleExecutable</key><string>{exec}</string></dict></plist>"
    )
    .into_bytes()
}
