use relift_cdi_formats::module::{HEADER_LEN, SYNC, header_parity};
use relift_cdi_formats::synth::{self, ModuleSpec, Node, Spec};
use relift_cdi_formats::{Error, Image, Module, ModuleType, Modules, SectorLayout, Volume, crc24};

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
            "cdi",
            vec![file("boot", &big), dir("deep", vec![file("gamma", b"g")])],
        ),
        file("zeta", b""),
    ]
}

fn spec(layout: SectorLayout) -> Spec {
    Spec {
        root: tree(),
        layout,
        ..Spec::default()
    }
}

#[test]
fn crc24_matches_the_published_check_value() {
    assert_eq!(crc24(b"123456789"), 0x20_0FA5);
    assert_eq!(crc24(b""), 0);
}

#[test]
fn crc24_agrees_with_the_bitwise_definition_from_the_manual() {
    fn manual(data: &[u8]) -> u32 {
        let mut crc: u32 = 0xFF_FFFF;
        for &b in data {
            crc ^= u32::from(b) << 16;
            for _ in 0..8 {
                crc <<= 1;
                if crc & 0x100_0000 != 0 {
                    crc ^= 0x80_0063;
                }
            }
        }
        (crc & 0xFF_FFFF) ^ 0xFF_FFFF
    }
    let data: Vec<u8> = (0..300u32).map(|i| (i * 7 + 3) as u8).collect();
    for n in [0, 1, 2, 3, 17, 300] {
        assert_eq!(crc24(&data[..n]), manual(&data[..n]));
    }
}

#[test]
fn module_with_crc_appended_has_the_fixed_residue() {
    let m = synth::module(&ModuleSpec::default());
    let body = &m[..m.len() - 3];
    let stored = u32::from_be_bytes([0, m[m.len() - 3], m[m.len() - 2], m[m.len() - 1]]);
    assert_eq!(stored, crc24(body));
}

#[test]
fn all_three_layouts_read_the_same_tree() {
    let mut seen = Vec::new();
    for layout in [
        SectorLayout::Cooked2048,
        SectorLayout::Stripped2336,
        SectorLayout::Raw2352,
    ] {
        let img = synth::image(&spec(layout));
        let v = Volume::parse(&img).expect("a valid disc");
        assert_eq!(v.layout(), layout);
        let paths: Vec<String> = v
            .walk()
            .expect("walks")
            .into_iter()
            .map(|(p, _)| p)
            .collect();
        seen.push(paths);
    }
    assert_eq!(seen[0], seen[1]);
    assert_eq!(seen[1], seen[2]);
    assert_eq!(
        seen[0],
        [
            "alpha",
            "cdi",
            "cdi/boot",
            "cdi/deep",
            "cdi/deep/gamma",
            "zeta"
        ]
    );
}

#[test]
fn label_fields_are_decoded() {
    let img = synth::image(&spec(SectorLayout::Raw2352));
    let v = Volume::parse(&img).expect("a valid disc");
    let l = v.label();
    assert_eq!(l.record_type, 1);
    assert_eq!(l.version, 1);
    assert_eq!(l.system_id, "CD-RTOS");
    assert_eq!(l.volume_id, "SYNTH");
    assert_eq!(l.block_size, 2048);
    assert_eq!(l.album_volumes, 1);
    assert_eq!(l.album_sequence, 1);
    assert_eq!(l.application_id, "/cdi/boot");
    assert_eq!(l.album_id, "ALBUM");
    assert_eq!(l.publisher_id, "PUBLISHER");
    assert_eq!(l.preparer_id, "PREPARER");
    assert_eq!(&l.created, b"1994010100000000");
    assert_eq!(l.fs_version, 1);
    assert_eq!(l.application_use.len(), 512);
    assert_eq!(l.volume_blocks as usize, img.len() / 2352);
    assert_eq!(v.label_records(), 2);
}

