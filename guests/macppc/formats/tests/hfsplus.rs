//! The HFS+ and HFSX reader against synthetic volumes.

use std::cmp::Ordering;

use relift_macppc_formats::Error;
use relift_macppc_formats::hfsplus::btree::{BTree, NodeKind};
use relift_macppc_formats::hfsplus::catalog::{CatalogKey, ROOT_FOLDER_ID};
use relift_macppc_formats::hfsplus::fork::ForkType;
use relift_macppc_formats::hfsplus::unicode::{
    BINARY_COMPARE, CASE_FOLDING, FOLD, NameOrder, compare_binary, compare_folded, fold,
};
use relift_macppc_formats::hfsplus::{
    self, ATTR_JOURNALED, Flavor, HEADER_OFFSET, Item, METADATA_FOLDER, Volume, Wrapper,
};
use relift_macppc_formats::synth::hfsplus::{self as synth, Image, pattern};

fn u(s: &str) -> Vec<u16> {
    s.encode_utf16().collect()
}

fn sample() -> Image {
    let mut img = Image::new("Test Volume");
    img.root = vec![
        synth::Item::file("ReadMe", b"hello, hfs+\n"),
        synth::Item::folder(
            "Docs",
            vec![
                synth::Item::file("a.txt", b"alpha"),
                synth::Item::forks("Both", pattern(700, 3), pattern(300, 9), 0),
                synth::Item::folder("Deep", vec![synth::Item::file("leaf", b"deep")]),
            ],
        ),
        synth::Item::file("slash/name", b"s"),
    ];
    img
}

#[test]
fn fold_table_matches_tn1150_facts() {
    assert_eq!(fold(0), 0xFFFF);
    assert_eq!(fold(u16::from(b'A')), u16::from(b'a'));
    assert_eq!(fold(u16::from(b'Z')), u16::from(b'z'));
    assert_eq!(fold(u16::from(b'a')), u16::from(b'a'));
    assert_eq!(fold(0x00C6), 0x00E6);
    assert_eq!(fold(0x0391), 0x03B1);
    assert_eq!(fold(0x0410), 0x0430);
    assert_eq!(fold(0x200C), 0);
    assert_eq!(fold(0xFEFF), 0);
    assert_eq!(fold(0xFF21), 0xFF41);
    assert_eq!(fold(0x00C0), 0x00C0);
    let total: usize = FOLD.iter().map(|r| usize::from(r.2)).sum();
    assert_eq!(total, 329);
    assert!(FOLD.windows(2).all(|w| w[0].0 + w[0].2 <= w[1].0));
}

#[test]
fn folded_compare_ignores_case_and_ignorables() {
    assert_eq!(compare_folded(&u("ReadMe"), &u("README")), Ordering::Equal);
    assert_eq!(compare_folded(&u("a\u{200D}b"), &u("ab")), Ordering::Equal);
    assert_eq!(compare_folded(&u("Bob"), &u("apple")), Ordering::Greater);
    assert_eq!(compare_folded(&u("ab"), &u("abc")), Ordering::Less);
    assert_eq!(
        compare_folded(&u(METADATA_FOLDER), &u("zzz")),
        Ordering::Greater
    );
    assert_eq!(compare_binary(&u("Bob"), &u("apple")), Ordering::Less);
    assert_eq!(compare_binary(&u(METADATA_FOLDER), &u("A")), Ordering::Less);
    assert_eq!(
        compare_binary(&u("a\u{200D}b"), &u("ab")),
        Ordering::Greater
    );
}

#[test]
fn volume_header_and_name() {
    let b = sample().bytes();
    assert!(hfsplus::detect(&b));
    let v = Volume::open(&b).expect("a volume");
    assert_eq!(v.header.flavor, Flavor::HfsPlus);
    assert_eq!(v.header.version, 4);
    assert_eq!(v.header.block_size, 512);
    assert_eq!(v.header.total_blocks as usize * 512, b.len());
    assert_eq!(v.header.file_count, 5);
    assert_eq!(v.header.folder_count, 2);
    assert_eq!(v.header.attribute_names(), vec!["unmounted"]);
    assert_eq!(v.order, NameOrder::CaseFolding);
    assert!(v.wrapper.is_none());
    assert_eq!(v.volume_name().expect("a name"), "Test Volume");
    assert!(v.journal().expect("no journal").is_none());
    assert!(v.attributes().expect("none").is_empty());
    let alt = b.len() - 1024;
    assert_eq!(&b[alt..alt + 512], &b[HEADER_OFFSET..HEADER_OFFSET + 512]);
}

