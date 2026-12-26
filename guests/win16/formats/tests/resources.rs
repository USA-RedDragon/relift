//! Resource payloads: each decoder reads what the synthetic writer wrote.

use relift_win16_formats::accel::{self, Accel};
use relift_win16_formats::bitmap::{self, Compression, DibHeader};
use relift_win16_formats::dialog::{self, Dialog, DialogItem, ItemClass, ResName};
use relift_win16_formats::font::{self, Font, FontDirEntry, FontHeader, Glyph};
use relift_win16_formats::icon::{self, GroupEntry};
use relift_win16_formats::menu::{self, Menu, MenuFlags, MenuItem};
use relift_win16_formats::nametable::{self, NameEntry};
use relift_win16_formats::resource::{ResId, ResourceType};
use relift_win16_formats::synth::{self, Spec};
use relift_win16_formats::version::{self, FixedFileInfo, Node};
use relift_win16_formats::{Error, strings};

fn bad(kind: &'static str, what: &'static str) -> Error {
    Error::BadPayload { kind, what }
}

#[test]
fn string_blocks_number_their_strings() {
    let b = synth::string_block(&[(0, b"Open"), (3, b"Save as"), (15, b"Last")]);
    let got = strings::parse(2, &b).unwrap();
    let ids: Vec<u16> = got.iter().map(|s| s.id).collect();
    assert_eq!(ids, [16, 19, 31]);
    assert_eq!(got[1].lossy(), "Save as");
    assert_eq!(strings::parse(0, &b), Err(bad("string", "block id")));
    assert_eq!(strings::parse(1, &b[..5]), Err(bad("string", "truncated")));
}

#[test]
fn a_string_block_survives_the_module_round_trip() {
    let spec = Spec {
        resources: vec![synth::resource(
            ResId::Number(6),
            ResId::Number(3),
            &synth::string_block(&[(1, b"x")]),
        )],
        ..Spec::default()
    };
    let m = synth::module(&spec);
    let r = m
        .resources
        .find(&ResId::Number(6), &ResId::Number(3))
        .unwrap();
    assert_eq!(r.predefined(), Some(ResourceType::String));
    let got = strings::parse(3, &r.data).unwrap();
    assert_eq!(got[0].id, 33);
}

fn menu_tree() -> Menu {
    Menu {
        items: vec![
            MenuItem::Popup {
                flags: 0,
                text: b"&File".to_vec(),
                items: vec![
                    MenuItem::Item {
                        flags: 0,
                        id: 100,
                        text: b"&New".to_vec(),
                    },
                    MenuItem::Item {
                        flags: 0,
                        id: 0,
                        text: Vec::new(),
                    },
                    MenuItem::Popup {
                        flags: MenuFlags::GRAYED,
                        text: b"Recent".to_vec(),
                        items: vec![MenuItem::Item {
                            flags: MenuFlags::CHECKED | MenuFlags::OWNERDRAW,
                            id: 7,
                            text: b"one".to_vec(),
                        }],
                    },
                ],
            },
            MenuItem::Item {
                flags: MenuFlags::MENUBREAK,
                id: 200,
                text: b"Help".to_vec(),
            },
        ],
    }
}

#[test]
fn menus_nest_until_their_end_flag() {
    let m = menu_tree();
    let b = synth::menu(&m);
    assert_eq!(menu::parse(&b).unwrap(), m);
    assert_eq!(
        menu::parse(&b[..b.len() - 1]),
        Err(bad("menu", "unterminated string"))
    );
    let mut v = b.clone();
    v[0] = 1;
    assert_eq!(menu::parse(&v), Err(bad("menu", "version")));
    let mut deep = vec![0u8; 4];
    for _ in 0..40 {
        deep.extend_from_slice(&MenuFlags::POPUP.to_le_bytes());
        deep.push(b'a');
        deep.push(0);
    }
    assert_eq!(menu::parse(&deep), Err(bad("menu", "truncated")));
}