#[test]
fn path_table_lists_directories_breadth_first() {
    let img = synth::image(&spec(SectorLayout::Cooked2048));
    let v = Volume::parse(&img).expect("a valid disc");
    let names: Vec<(&str, u16, u16)> = v
        .path_table()
        .iter()
        .map(|e| (e.name.as_str(), e.number, e.parent))
        .collect();
    assert_eq!(names, [("", 1, 1), ("cdi", 2, 1), ("deep", 3, 2)]);
}

#[test]
fn files_read_back_by_path_and_case_is_ignored() {
    let img = synth::image(&spec(SectorLayout::Raw2352));
    let v = Volume::parse(&img).expect("a valid disc");
    assert_eq!(v.read_file("alpha").expect("alpha"), b"hello");
    assert_eq!(v.read_file("CDI/Deep/GAMMA").expect("gamma"), b"g");
    let big = v.read_file("/cdi/boot").expect("boot");
    assert_eq!(big.len(), 5000);
    assert_eq!(big[250], 250);
    assert_eq!(v.read_file("zeta").expect("zeta"), b"");
}

#[test]
fn entry_fields_are_decoded() {
    let img = synth::image(&spec(SectorLayout::Cooked2048));
    let v = Volume::parse(&img).expect("a valid disc");
    let e = v.find("cdi/boot").expect("boot");
    assert_eq!(e.size, 5000);
    assert_eq!(e.owner, 0x0001_0002);
    assert_eq!(e.attributes, 0x55);
    assert!(!e.is_dir() && !e.is_hidden() && !e.is_cdda());
    assert_eq!(e.date, [93, 12, 25, 10, 30, 0]);
    assert_eq!(e.file_number, 2);
    assert_eq!(e.interleave, [0, 0]);
    assert!(v.find("cdi").expect("cdi").is_dir());
}

#[test]
fn errors_name_the_problem() {
    let img = synth::image(&spec(SectorLayout::Cooked2048));
    let v = Volume::parse(&img).expect("a valid disc");
    assert_eq!(v.find("nope"), Err(Error::NotFound("nope".to_owned())));
    assert_eq!(v.read_file("cdi"), Err(Error::NotAFile("cdi".to_owned())));
    assert!(matches!(v.find("alpha/x"), Err(Error::NotADirectory(_))));
}

#[test]
fn interleaved_and_form2_files_are_recorded() {
    let s = Spec {
        root: vec![
            Node::Interleaved("inter".to_owned(), vec![5u8; 4096], 3),
            Node::Form2("audio".to_owned(), vec![7u8; 2000]),
        ],
        layout: SectorLayout::Raw2352,
        ..Spec::default()
    };
    let img = synth::image(&s);
    let v = Volume::parse(&img).expect("a valid disc");
    let e = v.find("inter").expect("inter");
    assert_eq!(e.interleave, [1, 3]);
    assert!(v.read_file("inter").is_ok_and(|data| data == vec![5; 4096]));
    let a = v.find("audio").expect("audio");
    let sec = Image::new(&img)
        .expect("image")
        .sector(a.block)
        .expect("sector");
    assert!(sec.subheader.expect("subheader").is_form2());
    assert_eq!(sec.data.len(), 2324);
    assert_eq!(v.read_file("audio").expect("audio"), vec![7u8; 2000]);
    let r = Image::new(&img).expect("image").verify();
    assert_eq!(r.bad_headers + r.bad_edc, 0);
    assert!(r.form2 >= 1);
}

#[test]
fn raw_sectors_carry_bcd_addresses_and_label_subheaders() {
    let img = synth::image(&spec(SectorLayout::Raw2352));
    let im = Image::new(&img).expect("image");
    let s16 = im.sector(16).expect("sector 16");
    assert_eq!(s16.msf.expect("msf").to_lba(), 16);
    let sh = s16.subheader.expect("subheader");
    assert_eq!((sh.file, sh.channel, sh.coding), (0, 0, 0));
    assert!(sh.is_eor() && sh.is_data() && !sh.is_eof());
    assert!(
        im.sector(17)
            .expect("sector 17")
            .subheader
            .expect("subheader")
            .is_eof()
    );
    assert_eq!(im.verify().sectors, im.blocks());
}

