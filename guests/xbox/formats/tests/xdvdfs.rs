//! The XDVDFS reader on synthetic images from `common::build_xiso`.

mod common;

use common::*;
use relift_xbox_formats::xdvdfs::{Error, Xiso};
use relift_xbox_formats::{is_xbe, is_xiso};
use std::io::{Cursor, Read, Seek, SeekFrom};

fn open() -> Xiso<Cursor<Vec<u8>>> {
    Xiso::open(Cursor::new(build_xiso(&tree()))).expect("an XISO")
}

#[test]
fn reads_the_volume_and_root() {
    let img = build_xiso(&tree());
    assert!(is_xiso(&img));
    assert!(!is_xbe(&img));
    let mut x = open();
    assert_eq!(x.offset, 0);
    assert_eq!(x.volume.timestamp, 0x01D0_0000_1234_5678);
    assert_eq!(x.volume.root_size, 2048);
    let names: Vec<String> = x.root().unwrap().into_iter().map(|e| e.name).collect();
    assert_eq!(
        names,
        ["default.xbe", "empty.dat", "Many", "Media", "Readme.TXT"]
    );
}

#[test]
fn lists_and_reads_by_path_in_any_case() {
    let mut x = open();
    let media = x.list("MEDIA").unwrap();
    assert_eq!(media.len(), 2);
    assert!(media.iter().any(|e| e.name == "Sub" && e.is_dir()));
    assert_eq!(
        x.read_file("readme.txt").unwrap(),
        b"hello from a synthetic disc"
    );
    assert_eq!(x.read_file("/media/sub/DEEP.TXT").unwrap(), b"deep");
    assert_eq!(x.read_file("\\Media\\Sub\\deep.txt").unwrap(), b"deep");
    let big: Vec<u8> = (0..5000u32).map(|i| (i * 7) as u8).collect();
    assert_eq!(x.read_file("Media/Big.bin").unwrap(), big);
    assert_eq!(x.read_file("empty.dat").unwrap(), b"");
    assert!(x.list("Media/Sub/Void").unwrap().is_empty());
    assert_eq!(x.list("/").unwrap().len(), 5);
    assert!(matches!(x.read_file("nope"), Err(Error::NotFound(_))));
    assert!(matches!(x.read_file("Media"), Err(Error::IsADirectory(_))));
    assert!(matches!(
        x.read_file("readme.txt/x"),
        Err(Error::NotADirectory(_))
    ));
    assert!(matches!(x.list("readme.txt"), Err(Error::NotADirectory(_))));
}

#[test]
fn walks_everything_including_a_two_sector_table() {
    let mut x = open();
    let all = x.walk().unwrap();
    let many = x.lookup("many").unwrap().unwrap();
    assert!(many.size > 2048);
    assert_eq!(all.len(), 5 + 2 + 2 + 120);
    let paths: Vec<&str> = all.iter().map(|(p, _)| p.as_str()).collect();
    assert!(paths.contains(&"Media/Sub/Void"));
    assert!(paths.contains(&"Many/file_119.bin"));
    for i in [0usize, 57, 119] {
        let p = format!("Many/FILE_{i:03}.BIN");
        assert_eq!(x.read_file(&p).unwrap(), vec![i as u8; i + 1]);
    }
}

#[test]
fn extracts_to_a_writer() {
    let mut x = open();
    let mut out = Vec::new();
    let n = x.extract_path("media/big.bin", &mut out).unwrap();
    assert_eq!(n, 5000);
    assert_eq!(out[7], 49);
}

struct Sparse {
    lead: u64,
    body: Vec<u8>,
    pos: u64,
}

impl Read for Sparse {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let total = self.lead + self.body.len() as u64;
        if self.pos >= total {
            return Ok(0);
        }
        let n = buf.len().min((total - self.pos) as usize).min(1 << 16);
        for (i, b) in buf[..n].iter_mut().enumerate() {
            let p = self.pos + i as u64;
            *b = if p < self.lead {
                0
            } else {
                self.body[(p - self.lead) as usize]
            };
        }
        self.pos += n as u64;
        Ok(n)
    }
}

impl Seek for Sparse {
    fn seek(&mut self, to: SeekFrom) -> std::io::Result<u64> {
        let total = self.lead + self.body.len() as u64;
        self.pos = match to {
            SeekFrom::Start(p) => p,
            SeekFrom::End(d) => total.saturating_add_signed(d),
            SeekFrom::Current(d) => self.pos.saturating_add_signed(d),
        };
        Ok(self.pos)
    }
}

#[test]
fn finds_the_game_partition_of_a_full_image() {
    let r = Sparse {
        lead: 0x1830_0000,
        body: build_xiso(&tree()),
        pos: 0,
    };
    let mut x = Xiso::open(r).expect("a full image");
    assert_eq!(x.offset, 0x1830_0000);
    assert_eq!(x.read_file("media/sub/deep.txt").unwrap(), b"deep");
}

#[test]
fn rejects_a_non_image() {
    assert!(matches!(
        Xiso::open(Cursor::new(vec![0u8; 0x20000])),
        Err(Error::NotXiso)
    ));
}