fn a_dialog(font: bool) -> Dialog {
    Dialog {
        style: 0x00c8_0000,
        x: 10,
        y: 20,
        cx: 200,
        cy: 100,
        menu: ResName::Ordinal(5),
        class: ResName::None,
        caption: b"About".to_vec(),
        font: font.then(|| (8, b"Helv".to_vec())),
        items: vec![
            DialogItem {
                x: 1,
                y: 2,
                cx: 3,
                cy: 4,
                id: 1,
                style: 0x5001_0000,
                class: ItemClass::Predefined(0x80),
                text: ResName::Text(b"OK".to_vec()),
                extra: Vec::new(),
            },
            DialogItem {
                x: 5,
                y: 6,
                cx: 7,
                cy: 8,
                id: 0xffff,
                style: 0x5000_0003,
                class: ItemClass::Predefined(0x82),
                text: ResName::Ordinal(42),
                extra: vec![1, 2, 3],
            },
            DialogItem {
                x: 9,
                y: 9,
                cx: 9,
                cy: 9,
                id: 3,
                style: 0,
                class: ItemClass::Name(b"MyClass".to_vec()),
                text: ResName::Text(Vec::new()),
                extra: Vec::new(),
            },
        ],
    }
}

#[test]
fn dialogs_read_with_and_without_a_font() {
    for font in [false, true] {
        let d = a_dialog(font);
        let b = synth::dialog(&d);
        let got = dialog::parse(&b).unwrap();
        assert_eq!(got.font, d.font);
        assert_eq!(got.items, d.items);
        assert_eq!(got.menu, ResName::Ordinal(5));
        assert_eq!(got.caption, b"About");
        assert_eq!(got.style & dialog::DS_SETFONT != 0, font);
        assert_eq!(
            dialog::parse(&b[..b.len() - 1]),
            Err(bad("dialog", "truncated"))
        );
    }
    assert_eq!(ItemClass::predefined_name(0x85), Some("COMBOBOX"));
    assert_eq!(ItemClass::predefined_name(0x90), None);
}

#[test]
fn accelerators_stop_at_the_last_entry() {
    let list = [
        Accel {
            flags: Accel::VIRTKEY | Accel::CONTROL,
            key: 0x4f,
            cmd: 100,
        },
        Accel {
            flags: 0,
            key: u16::from(b'q'),
            cmd: 101,
        },
        Accel {
            flags: Accel::VIRTKEY | Accel::SHIFT | Accel::ALT,
            key: 0x70,
            cmd: 102,
        },
    ];
    let mut b = synth::accelerators(&list);
    assert_eq!(b.len(), 15);
    assert_eq!(accel::parse(&b).unwrap(), list);
    b.extend_from_slice(&[9; 5]);
    assert_eq!(accel::parse(&b).unwrap().len(), 3);
    assert_eq!(accel::parse(&b[..13]), Err(bad("accelerator", "truncated")));
}

#[test]
fn icon_and_cursor_groups_read_their_directories() {
    let icons = [
        GroupEntry {
            width: 32,
            height: 32,
            color_count: 16,
            planes: 1,
            bit_count: 4,
            bytes: 744,
            id: 1,
        },
        GroupEntry {
            width: 16,
            height: 16,
            color_count: 0,
            planes: 1,
            bit_count: 8,
            bytes: 1384,
            id: 2,
        },
    ];
    let b = synth::group(&icons, true);
    assert_eq!(b.len(), 6 + 28);
    assert_eq!(icon::parse_group_icon(&b).unwrap(), icons);
    assert_eq!(
        icon::parse_group_cursor(&b),
        Err(bad("cursor group", "type"))
    );
    let cursors = [GroupEntry {
        width: 32,
        height: 64,
        color_count: 0,
        planes: 1,
        bit_count: 1,
        bytes: 300,
        id: 9,
    }];
    let c = synth::group(&cursors, false);
    assert_eq!(icon::parse_group_cursor(&c).unwrap(), cursors);
    assert_eq!(
        icon::parse_group_icon(&c[..10]),
        Err(bad("icon group", "type"))
    );
}

fn info_header(bits: u16, used: u32, compression: Compression) -> DibHeader {
    DibHeader {
        core: false,
        width: 16,
        height: -8,
        planes: 1,
        bit_count: bits,
        compression,
        image_size: 4,
        colors_used: used,
    }
}