#[test]
fn verify_finds_a_damaged_sector() {
    let mut img = synth::image(&spec(SectorLayout::Raw2352));
    img[20 * 2352 + 100] ^= 0xFF;
    img[21 * 2352 + 12] = 0x99;
    let r = Image::new(&img).expect("image").verify();
    assert_eq!(r.bad_edc, 1);
    assert_eq!(r.bad_headers, 1);
    assert_eq!(r.first_bad, Some(20));
}

#[test]
fn sector_errors_are_reported() {
    let mut img = synth::image(&spec(SectorLayout::Raw2352));
    img[17 * 2352 + 20] ^= 1;
    let im = Image::new(&img).expect("image");
    assert_eq!(
        im.sector(17),
        Err(Error::BadSector(17, "subheader copies differ"))
    );
    assert_eq!(im.sector(9999), Err(Error::SectorOutOfRange(9999)));
}

#[test]
fn layout_detection_refuses_what_it_cannot_decide() {
    assert_eq!(Image::new(&[]).err(), Some(Error::TooShort(0)));
    assert_eq!(
        Image::new(&[0u8; 1000]).err(),
        Some(Error::BadImageSize(1000))
    );
    let both = vec![0u8; 2336 * 2048];
    assert_eq!(
        Image::new(&both).err(),
        Some(Error::AmbiguousLayout(2336 * 2048))
    );
    let mut raw = synth::image(&spec(SectorLayout::Raw2352));
    raw[15] = 1;
    assert_eq!(Image::new(&raw).err(), Some(Error::UnsupportedMode(1)));
}

#[test]
fn regular_label_disambiguates_cooked_and_stripped_lengths() {
    for (layout, stride) in [
        (SectorLayout::Cooked2048, 2048),
        (SectorLayout::Stripped2336, 2336),
    ] {
        let mut img = synth::image(&spec(layout));
        img.resize(73 * 2048, 0);
        let volume = Volume::parse(&img).expect("block 16 selects a layout");
        assert_eq!(volume.layout(), layout);
        assert_eq!(volume.read_file("alpha").expect("alpha"), b"hello");
        let version_at = 16 * stride + if stride == 2048 { 6 } else { 14 };
        img[version_at - 6] = 2;
        assert_eq!(Image::new(&img).expect("coded label").layout(), layout);
        img[version_at] = 0;
        assert_eq!(
            Image::new(&img).err(),
            Some(Error::AmbiguousLayout(img.len()))
        );
    }
}

#[test]
fn a_label_is_required() {
    let mut img = synth::image(&spec(SectorLayout::Cooked2048));
    img[16 * 2048 + 1] = b'X';
    assert!(matches!(Volume::parse(&img), Err(Error::BadLabel(_))));
    let mut img = synth::image(&spec(SectorLayout::Cooked2048));
    img[16 * 2048 + 131] = 4;
    assert!(matches!(Volume::parse(&img), Err(Error::BadBlockSize(_))));
    let mut img = synth::image(&spec(SectorLayout::Cooked2048));
    img[17 * 2048] = 0;
    assert!(matches!(Volume::parse(&img), Err(Error::BadLabel(_))));
}

#[test]
fn label_scan_reaches_a_terminator_after_sixteen_records() {
    let mut img = synth::image(&Spec::default());
    let volume_blocks = (img.len() / 2048 + 17) as u32;
    let label = synth::label_record(&Spec::default(), volume_blocks, 10, 35);
    img.splice(16 * 2048..17 * 2048, label.repeat(18));
    img[35 * 2048 + 2..35 * 2048 + 6].copy_from_slice(&36u32.to_be_bytes());
    for at in [36 * 2048, 36 * 2048 + 44] {
        img[at + 6..at + 10].copy_from_slice(&36u32.to_be_bytes());
    }
    let volume = Volume::parse(&img).expect("terminator after the extra labels");
    assert_eq!(volume.label_records(), 19);
    assert!(volume.walk().expect("root directory").is_empty());
}

