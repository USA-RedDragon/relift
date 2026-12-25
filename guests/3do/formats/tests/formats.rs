use relift_3do_formats::aif::{EntryWord, HEADER_LEN};
use relift_3do_formats::synth::{self, Node, Spec};
use relift_3do_formats::{Aif, Error, Image, Kind, SectorLayout, Volume};

fn file(name: &str, data: &[u8]) -> Node {
    Node::File(name.to_owned(), data.to_vec())
}

fn dir(name: &str, kids: Vec<Node>) -> Node {
    Node::Dir(name.to_owned(), kids)
}

fn tree() -> Vec<Node> {
    let big: Vec<u8> = (0..5000u32).map(|i| (i % 251) as u8).collect();
    vec![
        file("alpha", b"hello"),
        dir(
            "sub",
            vec![file("beta", &big), dir("deep", vec![file("gamma", b"g")])],
        ),
        file("zeta", b""),
    ]
}

fn spec(raw: bool, budget: usize) -> Spec {
    Spec {
        root: tree(),
        raw,
        dir_block_budget: budget,
        ..Spec::default()
    }
}

#[test]
fn label_fields_are_decoded() {
    let img = synth::image(&spec(false, 2048));
    let v = Volume::parse(&img).expect("a valid volume");
    let l = v.label();
    assert_eq!(l.name, "VOL");
    assert_eq!(l.comment, "synthetic");
    assert_eq!(l.version, 1);
    assert_eq!(l.volume_id, 7);
    assert_eq!(l.block_size, 2048);
    assert_eq!(l.block_count as usize, img.len() / 2048);
    assert_eq!(l.root_id, 0x100);
    assert_eq!(l.root_avatars.len(), 1);
    assert_eq!(v.layout(), SectorLayout::Cooked);
}

#[test]
fn nested_directories_walk_depth_first() {
    let img = synth::image(&spec(false, 2048));
    let v = Volume::parse(&img).expect("a valid volume");
    let paths: Vec<String> = v
        .walk()
        .expect("walks")
        .into_iter()
        .map(|(p, _)| p)
        .collect();
    assert_eq!(
        paths,
        [
            "/alpha",
            "/sub",
            "/sub/beta",
            "/sub/deep",
            "/sub/deep/gamma",
            "/zeta"
        ]
    );
}

#[test]
fn files_read_by_path_across_blocks() {
    let img = synth::image(&spec(false, 2048));
    let v = Volume::parse(&img).expect("a valid volume");
    assert_eq!(v.read_file("alpha").expect("reads"), b"hello");
    assert_eq!(v.read_file("/sub/deep/gamma").expect("reads"), b"g");
    let beta = v.read_file("sub/beta").expect("reads");
    assert_eq!(beta.len(), 5000);
    assert_eq!(beta[4999], (4999u32 % 251) as u8);
    assert!(v.read_file("zeta").expect("reads").is_empty());
}

#[test]
fn multi_block_directories_chain() {
    let kids: Vec<Node> = (0..9)
        .map(|i| file(&format!("f{i}"), format!("data{i}").as_bytes()))
        .collect();
    let s = Spec {
        root: kids,
        dir_block_budget: 20 + 72 * 2,
        ..Spec::default()
    };
    let img = synth::image(&s);
    let v = Volume::parse(&img).expect("a valid volume");
    assert_eq!(v.label().root_blocks, 5);
    let root = v.root().expect("root reads");
    assert_eq!(root.len(), 9);
    assert_eq!(v.read_file("f8").expect("reads"), b"data8");
    assert_eq!(v.read_file("f3").expect("reads"), b"data3");
}