#[test]
fn bitmaps_read_headers_palettes_and_pixels() {
    let h = info_header(4, 0, Compression::Rle4);
    let pal = vec![7u8; 16 * 4];
    let b = synth::dib(&h, &pal, &[1, 2, 3, 4]);
    let d = bitmap::parse_bitmap(&b).unwrap();
    assert_eq!(d.header, h);
    assert_eq!(d.palette_len, 16);
    assert_eq!(d.palette, &pal[..]);
    assert_eq!(d.pixels, [1, 2, 3, 4]);

    let h = info_header(8, 3, Compression::Rle8);
    let b = synth::dib(&h, &[0; 12], &[]);
    let d = bitmap::parse_icon(&b).unwrap();
    assert_eq!((d.palette_len, d.pixels.len()), (3, 0));

    let h = info_header(24, 0, Compression::Rgb);
    let raw = synth::dib(&h, &[], &[0; 6]);
    let d = bitmap::parse_bitmap(&raw).unwrap();
    assert_eq!(d.palette_len, 0);

    let core = DibHeader {
        core: true,
        width: 8,
        height: 8,
        planes: 1,
        bit_count: 1,
        compression: Compression::Rgb,
        image_size: 0,
        colors_used: 0,
    };
    let b = synth::dib(&core, &[0, 0, 0, 255, 255, 255], &[0xaa; 8]);
    let d = bitmap::parse_bitmap(&b).unwrap();
    assert_eq!(d.header, core);
    assert_eq!((d.palette_len, d.palette.len()), (2, 6));
}

#[test]
fn cursors_carry_a_hotspot_and_bad_bitmaps_fail() {
    let h = info_header(1, 0, Compression::Rgb);
    let dib = synth::dib(&h, &[0; 8], &[0; 8]);
    let raw = synth::cursor((3, 5), &dib);
    let c = bitmap::parse_cursor(&raw).unwrap();
    assert_eq!((c.hotspot_x, c.hotspot_y), (3, 5));
    assert_eq!(c.dib.header, h);
    assert_eq!(
        bitmap::parse_bitmap(&dib[..30]),
        Err(bad("bitmap", "truncated"))
    );
    let mut v = dib.clone();
    v[16] = 9;
    assert_eq!(bitmap::parse_bitmap(&v), Err(bad("bitmap", "compression")));
    let mut v = dib.clone();
    v[0] = 7;
    assert_eq!(bitmap::parse_bitmap(&v), Err(bad("bitmap", "header size")));
}

fn a_header(version: u16, first: u8, last: u8) -> FontHeader {
    FontHeader {
        version,
        size: 0x400,
        copyright: [b"synthetic".as_slice(), &[0; 51]].concat(),
        kind: 0,
        points: 10,
        vert_res: 96,
        horiz_res: 96,
        ascent: 12,
        internal_leading: 2,
        external_leading: 1,
        italic: true,
        underline: false,
        strike_out: true,
        weight: 700,
        charset: 0,
        pix_width: 0,
        pix_height: 16,
        pitch_and_family: 0x32,
        avg_width: 8,
        max_width: 12,
        first_char: first,
        last_char: last,
        default_char: 1,
        break_char: 0,
        width_bytes: 3,
        device_offset: 0,
        face_offset: 0,
        bits_pointer: 0,
        bits_offset: 0x300,
    }
}

fn glyphs(n: usize) -> Vec<Glyph> {
    (0..n)
        .map(|i| Glyph {
            width: 4 + i as u16,
            offset: 0x10000 * u32::from(i > 1) + 0x200 + i as u32,
        })
        .collect()
}

#[test]
fn fonts_of_both_versions_read_back() {
    for (version, device) in [(0x300u16, None), (0x200, Some(b"PRINTER".to_vec()))] {
        let mut gl = glyphs(4);
        if version == 0x200 {
            for g in &mut gl {
                g.offset &= 0xffff;
            }
        }
        let f = Font {
            header: a_header(version, b'A', b'C'),
            device: device.clone(),
            face: b"Synth Sans".to_vec(),
            glyphs: gl,
        };
        let b = synth::font(&f);
        let got = font::parse_font(&b).unwrap();
        assert_eq!(got.face, b"Synth Sans");
        assert_eq!(got.device, device);
        assert_eq!(got.glyphs, f.glyphs);
        assert_eq!(got.header.version, version);
        assert_eq!(got.header.weight, 700);
        assert!(got.header.italic && got.header.strike_out && !got.header.underline);
        assert_eq!(got.header.copyright.len(), 60);
        assert_eq!(&got.header.copyright[..9], b"synthetic");
        assert_eq!(got.header.bits_offset, 0x300);
    }
}