#[test]
fn unterminated_label_scan_reports_image_end() {
    let mut img = synth::image(&Spec::default());
    img.truncate(17 * 2048);
    assert_eq!(
        Volume::parse(&img).unwrap_err(),
        Error::BadLabel("no terminator record")
    );
}

fn deep_tree() -> Spec {
    let mut root = vec![file("leaf", b"deep data")];
    for _ in 0..70 {
        root = vec![dir("d", root)];
    }
    Spec {
        root,
        ..Spec::default()
    }
}

#[test]
fn walk_reaches_files_beyond_depth_sixty_four() {
    let img = synth::image(&deep_tree());
    let volume = Volume::parse(&img).expect("volume");
    let walk = volume.walk().expect("deep tree");
    assert_eq!(walk.len(), 71);
    assert_eq!(
        walk.last().expect("leaf").0,
        format!("{}leaf", "d/".repeat(70))
    );
}

#[test]
fn a_loop_in_the_tree_is_an_error() {
    let mut img = synth::image(&deep_tree());
    let table = Volume::parse(&img).expect("volume").path_table().to_vec();
    let root_record = first_child(&img, table[0].block);
    let deep_record = first_child(&img, table[70].block);
    let len = usize::from(img[root_record]);
    img.copy_within(root_record..root_record + len, deep_record);
    img[deep_record + len] = 0;
    let volume = Volume::parse(&img).expect("still opens");
    assert_eq!(
        volume.walk().unwrap_err(),
        Error::BadDirectory("directory loop")
    );
}

fn first_child(img: &[u8], block: u32) -> usize {
    let self_at = block as usize * 2048;
    let parent_at = self_at + usize::from(img[self_at]);
    parent_at + usize::from(img[parent_at])
}

#[test]
fn interleaved_file_reads_units_and_skips_gaps() {
    let mut img = synth::image(&Spec {
        root: vec![file("data", &vec![0; 7 * 2048])],
        ..Spec::default()
    });
    let volume = Volume::parse(&img).expect("volume");
    let data = volume.find("data").expect("data").block as usize * 2048;
    let rec = first_child(&img, volume.path_table()[0].block);
    let size = 4 * 2048 + 17u32;
    img[rec + 14..rec + 18].copy_from_slice(&size.to_be_bytes());
    img[rec + 26..rec + 28].copy_from_slice(&[2, 1]);
    for (index, sector) in img[data..].as_chunks_mut::<2048>().0.iter_mut().enumerate() {
        sector.fill(index as u8);
    }
    let expected: Vec<u8> = [0, 1, 3, 4, 6]
        .into_iter()
        .flat_map(|n| [n; 2048])
        .take(size as usize)
        .collect();
    let volume = Volume::parse(&img).expect("interleaved volume");
    let actual = volume.read_file("data").expect("read interleaved file");
    assert_eq!(actual.len(), expected.len());
    assert!(
        actual == expected,
        "file bytes include gaps or omit file sectors"
    );
    let truncated = &img[..img.len() - 2048];
    let volume = Volume::parse(truncated).expect("truncated file, intact directory");
    assert_eq!(
        volume.read_file("data"),
        Err(Error::SectorOutOfRange((data / 2048 + 6) as u32))
    );
}