#[test]
fn raw_and_cooked_images_agree() {
    let cooked = synth::image(&spec(false, 164));
    let raw = synth::image(&spec(true, 164));
    assert_eq!(raw.len() / 2352, cooked.len() / 2048);
    let a = Volume::parse(&cooked).expect("cooked");
    let b = Volume::parse(&raw).expect("raw");
    assert_eq!(a.layout(), SectorLayout::Cooked);
    assert_eq!(b.layout(), SectorLayout::RawMode1);
    assert_eq!(a.walk().expect("walks"), b.walk().expect("walks"));
    assert_eq!(
        a.read_file("sub/beta").expect("reads"),
        b.read_file("sub/beta").expect("reads")
    );
}

#[test]
fn entry_fields_and_kinds() {
    let img = synth::image(&spec(false, 2048));
    let v = Volume::parse(&img).expect("a valid volume");
    let e = v.find("alpha").expect("found");
    assert_eq!(e.kind(), Kind::File);
    assert_eq!(&e.type_code, b"data");
    assert_eq!(e.byte_count, 5);
    assert_eq!(e.block_count, 1);
    assert_eq!(e.avatars.len(), 1);
    assert!(v.find("sub").expect("found").is_dir());
}

#[test]
fn path_errors() {
    let img = synth::image(&spec(false, 2048));
    let v = Volume::parse(&img).expect("a valid volume");
    assert_eq!(v.find("nope"), Err(Error::NotFound("nope".to_owned())));
    assert_eq!(
        v.find("alpha/x"),
        Err(Error::NotADirectory("alpha/x".to_owned()))
    );
    assert_eq!(v.read_file("sub"), Err(Error::NotAFile("sub".to_owned())));
    assert!(matches!(v.find(""), Err(Error::NotFound(_))));
}

#[test]
fn image_errors() {
    assert_eq!(Volume::parse(&[]).err(), Some(Error::TooShort(0)));
    assert_eq!(
        Volume::parse(&[0u8; 3000]).err(),
        Some(Error::BadImageSize(3000))
    );
    assert!(matches!(
        Volume::parse(&vec![0u8; 2048]).err(),
        Some(Error::BadLabel(_))
    ));
    let mut raw = synth::image(&spec(true, 2048));
    raw[15] = 2;
    assert_eq!(Volume::parse(&raw).err(), Some(Error::UnsupportedMode(2)));
}

#[test]
fn label_errors() {
    let good = synth::image(&spec(false, 2048));
    let mut bad = good.clone();
    bad[3] = 0;
    assert!(matches!(
        Volume::parse(&bad).err(),
        Some(Error::BadLabel(_))
    ));
    let mut bad = good.clone();
    bad[76..80].copy_from_slice(&512u32.to_be_bytes());
    assert_eq!(Volume::parse(&bad).err(), Some(Error::BadBlockSize(512)));
    let mut bad = good.clone();
    bad[96..100].copy_from_slice(&8u32.to_be_bytes());
    assert!(matches!(
        Volume::parse(&bad).err(),
        Some(Error::BadLabel(_))
    ));
}

#[test]
fn directory_errors() {
    let good = synth::image(&spec(false, 2048));
    let v = Volume::parse(&good).expect("a valid volume");
    let root_block = v.label().root_avatars[0] as usize;
    let mut bad = good.clone();
    let at = root_block * 2048;
    bad[at + 16..at + 20].copy_from_slice(&4u32.to_be_bytes());
    let v = Volume::parse(&bad).expect("label is fine");
    assert!(matches!(v.root(), Err(Error::BadDirectory(_))));
    let mut bad = good.clone();
    bad[100..104].copy_from_slice(&9999u32.to_be_bytes());
    let v = Volume::parse(&bad).expect("label is fine");
    assert_eq!(v.root(), Err(Error::SectorOutOfRange(9999)));
    let mut bad = good;
    bad[at + 12..at + 16].copy_from_slice(&30u32.to_be_bytes());
    let v = Volume::parse(&bad).expect("label is fine");
    assert!(matches!(v.root(), Err(Error::BadDirectory(_))));
}