#[test]
fn list_walk_and_resolve() {
    let b = sample().bytes();
    let v = Volume::open(&b).expect("a volume");
    let root: Vec<String> = v
        .list(ROOT_FOLDER_ID)
        .expect("root")
        .into_iter()
        .map(|e| e.name)
        .collect();
    assert_eq!(root, ["Docs", "ReadMe", "slash/name"]);
    let docs = v.resolve("/Docs").expect("Docs");
    assert!(matches!(docs.item, Item::Folder(ref f) if f.valence == 3));
    let names: Vec<String> = v
        .list(docs.id())
        .expect("docs")
        .into_iter()
        .map(|e| e.name)
        .collect();
    assert_eq!(names, ["a.txt", "Both", "Deep"]);
    let leaf = v.resolve("Docs/Deep/leaf").expect("leaf");
    assert_eq!(v.read(&leaf, ForkType::Data).expect("data"), b"deep");
    let readme = v.resolve("/README").expect("case-insensitive lookup");
    assert_eq!(readme.name, "ReadMe");
    let s = v.resolve("/slash:name").expect("colon for slash");
    assert_eq!(v.read(&s, ForkType::Data).expect("data"), b"s");
    let paths: Vec<String> = v
        .walk()
        .expect("walk")
        .into_iter()
        .map(|w| w.path)
        .collect();
    assert_eq!(
        paths,
        [
            "/Docs",
            "/Docs/Both",
            "/Docs/Deep",
            "/Docs/Deep/leaf",
            "/Docs/a.txt",
            "/ReadMe",
            "/slash:name"
        ]
    );
    assert!(matches!(v.resolve("/nope"), Err(Error::NotFound(_))));
    assert!(matches!(v.resolve("/ReadMe/x"), Err(Error::NotFound(_))));
    assert!(matches!(
        v.read(&docs, ForkType::Data),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn data_and_resource_forks() {
    let b = sample().bytes();
    let v = Volume::open(&b).expect("a volume");
    let both = v.resolve("/Docs/Both").expect("Both");
    assert_eq!(
        v.read(&both, ForkType::Data).expect("data"),
        pattern(700, 3)
    );
    assert_eq!(
        v.read(&both, ForkType::Resource).expect("rsrc"),
        pattern(300, 9)
    );
    let f = both.content().expect("a file");
    assert_eq!(f.file_type, *b"TEXT");
    assert_eq!(f.data_fork.total_blocks, 2);
    let a = v.resolve("/Docs/a.txt").expect("a.txt");
    assert!(v.read(&a, ForkType::Resource).expect("empty").is_empty());
}

#[test]
fn extents_overflow_for_long_forks() {
    let mut img = Image::new("Frag");
    img.root = vec![synth::Item::forks(
        "frag",
        pattern(512 * 20 + 77, 1),
        pattern(512 * 11, 5),
        1,
    )];
    img.root
        .extend((0..80).map(|i| synth::Item::file(&format!("pad {i:02}"), b"p")));
    img.catalog_chunk = 1;
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    assert_eq!(v.header.catalog_file.extents.len(), 8);
    assert!(v.header.catalog_file.total_blocks > 8);
    let leaves = v.extents_tree().leaf_records().expect("overflow records");
    assert!(leaves.len() >= 3);
    let e = v.resolve("/frag").expect("frag");
    let f = e.content().expect("a file").clone();
    assert_eq!(f.data_fork.extents.len(), 8);
    let all = v
        .fork_extents(f.file_id, ForkType::Data, &f.data_fork)
        .expect("all extents");
    assert_eq!(all.len(), 21);
    assert_eq!(
        v.read(&e, ForkType::Data).expect("data"),
        pattern(512 * 20 + 77, 1)
    );
    assert_eq!(
        v.read(&e, ForkType::Resource).expect("rsrc"),
        pattern(512 * 11, 5)
    );
}

#[test]
fn missing_overflow_record_is_malformed() {
    let mut img = Image::new("Frag");
    img.root = vec![synth::Item::forks(
        "frag",
        pattern(512 * 12, 1),
        Vec::new(),
        1,
    )];
    let mut b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    let ext = v.header.extents_file.extents[0];
    let node1 = (ext.start_block as usize) * 512 + 512;
    b[node1 + 18] ^= 0xFF;
    let v = Volume::open(&b).expect("still opens");
    let e = v.resolve("/frag").expect("frag");
    assert!(matches!(
        v.read(&e, ForkType::Data),
        Err(Error::Malformed(_))
    ));
}

#[test]
fn btree_nodes_and_index_levels() {
    let mut img = Image::new("Many");
    img.root = (0..60)
        .map(|i| synth::Item::file(&format!("file {i:02}"), format!("#{i}").as_bytes()))
        .collect();
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    let t: &BTree = v.catalog_tree();
    assert!(t.header.tree_depth >= 2);
    assert_eq!(t.header.leaf_records, 122);
    assert_eq!(t.header.node_size, 512);
    let root = t.node(t.header.root_node).expect("root");
    assert_eq!(root.descriptor.kind, NodeKind::Index);
    let head = t.node(0).expect("header node");
    assert_eq!(head.descriptor.kind, NodeKind::Header);
    assert_eq!(head.records.len(), 3);
    let keys: Vec<CatalogKey> = t
        .leaf_records()
        .expect("leaves")
        .into_iter()
        .map(|r| CatalogKey::parse(t.key(r).expect("key")).expect("catalog key"))
        .collect();
    assert_eq!(keys.len(), 122);
    assert!(
        keys.windows(2)
            .all(|w| w[0].compare(&w[1], NameOrder::CaseFolding) == Ordering::Less)
    );
    for i in [0, 17, 33, 59] {
        let e = v.resolve(&format!("/FILE {i:02}")).expect("each file");
        assert_eq!(
            v.read(&e, ForkType::Data).expect("data"),
            format!("#{i}").as_bytes()
        );
    }
    assert_eq!(v.list(ROOT_FOLDER_ID).expect("root").len(), 60);
}

#[test]
fn bad_record_offsets_are_malformed() {
    let b = sample().bytes();
    let v = Volume::open(&b).expect("a volume");
    let cat = v.header.catalog_file.extents[0];
    let mut bad = b.clone();
    let leaf = cat.start_block as usize * 512 + 512;
    bad[leaf + 510] = 0xFF;
    bad[leaf + 511] = 0xFF;
    let v = Volume::open(&bad).expect("opens");
    assert!(matches!(v.list(ROOT_FOLDER_ID), Err(Error::Malformed(_))));
}

#[test]
fn hard_links_resolve_to_inodes() {
    let mut img = Image::new("Links");
    img.root = vec![
        synth::Item::link("one", 123),
        synth::Item::folder("sub", vec![synth::Item::link("two", 123)]),
        synth::Item::link("dangling", 999),
    ];
    img.inodes = vec![(123, b"shared bytes".to_vec())];
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    let meta = v.metadata_folder_id().expect("ok").expect("a metadata dir");
    let root: Vec<String> = v
        .list(ROOT_FOLDER_ID)
        .expect("root")
        .into_iter()
        .map(|e| e.name)
        .collect();
    assert_eq!(root, ["dangling", "one", "sub"]);
    let one = v.resolve("/one").expect("one");
    let two = v.resolve("/sub/two").expect("two");
    let Item::File { file, target } = &one.item else {
        panic!("a file")
    };
    assert_eq!(file.link_reference(), Some(123));
    let node = target.as_ref().expect("the inode");
    assert_eq!(node.bsd.special, 2);
    assert_eq!(v.read(&one, ForkType::Data).expect("data"), b"shared bytes");
    assert_eq!(v.read(&two, ForkType::Data).expect("data"), b"shared bytes");
    assert_eq!(one.content(), two.content());
    let inode = v.lookup(meta, &u("iNode123")).expect("ok").expect("listed");
    assert_eq!(inode.content().expect("a file").file_id, node.file_id);
    let d = v.resolve("/dangling").expect("dangling");
    assert!(matches!(
        v.read(&d, ForkType::Data),
        Err(Error::NotFound(_))
    ));
}

#[test]
fn hfsx_binary_and_folding() {
    let mut img = Image::new("X");
    img.flavor = Flavor::Hfsx;
    img.key_compare = BINARY_COMPARE;
    img.root = vec![
        synth::Item::file("apple", b"lower"),
        synth::Item::file("Bob", b"upper"),
        synth::Item::file("bob", b"other"),
    ];
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    assert_eq!(v.header.flavor, Flavor::Hfsx);
    assert_eq!(v.header.version, 5);
    assert_eq!(v.order, NameOrder::Binary);
    let names: Vec<String> = v
        .list(ROOT_FOLDER_ID)
        .expect("root")
        .into_iter()
        .map(|e| e.name)
        .collect();
    assert_eq!(names, ["Bob", "apple", "bob"]);
    let e = v.resolve("/bob").expect("bob");
    assert_eq!(v.read(&e, ForkType::Data).expect("data"), b"other");
    assert!(matches!(v.resolve("/BOB"), Err(Error::NotFound(_))));

    img.key_compare = CASE_FOLDING;
    img.root.pop();
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    assert_eq!(v.order, NameOrder::CaseFolding);
    let e = v.resolve("/BOB").expect("folded");
    assert_eq!(v.read(&e, ForkType::Data).expect("data"), b"upper");

    let mut bad = b.clone();
    let cat = v.header.catalog_file.extents[0].start_block as usize * 512;
    bad[cat + 14 + 37] = 0x11;
    assert!(matches!(Volume::open(&bad), Err(Error::Malformed(_))));
}

#[test]
fn hfs_wrapper_embeds_the_volume() {
    let inner = sample().bytes();
    let b = synth::wrap(&inner, 16, 4);
    assert!(hfsplus::detect(&b));
    let w = Wrapper::parse(&b).expect("ok").expect("a wrapper");
    assert_eq!(w.offset, 16 * 512 + 4 * 512);
    assert!(w.len >= inner.len());
    let v = Volume::open(&b).expect("the embedded volume");
    assert_eq!(v.wrapper, Some(w));
    assert_eq!(v.volume_name().expect("name"), "Test Volume");
    let e = v.resolve("/ReadMe").expect("ReadMe");
    assert_eq!(v.read(&e, ForkType::Data).expect("data"), b"hello, hfs+\n");

    let mut plain = b.clone();
    plain[HEADER_OFFSET + 0x7C] = 0;
    plain[HEADER_OFFSET + 0x7D] = 0;
    assert!(!hfsplus::detect(&plain));
    assert!(matches!(Volume::open(&plain), Err(Error::Unsupported(_))));
}

#[test]
fn journal_is_detected_not_replayed() {
    let mut img = sample();
    img.journal = true;
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    assert!(v.header.attributes & ATTR_JOURNALED != 0);
    let j = v.journal().expect("ok").expect("a journal");
    assert_ne!(j.info_block, 0);
    assert_eq!(j.flags & 1, 1);
    let h = j.header.expect("a journal header");
    assert!(h.big_endian);
    assert!(h.is_empty());
    assert_eq!(h.size, j.size);
    assert_eq!(h.jhdr_size, 512);
}

#[test]
fn attributes_are_listed() {
    let mut img = sample();
    img.attributes = vec![
        (16, "com.example.note".into(), b"hi".to_vec()),
        (2, "com.example.root".into(), vec![1, 2, 3]),
    ];
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    let a = v.attributes().expect("attributes");
    assert_eq!(a.len(), 2);
    assert_eq!(a[0].file_id, 2);
    assert_eq!(a[0].name, "com.example.root");
    assert_eq!(a[0].kind.name(), "inline");
    assert_eq!(a[1].name, "com.example.note");
}

#[test]
fn bigger_blocks_and_nodes() {
    let mut img = sample();
    img.block_size = 4096;
    img.node_size = 4096;
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    assert_eq!(v.header.block_size, 4096);
    assert_eq!(v.catalog_tree().header.node_size, 4096);
    let both = v.resolve("/Docs/Both").expect("Both");
    assert_eq!(
        v.read(&both, ForkType::Data).expect("data"),
        pattern(700, 3)
    );
}

#[test]
fn rejects_what_is_not_hfs_plus() {
    assert_eq!(Volume::open(&[]).err(), Some(Error::Empty));
    assert!(matches!(
        Volume::open(&[0u8; 100]),
        Err(Error::Truncated(_))
    ));
    let mut b = sample().bytes();
    b[HEADER_OFFSET + 3] = 9;
    assert!(matches!(Volume::open(&b), Err(Error::Unsupported(_))));
    let mut b = sample().bytes();
    b[HEADER_OFFSET + 40..HEADER_OFFSET + 44].copy_from_slice(&1000u32.to_be_bytes());
    assert!(matches!(Volume::open(&b), Err(Error::Malformed(_))));
    let mut b = sample().bytes();
    b[HEADER_OFFSET] = b'X';
    assert!(!hfsplus::detect(&b));
    assert!(matches!(Volume::open(&b), Err(Error::Unsupported(_))));
}

#[test]
fn unicode_names_round_trip() {
    let mut img = Image::new("Ünïcödé");
    img.root = vec![
        synth::Item::file("caf\u{0065}\u{0301}", b"accent"),
        synth::Item::file("\u{03A9}mega", b"greek"),
    ];
    let b = img.bytes();
    let v = Volume::open(&b).expect("a volume");
    assert_eq!(v.volume_name().expect("name"), "Ünïcödé");
    let e = v.resolve("/\u{03C9}MEGA").expect("folded Greek");
    assert_eq!(e.name, "\u{03A9}mega");
    let c = v.resolve("/CAFE\u{0301}").expect("decomposed");
    assert_eq!(v.read(&c, ForkType::Data).expect("data"), b"accent");
}