#[test]
fn interleaved_framed_sectors_must_match_the_record_file_number() {
    for (layout, stride, sh) in [
        (SectorLayout::Raw2352, 2352, 16),
        (SectorLayout::Stripped2336, 2336, 0),
    ] {
        let mut img = synth::image(&Spec {
            root: vec![Node::Interleaved("data".to_owned(), vec![5; 4096], 3)],
            layout,
            ..Spec::default()
        });
        let volume = Volume::parse(&img).expect("volume");
        assert!(
            volume
                .read_file("data")
                .is_ok_and(|data| data == vec![5; 4096])
        );
        let sector = volume.find("data").expect("data").block + 4;
        let at = sector as usize * stride + sh;
        img[at] = 2;
        img[at + 4] = 2;
        let volume = Volume::parse(&img).expect("volume");
        assert_eq!(
            volume.read_file("data").err(),
            Some(Error::BadSector(
                sector,
                "interleaved file number does not match"
            ))
        );
    }
}

#[test]
fn malformed_interleave_reports_an_error() {
    let mut img = synth::image(&spec(SectorLayout::Cooked2048));
    let volume = Volume::parse(&img).expect("volume");
    let rec = first_child(&img, volume.path_table()[0].block);
    img[rec + 27] = 3;
    let volume = Volume::parse(&img).expect("volume");
    assert_eq!(
        volume.read_file("alpha").unwrap_err().to_string(),
        "alpha: invalid file interleave"
    );
}

#[test]
fn extract_rejects_files_not_stored_as_local_mode_two_data() {
    let img = synth::image(&spec(SectorLayout::Cooked2048));
    let volume = Volume::parse(&img).expect("volume");
    let rec = first_child(&img, volume.path_table()[0].block);
    let mut other_disc = img.clone();
    other_disc[rec + 31] = 2;
    let mut audio_track = img;
    audio_track[rec + 42] |= 0x40;
    for (img, message) in [
        (other_disc, "alpha: file is on another disc"),
        (audio_track, "alpha: CD-DA audio extraction is unsupported"),
    ] {
        let volume = Volume::parse(&img).expect("volume");
        assert_eq!(volume.read_file("alpha").unwrap_err().to_string(), message);
    }
}

#[test]
fn path_table_requires_padding_after_odd_length_names() {
    let mut img = synth::image(&Spec::default());
    img[16 * 2048 + 136..16 * 2048 + 140].copy_from_slice(&9u32.to_be_bytes());
    assert_eq!(
        Volume::parse(&img).err(),
        Some(Error::BadPathTable("entry beyond the table"))
    );
}

#[test]
fn modules_parse_with_their_fields() {
    let m = synth::module(&ModuleSpec::default());
    let p = Module::parse(&m, 0).expect("a module");
    assert_eq!(p.name, "prog");
    assert_eq!(p.kind, ModuleType::Program);
    assert_eq!((p.rev, p.edition, p.attr), (1, 3, 0x80));
    assert_eq!(p.owner, 0x0001_0002);
    assert_eq!(p.access, 0x0555);
    assert_eq!((p.mem, p.stack), (Some(1024), Some(256)));
    assert_eq!(p.exec, Some(72 + 4));
    assert!(p.parity_ok && p.crc_ok && p.is_valid());
    assert_eq!(p.size as usize, m.len());
}

#[test]
fn parity_and_crc_failures_are_reported_separately() {
    let mut m = synth::module(&ModuleSpec::default());
    m[21] ^= 1;
    let p = Module::parse(&m, 0).expect("a module");
    assert!(!p.parity_ok && !p.crc_ok);
    let mut m = synth::module(&ModuleSpec::default());
    let n = m.len();
    m[n - 5] ^= 0xFF;
    let p = Module::parse(&m, 0).expect("a module");
    assert!(p.parity_ok && !p.crc_ok);
    let mut m = synth::module(&ModuleSpec::default());
    m[46] ^= 0xFF;
    let n = m.len();
    let c = crc24(&m[..n - 3]);
    m[n - 3..].copy_from_slice(&c.to_be_bytes()[1..]);
    let p = Module::parse(&m, 0).expect("a module");
    assert!(!p.parity_ok && p.crc_ok);
}