#[test]
fn file_running_past_the_image_is_an_error() {
    let img = synth::image(&spec(false, 2048));
    let v = Volume::parse(&img).expect("a valid volume");
    let at = v.label().root_avatars[0] as usize * 2048 + 20 + 16;
    let mut bad = img.clone();
    bad[at..at + 4].copy_from_slice(&1_000_000u32.to_be_bytes());
    let v = Volume::parse(&bad).expect("label is fine");
    assert!(matches!(
        v.read_file("alpha"),
        Err(Error::SectorOutOfRange(_))
    ));
}

#[test]
fn image_detects_layout() {
    let raw = synth::image(&spec(true, 2048));
    assert_eq!(
        Image::new(&raw).expect("raw").layout(),
        SectorLayout::RawMode1
    );
    let cooked = synth::image(&spec(false, 2048));
    let i = Image::new(&cooked).expect("cooked");
    assert_eq!(i.layout(), SectorLayout::Cooked);
    assert_eq!(i.blocks(), cooked.len() / 2048);
    assert!(i.block(i.blocks() as u32).is_none());
}

#[test]
fn aif_entry_is_the_bl_target() {
    for big in [false, true] {
        let img = synth::aif(0x8000, 5, &[1, 2, 3, 4, 5], big);
        let a = Aif::parse(&img).expect("valid");
        assert_eq!(a.big_endian, big);
        assert!(!a.compressed());
        assert_eq!(a.decompress, EntryWord::Nop);
        assert_eq!(
            a.entry,
            EntryWord::Bl {
                offset: 5,
                target: 0x8000 + 12 + 8 + 20
            }
        );
        assert_eq!(a.entry_address(), Some(0x8000 + 12 + 8 + 20));
        assert_eq!(a.image_base, 0x8000);
        assert_eq!(a.address_bits(), 32);
        assert_eq!(a.ro_size as usize, HEADER_LEN + 8);
        assert!(a.trailer.is_empty());
        assert_eq!(a.zero_init_size, 0x40);
    }
}

#[test]
fn aif_negative_offset_and_trailer() {
    let mut img = synth::aif(0x1000, -3, &[0; 4], false);
    img.extend_from_slice(b"TRAILER");
    let a = Aif::parse(&img).expect("valid");
    assert_eq!(a.entry_address(), Some(0x1000 + 12 + 8 - 12));
    assert_eq!(a.trailer, b"TRAILER");
}

#[test]
fn aif_compressed_when_word_zero_is_code() {
    let mut img = synth::aif(0x8000, 0, &[], false);
    img[0..4].copy_from_slice(&0xEB00_0010u32.to_le_bytes());
    let a = Aif::parse(&img).expect("valid");
    assert!(a.compressed());
}

#[test]
fn aif_errors() {
    assert_eq!(Aif::parse(&[0; 10]).err(), Some(Error::AifTooShort(10)));
    let good = synth::aif(0x8000, 0, &[0; 8], false);
    let mut bad = good.clone();
    bad[12..16].copy_from_slice(&0x1234_5678u32.to_le_bytes());
    assert!(matches!(
        Aif::parse(&bad).err(),
        Some(Error::AifBadWord(3, _, 0x1234_5678))
    ));
    let mut bad = good.clone();
    bad[16..20].copy_from_slice(&0u32.to_le_bytes());
    assert!(matches!(
        Aif::parse(&bad).err(),
        Some(Error::AifBadWord(4, _, _))
    ));
    let mut bad = good.clone();
    bad[48..52].copy_from_slice(&7u32.to_le_bytes());
    assert!(matches!(
        Aif::parse(&bad).err(),
        Some(Error::AifBadWord(12, _, 7))
    ));
    let mut bad = good.clone();
    bad[40..44].copy_from_slice(&0x8002u32.to_le_bytes());
    assert!(matches!(
        Aif::parse(&bad).err(),
        Some(Error::AifBadWord(10, _, _))
    ));
    let mut bad = good;
    bad[20..24].copy_from_slice(&10_000u32.to_le_bytes());
    assert_eq!(
        Aif::parse(&bad).err(),
        Some(Error::AifSizeMismatch(10_000, 136))
    );
}
