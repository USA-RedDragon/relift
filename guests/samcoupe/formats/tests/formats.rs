//! The SAM Coupé disk reader against synthetic disks.

use relift_samcoupe_formats::dir::{self, Entry};
use relift_samcoupe_formats::image::{Image, Layout, MGT_SIZE};
use relift_samcoupe_formats::sbt::Sbt;
use relift_samcoupe_formats::synth::{self, File};
use relift_samcoupe_formats::{Dos, Error, FileType};

fn code<'a>(name: &'a str, body: &'a [u8]) -> File<'a> {
    File {
        type_byte: 19,
        name,
        body,
        start: 0x8000,
        execute: Some(0x8000),
    }
}

#[test]
fn mgt_directory_and_chain_read_back() {
    let body: Vec<u8> = (0..1500u32).map(|i| (i * 7) as u8).collect();
    let img = synth::disk(Layout::Mgt, &[code("autoDemo", &body)], true);
    let image = Image::parse(&img, None).expect("an image");
    assert_eq!(image.layout, Layout::Mgt);
    assert!(image.bootable());
    let (info, entries) = dir::read(&image).expect("a directory");
    assert_eq!(info.dos, Dos::Samdos);
    assert_eq!(info.slots(), 80);
    assert_eq!(entries.len(), 1);
    let e: &Entry = &entries[0];
    assert_eq!(e.file_type, FileType::Code);
    assert_eq!(e.name, "autoDemo");
    assert_eq!(e.start, Some(0x8000));
    assert_eq!(e.length, 1500);
    assert_eq!(e.execute, Some(0x8000));
    assert_eq!(e.first, (4, 1));
    assert_eq!(e.sectors, 3);
    let data = e.data(&image).expect("the chain");
    assert_eq!(data.len(), 9 + 1500);
    assert_eq!(data[0], 19);
    assert_eq!(&data[9..256], &body[..247]);
    assert_eq!(&data[256..260], b"BOOT");
    assert_eq!(&data[260..], &body[251..]);
}

#[test]
fn img_and_sad_order_side_by_side() {
    let body = vec![0x5a; 600];
    for layout in [Layout::Img, Layout::Sad] {
        let img = synth::disk(layout, &[code("x", &body)], false);
        let ext = (layout == Layout::Img).then_some("img");
        let image = Image::parse(&img, ext).expect("an image");
        assert_eq!(image.layout, layout);
        assert!(!image.bootable());
        let (_, entries) = dir::read(&image).expect("a directory");
        assert_eq!(entries[0].data(&image).expect("data")[9..], body[..]);
    }
}

#[test]
fn layout_guess_follows_the_chain_link() {
    let body = vec![1; 700];
    let mgt = synth::disk(Layout::Mgt, &[code("m", &body)], false);
    assert_eq!(Image::parse(&mgt, None).expect("mgt").layout, Layout::Mgt);
    let img = synth::disk(Layout::Img, &[code("i", &body)], false);
    assert_eq!(Image::parse(&img, None).expect("img").layout, Layout::Img);
}

#[test]
fn several_files_and_a_basic_autorun() {
    let a = vec![2; 100];
    let b = vec![3; 2000];
    let img = synth::disk(
        Layout::Mgt,
        &[
            code("one", &a),
            File {
                type_byte: 16,
                name: "prog",
                body: &b,
                start: 0x5cb6,
                execute: None,
            },
        ],
        false,
    );
    let image = Image::parse(&img, Some("mgt")).expect("an image");
    let (_, entries) = dir::read(&image).expect("a directory");
    assert_eq!(entries.len(), 2);
    assert_eq!(entries[1].file_type, FileType::Basic);
    assert_eq!(entries[1].autorun_line, None);
    assert_eq!(entries[1].first, (4, 2));
    assert_eq!(entries[1].data(&image).expect("data")[9..], b[..]);
}

#[test]
fn sector_bounds_are_checked() {
    let img = vec![0u8; MGT_SIZE];
    let image = Image::parse(&img, Some("mgt")).expect("an image");
    assert_eq!(
        image.sector(80, 1),
        Err(Error::NoSector {
            track: 80,
            sector: 1
        })
    );
    assert!(image.sector(0x80 | 79, 10).is_ok());
    assert!(image.sector(0, 0).is_err());
}

#[test]
fn bad_sizes_and_headers_fail() {
    assert_eq!(Image::parse(&[], None), Err(Error::Empty));
    assert!(matches!(
        Image::parse(&[0; 1000], None),
        Err(Error::Unsupported(_))
    ));
    let mut sad = synth::disk(Layout::Sad, &[], false);
    sad.truncate(1000);
    assert_eq!(
        Image::parse(&sad, None),
        Err(Error::Truncated("SAD sector data"))
    );
    assert_eq!(
        Image::parse(&sad[..20], None),
        Err(Error::Truncated("SAD header"))
    );
}

#[test]
fn a_looping_chain_is_refused() {
    let mut img = synth::disk(Layout::Mgt, &[code("loop", &[9; 1200])], false);
    let at = (4 * 2) * 10 * 512 + 510;
    img[at] = 4;
    img[at + 1] = 1;
    let image = Image::parse(&img, None).expect("an image");
    let (_, entries) = dir::read(&image).expect("a directory");
    assert!(matches!(
        entries[0].data(&image),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn masterdos_and_bdos_labels() {
    let mut img = synth::disk(Layout::Mgt, &[code("f", &[0; 10])], false);
    img[210..220].copy_from_slice(b"MYDISK    ");
    img[255] = 2;
    let image = Image::parse(&img, None).expect("an image");
    let (info, _) = dir::read(&image).expect("a directory");
    assert_eq!(info.dos, Dos::MasterDos);
    assert_eq!(info.dir_tracks, 6);
    assert_eq!(info.label.as_deref(), Some("MYDISK"));
    img[232..236].copy_from_slice(b"BDOS");
    let image = Image::parse(&img, None).expect("an image");
    assert_eq!(dir::read(&image).expect("a directory").0.dos, Dos::Bdos);
}

#[test]
fn file_types_name_every_number() {
    assert_eq!(FileType::from_byte(0x80 | 19), FileType::Code);
    assert_eq!(FileType::from_byte(4).name(), "zx-code");
    assert_eq!(FileType::from_byte(30).name(), "type-30");
    assert!(FileType::Screen.has_header());
    assert!(!FileType::Special.has_header());
}

#[test]
fn sbt_signature_and_limits() {
    let s = Sbt::parse(&synth::sbt(4000, true)).expect("an sbt");
    assert!(s.signed);
    assert_eq!((s.length, s.load), (4000, 0x8000));
    assert!(!Sbt::parse(&synth::sbt(4000, false)).expect("an sbt").signed);
    assert_eq!(Sbt::parse(&[]), Err(Error::Empty));
    assert!(Sbt::parse(&vec![0; relift_samcoupe_formats::sbt::MAX_SIZE + 1]).is_err());
}