#[test]
fn bad_fonts_fail() {
    let f = Font {
        header: a_header(0x300, b'A', b'C'),
        device: None,
        face: b"F".to_vec(),
        glyphs: glyphs(4),
    };
    let b = synth::font(&f);
    assert_eq!(font::parse_font(&b[..100]), Err(bad("font", "truncated")));
    let mut v = b.clone();
    v[0] = 0x55;
    assert_eq!(font::parse_font(&v), Err(bad("font", "version")));
    let mut v = b.clone();
    v[95] = b'Z';
    assert_eq!(font::parse_font(&v), Err(bad("font", "character range")));
    assert_eq!(
        font::parse_font(&b[..b.len() - 1]),
        Err(bad("font", "unterminated string"))
    );
}

#[test]
fn the_font_directory_lists_copies_of_headers() {
    let entries = vec![
        FontDirEntry {
            ordinal: 1,
            header: FontHeader {
                bits_offset: 0,
                ..a_header(0x300, 32, 255)
            },
            device: Vec::new(),
            face: b"Synth Sans".to_vec(),
        },
        FontDirEntry {
            ordinal: 2,
            header: FontHeader {
                bits_offset: 0,
                ..a_header(0x200, 32, 255)
            },
            device: b"DEV".to_vec(),
            face: b"Synth Serif".to_vec(),
        },
    ];
    let b = synth::fontdir(&entries);
    assert_eq!(
        b.len(),
        2 + 2 * (2 + font::FONTDIR_HEADER_LEN) + 1 + 11 + 4 + 12
    );
    assert_eq!(font::parse_fontdir(&b).unwrap(), entries);
    assert_eq!(
        font::parse_fontdir(&b[..60]),
        Err(bad("font directory", "truncated"))
    );
}

fn string_node(key: &str, text: &str) -> Node {
    let mut v = text.as_bytes().to_vec();
    v.push(0);
    Node {
        key: key.into(),
        value: v,
        children: Vec::new(),
    }
}

fn version_tree() -> (Node, FixedFileInfo) {
    let fixed = FixedFileInfo {
        struc_version: 0x0001_0000,
        file_version: 0x0001_0002_0003_0004,
        product_version: 0x0001_0000_0000_0000,
        file_flags_mask: 0x3f,
        file_flags: 0,
        file_os: 0x0001_0001,
        file_type: 1,
        file_subtype: 0,
        file_date: 0,
    };
    let root = Node {
        key: b"VS_VERSION_INFO".to_vec(),
        value: synth::fixed_file_info(&fixed),
        children: vec![
            Node {
                key: b"StringFileInfo".to_vec(),
                value: Vec::new(),
                children: vec![Node {
                    key: b"040904E4".to_vec(),
                    value: Vec::new(),
                    children: vec![
                        string_node("CompanyName", "Synthetic Co"),
                        string_node("FileVersion", "1.2.3.4"),
                        string_node("X", "odd"),
                    ],
                }],
            },
            Node {
                key: b"VarFileInfo".to_vec(),
                value: Vec::new(),
                children: vec![Node {
                    key: b"Translation".to_vec(),
                    value: vec![0x09, 0x04, 0xe4, 0x04],
                    children: Vec::new(),
                }],
            },
        ],
    };
    (root, fixed)
}

#[test]
fn version_info_walks_to_its_strings() {
    let (root, fixed) = version_tree();
    let b = synth::version(&root);
    let v = version::parse(&b).unwrap();
    assert_eq!(v.fixed, Some(fixed));
    assert_eq!(v.root, root);
    let s = v.strings();
    assert_eq!(s.len(), 3);
    assert_eq!(
        s[0],
        (
            b"040904E4".as_slice(),
            b"CompanyName".as_slice(),
            b"Synthetic Co".as_slice()
        )
    );
    assert_eq!(s[2].2, b"odd");
    assert_eq!(v.translations(), [(0x0409, 0x04e4)]);
    assert!(version::parse(&b[..b.len() - 6]).is_err());
    assert_eq!(version::parse(&b[..3]), Err(bad("version", "truncated")));
}