#[test]
fn parity_is_the_complement_of_the_xor_of_the_header_words() {
    let m = synth::module(&ModuleSpec::default());
    let x = m[..46]
        .chunks(2)
        .fold(0u16, |a, w| a ^ u16::from_be_bytes([w[0], w[1]]));
    assert_eq!(header_parity(&m), !x);
    assert_eq!(u16::from_be_bytes([m[46], m[47]]), !x);
    assert_eq!(u16::from_be_bytes([m[0], m[1]]), SYNC);
    assert!(m.len() > HEADER_LEN);
}

#[test]
fn types_decide_which_fields_exist() {
    for (kind, exec, mem, stack, init) in [
        (ModuleType::Data, false, false, false, false),
        (ModuleType::System, true, false, false, false),
        (ModuleType::FileManager, true, false, false, false),
        (ModuleType::Driver, true, true, false, false),
        (ModuleType::Program, true, true, true, false),
        (ModuleType::TrapLib, true, true, true, true),
    ] {
        let m = synth::module(&ModuleSpec {
            kind,
            ..ModuleSpec::default()
        });
        let p = Module::parse(&m, 0).expect("a module");
        assert_eq!(p.kind, kind);
        assert_eq!(p.exec.is_some(), exec, "{kind:?}");
        assert_eq!(p.mem.is_some(), mem, "{kind:?}");
        assert_eq!(p.stack.is_some(), stack, "{kind:?}");
        assert_eq!(p.init.is_some(), init, "{kind:?}");
        assert!(p.is_valid());
    }
    for c in [0u8, 6, 16, 200] {
        assert_eq!(ModuleType::from_code(c).code(), c);
    }
}

#[test]
fn back_to_back_modules_split_and_a_trailer_is_kept() {
    let a = synth::module(&ModuleSpec::default());
    let b = synth::module(&ModuleSpec {
        name: "second".to_owned(),
        kind: ModuleType::Data,
        body: vec![1, 2, 3, 4, 5],
        ..ModuleSpec::default()
    });
    let mut file = a.clone();
    file.extend_from_slice(&b);
    file.extend_from_slice(&[0, 0, 0, 0]);
    let ms = Modules::parse(&file).expect("modules");
    assert_eq!(ms.modules.len(), 2);
    assert_eq!(ms.modules[0].offset, 0);
    assert_eq!(ms.modules[1].offset, a.len());
    assert_eq!(ms.modules[1].name, "second");
    assert_eq!(ms.trailer, &[0, 0, 0, 0]);
    assert!(ms.modules.iter().all(Module::is_valid));
}

#[test]
fn module_errors() {
    assert_eq!(
        Modules::parse(&[1, 2, 3]).err(),
        Some(Error::NotAModule(0x0102))
    );
    assert_eq!(Modules::parse(&[0x4A]).err(), Some(Error::TooShort(1)));
    let mut m = synth::module(&ModuleSpec::default());
    m[4..8].copy_from_slice(&0x1000u32.to_be_bytes());
    assert!(matches!(Modules::parse(&m), Err(Error::BadModule(0, _))));
    let m = synth::module(&ModuleSpec::default());
    assert!(matches!(
        Modules::parse(&m[..30]),
        Err(Error::BadModule(0, _))
    ));
}

#[test]
fn a_module_file_can_live_on_a_disc() {
    let m = synth::module(&ModuleSpec::default());
    let s = Spec {
        root: vec![dir("cdi", vec![file("boot", &m)])],
        layout: SectorLayout::Raw2352,
        ..Spec::default()
    };
    let img = synth::image(&s);
    let v = Volume::parse(&img).expect("a valid disc");
    let bytes = v.read_file("cdi/boot").expect("boot");
    let ms = Modules::parse(&bytes).expect("modules");
    assert_eq!(ms.modules.len(), 1);
    assert!(ms.modules[0].is_valid());
}