#[test]
fn version_info_without_fixed_info_has_none() {
    let root = Node {
        key: b"VS_VERSION_INFO".to_vec(),
        value: Vec::new(),
        children: Vec::new(),
    };
    let v = version::parse(&synth::version(&root)).unwrap();
    assert_eq!(v.fixed, None);
    assert!(v.strings().is_empty());
}

#[test]
fn deep_menu_templates_parse_and_drop_on_a_small_stack() {
    std::thread::Builder::new()
        .stack_size(64 * 1024)
        .spawn(|| {
            let mut data = vec![0; 4];
            let popup = (menu::MenuFlags::POPUP | menu::MenuFlags::END).to_le_bytes();
            for _ in 0..8192 {
                data.extend_from_slice(&[popup[0], popup[1], 0]);
            }
            assert!(menu::parse(&data).is_err());
            data.extend_from_slice(&[128, 0, 1, 0, 0]);
            let parsed = menu::parse(&data).unwrap();
            let mut items = &parsed.items[..];
            for _ in 0..8192 {
                let [menu::MenuItem::Popup { items: next, .. }] = items else {
                    panic!("missing popup");
                };
                items = next;
            }
            assert!(matches!(items, [menu::MenuItem::Item { id: 1, .. }]));
        })
        .unwrap()
        .join()
        .unwrap();
}

#[test]
fn deep_version_trees_parse_and_drop_on_a_small_stack() {
    std::thread::Builder::new()
        .stack_size(64 * 1024)
        .spawn(|| {
            let mut data = Vec::new();
            for nodes in (1..=4096u16).rev() {
                data.extend_from_slice(&(nodes * 8).to_le_bytes());
                data.extend_from_slice(&[0, 0, b'x', 0, 0, 0]);
            }
            let parsed = version::parse(&data).unwrap();
            let mut node = &parsed.root;
            for _ in 1..4096 {
                node = &node.children[0];
            }
            assert!(node.children.is_empty());
        })
        .unwrap()
        .join()
        .unwrap();
}

#[test]
fn version_keys_and_children_cannot_cross_node_bounds() {
    assert!(version::parse(&[5, 0, 0, 0, b'x', 0, 0, 0]).is_err());
    assert!(version::parse(&[13, 0, 0, 0, b'x', 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0]).is_err());
}

#[test]
fn a_partial_name_table_length_is_rejected() {
    assert!(nametable::parse(&[1]).is_err());
}

#[test]
fn bitmap_palettes_above_256_entries_are_bounded_by_the_payload() {
    let colors = 257;
    let h = info_header(24, colors, Compression::Rgb);
    let bytes = synth::dib(&h, &vec![0; colors as usize * 4], &[1, 2, 3, 4]);
    let got = bitmap::parse_bitmap(&bytes).unwrap();
    assert_eq!(got.palette_len, colors as usize);
    assert_eq!(got.pixels, [1, 2, 3, 4]);
    assert!(bitmap::parse_bitmap(&bytes[..40]).is_err());
}

#[test]
fn name_tables_end_at_a_zero_length() {
    let entries = vec![
        NameEntry {
            kind: 4,
            id: 1,
            type_name: b"MENU".to_vec(),
            id_name: b"MAINMENU".to_vec(),
        },
        NameEntry {
            kind: 5,
            id: 2,
            type_name: b"DIALOG".to_vec(),
            id_name: b"ABOUTBOX".to_vec(),
        },
    ];
    let b = synth::name_table(&entries);
    assert_eq!(nametable::parse(&b).unwrap(), entries);
    assert_eq!(nametable::parse(&b[..b.len() - 2]).unwrap().len(), 2);
    assert!(nametable::parse(&b[..b.len() - 6]).is_err());
    assert_eq!(
        nametable::parse(&b[..10]),
        Err(bad("name table", "entry past the end"))
    );
}
