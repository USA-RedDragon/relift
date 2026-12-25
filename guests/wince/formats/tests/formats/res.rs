use crate::common::*;
use relift_wince_formats::pe::Image;
use relift_wince_formats::res::dialog::{self, StdClass};
use relift_wince_formats::res::dib::{self, Bitmap, GroupImage, GroupKind, Picture};
use relift_wince_formats::res::{
    self, Decoded, Error, Ref, accel, lnk, menu, menubar, strings, version,
};

fn image_with(items: Vec<(ResKey, Vec<u8>)>) -> Vec<u8> {
    build_pe(&Spec {
        resources: items,
        ..Spec::default()
    })
}

#[test]
fn string_table_ids_follow_the_block_number() {
    let bytes = image_with(vec![
        (
            ResKey::Typed(6, 3),
            res_strings(&["", "alpha", "", "bet\u{e9}"]),
        ),
        (ResKey::Typed(6, 1), res_strings(&["first"])),
    ]);
    let img = Image::parse(&bytes).unwrap();
    let all = res::string_table(&img).unwrap();
    let got: Vec<(u32, &str)> = all.iter().map(|e| (e.id, e.text.as_str())).collect();
    assert_eq!(got, [(0, "first"), (33, "alpha"), (35, "bet\u{e9}")]);
}

#[test]
fn string_table_errors_are_named() {
    assert_eq!(
        strings::parse_block(0, &[0; 32]),
        Err(Error::Malformed {
            what: "string table",
            why: "block 0 does not exist"
        })
    );
    assert_eq!(
        strings::parse_block(1, &[0; 10]),
        Err(Error::Truncated {
            what: "string table"
        })
    );
    let mut d = res_strings(&["abc"]);
    d.truncate(d.len() - 30);
    assert!(strings::parse_block(1, &d).is_err());
    let mut bad = Vec::new();
    p16(&mut bad, 1);
    p16(&mut bad, 0xD800);
    bad.resize(34, 0);
    assert!(matches!(
        strings::parse_block(1, &bad),
        Err(Error::Malformed { .. })
    ));
}

#[test]
fn standard_dialog_round_trips() {
    let bytes = image_with(vec![(ResKey::Typed(5, 101), res_dialog())]);
    let img = Image::parse(&bytes).unwrap();
    let r = res::find(&img, 5, 101).unwrap();
    let Decoded::Dialog(d) = res::decode(&img, r).unwrap() else {
        panic!("not a dialog")
    };
    assert!(!d.extended);
    assert_eq!((d.x, d.y, d.cx, d.cy), (10, 20, 100, 50));
    assert_eq!(d.title, "Hi");
    assert_eq!(d.menu, Ref::None);
    let font = d.font.unwrap();
    assert_eq!((font.point_size, font.face.as_str()), (8, "Tahoma"));
    assert_eq!(d.items.len(), 2);
    assert_eq!(d.items[0].id, 1);
    assert_eq!(d.items[0].class, Ref::Id(0x80));
    assert_eq!(d.items[0].std_class(), Some(StdClass::Button));
    assert_eq!(d.items[0].title, Ref::Name("OK".into()));
    assert_eq!(d.items[1].class, Ref::Name("MyCtl".into()));
    assert_eq!(d.items[1].std_class(), None);
    assert_eq!(d.items[1].title, Ref::Id(0x102));
    assert_eq!(d.items[1].data, [7, 8]);
}

#[test]
fn extended_dialog_round_trips() {
    let d = dialog::parse(&res_dialogex()).unwrap();
    assert!(d.extended);
    assert_eq!(d.help_id, 77);
    assert_eq!(d.ex_style, 0x100);
    assert_eq!(d.menu, Ref::Id(0x65));
    assert_eq!(d.class, Ref::Name("DlgClass".into()));
    assert_eq!(d.title, "Ex");
    let f = d.font.unwrap();
    assert_eq!(
        (f.point_size, f.weight, f.italic, f.charset),
        (9, 700, true, 0)
    );
    assert_eq!(f.face, "Arial");
    assert_eq!(d.items.len(), 1);
    let i = &d.items[0];
    assert_eq!((i.help_id, i.id, i.cx), (5, 0x1_0002, 50));
    assert_eq!(i.std_class(), Some(StdClass::Edit));
}

#[test]
fn dialog_classes_cover_the_predefined_ordinals() {
    let all = [
        (0x80, StdClass::Button),
        (0x81, StdClass::Edit),
        (0x82, StdClass::Static),
        (0x83, StdClass::ListBox),
        (0x84, StdClass::ScrollBar),
        (0x85, StdClass::ComboBox),
    ];
    for (o, c) in all {
        assert_eq!(StdClass::from_ordinal(o), Some(c));
    }
    assert_eq!(StdClass::from_ordinal(0x86), None);
}

#[test]
fn dialog_errors_are_named() {
    let good = res_dialog();
    for cut in [0, 5, 20, 40, good.len() - 1] {
        assert!(
            matches!(dialog::parse(&good[..cut]), Err(Error::Truncated { .. })),
            "cut at {cut}"
        );
    }
    let mut many = good.clone();
    many[8..10].copy_from_slice(&5000u16.to_le_bytes());
    assert_eq!(
        dialog::parse(&many),
        Err(Error::Limit {
            what: "dialog items"
        })
    );
}

#[test]
fn standard_menu_nests_popups() {
    let m = menu::parse(&res_menu()).unwrap();
    assert!(!m.extended);
    assert_eq!(m.items.len(), 2);
    assert_eq!(m.items[0].text, "File");
    let file = m.items[0].popup.as_ref().unwrap();
    assert_eq!(file.len(), 3);
    assert_eq!((file[0].id, file[0].text.as_str()), (100, "Open"));
    assert!(file[1].is_separator());
    assert_eq!(file[2].id, 101);
    assert_eq!(file[2].flags & menu::MF_CHECKED, menu::MF_CHECKED);
    assert_eq!(m.items[1].popup.as_ref().unwrap()[0].text, "About");
}

#[test]
fn extended_menu_nests_popups() {
    let bytes = image_with(vec![(ResKey::Typed(4, 7), res_menuex())]);
    let img = Image::parse(&bytes).unwrap();
    let Decoded::Menu(m) = res::decode(&img, res::find(&img, 4, 7).unwrap()).unwrap() else {
        panic!("not a menu")
    };
    assert!(m.extended);
    assert_eq!(m.help_id, 55);
    assert_eq!(m.items.len(), 2);
    let file = m.items[0].popup.as_ref().unwrap();
    assert_eq!(m.items[0].help_id, 66);
    assert_eq!(file.len(), 3);
    assert_eq!(file[0].text, "New");
    assert_eq!(file[1].flags, 0x800);
    assert_eq!((file[2].id, file[2].state), (12, 3));
    assert_eq!(m.items[1].text, "Last");
}

#[test]
fn menu_errors_are_named() {
    let mut v = res_menu();
    v[0] = 9;
    assert_eq!(
        menu::parse(&v),
        Err(Error::Unsupported {
            what: "menu version",
            value: 9
        })
    );
    let good = res_menu();
    assert!(matches!(
        menu::parse(&good[..good.len() - 4]),
        Err(Error::Truncated { .. })
    ));
    let mut deep = Vec::new();
    p16(&mut deep, 0);
    p16(&mut deep, 0);
    for _ in 0..40 {
        p16(&mut deep, 0x10);
        wide(&mut deep, "p");
    }
    assert_eq!(
        menu::parse(&deep),
        Err(Error::Limit {
            what: "menu levels"
        })
    );
    let mut ex = res_menuex();
    ex[2..4].copy_from_slice(&0x7000u16.to_le_bytes());
    assert!(menu::parse(&ex).is_err());
}

#[test]
fn accelerators_round_trip() {
    let a = accel::parse(&res_accel()).unwrap();
    assert_eq!(a.len(), 2);
    assert_eq!(
        (a[0].key, a[0].command, a[0].flags),
        (0x41, 300, accel::FVIRTKEY)
    );
    assert_eq!(a[1].flags, accel::FVIRTKEY | accel::FCONTROL);
    assert_eq!(a[1].command, 301);
    let mut open = res_accel();
    open[8] &= 0x7F;
    assert_eq!(
        accel::parse(&open[..16]),
        Err(Error::Malformed {
            what: "accelerator table",
            why: "the last entry flag is missing"
        })
    );
    let mut first_only = res_accel();
    first_only.truncate(5);
    assert!(matches!(
        accel::parse(&first_only),
        Err(Error::Truncated { .. })
    ));
    let mut never = res_accel();
    never[8] = 1;
    assert!(accel::parse(&never).is_err());
    let mut tail = res_accel();
    tail.extend_from_slice(&[0; 8]);
    assert!(matches!(accel::parse(&tail), Err(Error::Malformed { .. })));
}

const RED: [u8; 4] = [255, 0, 0, 255];
const GREEN: [u8; 4] = [0, 255, 0, 255];
const BLUE: [u8; 4] = [0, 0, 255, 255];
const BLACK: [u8; 4] = [0, 0, 0, 255];
const WHITE: [u8; 4] = [255, 255, 255, 255];

fn flat(px: &[[u8; 4]]) -> Vec<u8> {
    px.iter().flatten().copied().collect()
}

#[test]
fn bitmaps_decode_at_every_depth() {
    let pal2 = [[0, 0, 0], [255, 255, 255]];
    let b = dib(3, 2, 1, 0, &[], &pal2, &[&[0x40], &[0xA0]]);
    let img = Bitmap::parse(&b).unwrap().to_rgba().unwrap();
    assert_eq!(
        img.pixels,
        flat(&[WHITE, BLACK, WHITE, BLACK, WHITE, BLACK])
    );

    let pal4 = [[0, 0, 0], [255, 0, 0], [0, 255, 0], [0, 0, 255]];
    let b = dib(3, 2, 2, 0, &[], &pal4, &[&[0x18], &[0x6C]]);
    let img = Bitmap::parse(&b).unwrap().to_rgba().unwrap();
    assert_eq!(img.pixels, flat(&[RED, GREEN, BLUE, BLACK, RED, GREEN]));

    let mut pal16 = vec![[0, 0, 0]; 16];
    pal16[1] = [255, 0, 0];
    pal16[2] = [0, 255, 0];
    pal16[3] = [0, 0, 255];
    let b = dib(3, 2, 4, 0, &[], &pal16, &[&[0x12, 0x30], &[0x32, 0x10]]);
    let img = Bitmap::parse(&b).unwrap().to_rgba().unwrap();
    assert_eq!(img.pixels, flat(&[BLUE, GREEN, RED, RED, GREEN, BLUE]));

    let mut pal256 = vec![[0, 0, 0]; 256];
    pal256[7] = [255, 0, 0];
    let b = dib(3, 2, 8, 0, &[], &pal256, &[&[7, 0, 7], &[0, 7, 0]]);
    let bmp = Bitmap::parse(&b).unwrap();
    assert_eq!((bmp.width(), bmp.height(), bmp.bit_count()), (3, 2, 8));
    assert_eq!(
        bmp.to_rgba().unwrap().pixels,
        flat(&[BLACK, RED, BLACK, RED, BLACK, RED])
    );

    let b = dib(
        3,
        2,
        16,
        0,
        &[],
        &[],
        &[&[0x00, 0x7C, 0xE0, 0x03, 0x1F, 0x00], &[0; 6]],
    );
    let img = Bitmap::parse(&b).unwrap().to_rgba().unwrap();
    assert_eq!(img.pixels[..12], flat(&[BLACK, BLACK, BLACK])[..]);
    assert_eq!(img.pixels[12..], flat(&[RED, GREEN, BLUE])[..]);

    let b = dib(2, 1, 24, 0, &[], &[], &[&[0, 0, 255, 255, 0, 0]]);
    let img = Bitmap::parse(&b).unwrap().to_rgba().unwrap();
    assert_eq!(img.pixels, flat(&[RED, BLUE]));

    let b = dib(2, -1, 32, 0, &[], &[], &[&[0, 255, 0, 7, 255, 0, 0, 7]]);
    let img = Bitmap::parse(&b).unwrap().to_rgba().unwrap();
    assert_eq!(img.pixels, flat(&[GREEN, BLUE]));
}

#[test]
fn rgb565_bit_fields_decode() {
    let b = dib(
        3,
        1,
        16,
        3,
        &[0xF800, 0x07E0, 0x001F],
        &[],
        &[&[0x00, 0xF8, 0xE0, 0x07, 0x1F, 0x00]],
    );
    let bmp = Bitmap::parse(&b).unwrap();
    assert!(bmp.has_bitfields());
    assert_eq!(bmp.to_rgba().unwrap().pixels, flat(&[RED, GREEN, BLUE]));
    let w = dib(
        1,
        1,
        16,
        3,
        &[0xF800, 0x07E0, 0x001F],
        &[],
        &[&[0xFF, 0xFF]],
    );
    assert_eq!(Bitmap::parse(&w).unwrap().to_rgba().unwrap().pixels, WHITE);
}

#[test]
fn bitmap_errors_are_named() {
    let ok = dib(
        3,
        2,
        1,
        0,
        &[],
        &[[0, 0, 0], [255, 255, 255]],
        &[&[0x40], &[0xA0]],
    );
    assert!(Bitmap::parse(&ok).is_ok());
    assert!(matches!(
        Bitmap::parse(&ok[..20]),
        Err(Error::Truncated { .. })
    ));
    assert!(matches!(
        Bitmap::parse(&ok[..ok.len() - 3]),
        Err(Error::Truncated { .. })
    ));
    let mut v = ok.clone();
    v[14..16].copy_from_slice(&3u16.to_le_bytes());
    assert_eq!(
        Bitmap::parse(&v).unwrap_err(),
        Error::Unsupported {
            what: "bitmap depth",
            value: 3
        }
    );
    let mut v = ok.clone();
    v[16..20].copy_from_slice(&1u32.to_le_bytes());
    assert_eq!(
        Bitmap::parse(&v).unwrap_err(),
        Error::Unsupported {
            what: "bitmap compression",
            value: 1
        }
    );
    let mut v = ok.clone();
    v[0..4].copy_from_slice(&12u32.to_le_bytes());
    assert!(matches!(Bitmap::parse(&v), Err(Error::Unsupported { .. })));
    let mut v = ok.clone();
    v[12..14].copy_from_slice(&2u16.to_le_bytes());
    assert!(matches!(Bitmap::parse(&v), Err(Error::Malformed { .. })));
    let mut v = ok.clone();
    v[4..8].copy_from_slice(&0u32.to_le_bytes());
    assert!(matches!(Bitmap::parse(&v), Err(Error::Malformed { .. })));
    let mut v = ok.clone();
    v[4..8].copy_from_slice(&0x7FFF_0000u32.to_le_bytes());
    assert_eq!(
        Bitmap::parse(&v).unwrap_err(),
        Error::Limit {
            what: "bitmap pixels"
        }
    );
    let mut v = ok.clone();
    v[32..36].copy_from_slice(&9u32.to_le_bytes());
    assert!(matches!(Bitmap::parse(&v), Err(Error::Malformed { .. })));
    let zero_mask = dib(1, 1, 16, 3, &[0, 0x07E0, 0x001F], &[], &[&[0, 0]]);
    assert!(matches!(
        Bitmap::parse(&zero_mask),
        Err(Error::Malformed { .. })
    ));
    let bf24 = dib(1, 1, 24, 3, &[1, 2, 4], &[], &[&[0, 0, 0]]);
    assert!(matches!(Bitmap::parse(&bf24), Err(Error::Malformed { .. })));
}

fn icon_2x2(pixels_bottom_first: [u8; 2], and_bottom_first: [u8; 2]) -> Vec<u8> {
    let mut d = dib(
        2,
        4,
        1,
        0,
        &[],
        &[[0, 0, 0], [255, 255, 255]],
        &[&[pixels_bottom_first[0]], &[pixels_bottom_first[1]]],
    );
    for m in and_bottom_first {
        d.push(m);
        d.extend_from_slice(&[0, 0, 0]);
    }
    d
}

#[test]
fn icon_masks_become_alpha() {
    let icon = icon_2x2([0x80, 0x40], [0x40, 0x00]);
    let Picture::Rgba(p) = dib::decode_icon(&icon).unwrap() else {
        panic!("not pixels")
    };
    assert_eq!((p.width, p.height), (2, 2));
    assert_eq!(p.pixels, flat(&[BLACK, WHITE, WHITE, [0, 0, 0, 0]]));
}

#[test]
fn icon_with_alpha_channel_keeps_it() {
    let mut d = dib(1, 2, 32, 0, &[], &[], &[&[10, 20, 30, 128]]);
    d.extend_from_slice(&[0x80, 0, 0, 0]);
    let Picture::Rgba(p) = dib::decode_icon(&d).unwrap() else {
        panic!("not pixels")
    };
    assert_eq!(p.pixels, [30, 20, 10, 128]);
}

#[test]
fn png_icons_are_returned_as_bytes() {
    let png = png_header(48, 32);
    assert_eq!(dib::png_size(&png), Ok((48, 32)));
    assert_eq!(dib::decode_icon(&png), Ok(Picture::Png(png.clone())));
    let mut bad = png.clone();
    bad[12..16].copy_from_slice(b"IDAT");
    assert!(matches!(
        dib::decode_icon(&bad),
        Err(Error::Malformed { .. })
    ));
    assert!(matches!(
        dib::png_size(&png[..14]),
        Err(Error::Truncated { .. })
    ));
}

#[test]
fn icon_and_cursor_groups_resolve_their_members() {
    let icon = icon_2x2([0x80, 0x40], [0x40, 0x00]);
    let mut cursor = Vec::new();
    p16(&mut cursor, 1);
    p16(&mut cursor, 1);
    cursor.extend(icon_2x2([0x80, 0x40], [0x00, 0x00]));
    let bytes = image_with(vec![
        (ResKey::Typed(14, 1), res_group(1, &[(2, 1, 5), (3, 1, 6)])),
        (ResKey::Typed(3, 5), icon.clone()),
        (ResKey::Typed(12, 2), res_group(2, &[(2, 1, 9)])),
        (ResKey::Typed(1, 9), cursor),
    ]);
    let img = Image::parse(&bytes).unwrap();
    let g = dib::parse_group(
        res::data(&img, res::find(&img, 14, 1).unwrap()).unwrap(),
        GroupKind::Icon,
    )
    .unwrap();
    assert_eq!(g.entries.len(), 2);
    assert_eq!((g.entries[0].width, g.entries[0].id), (2, 5));
    assert_eq!(
        res::group_images(&img, &g),
        Err(Error::NotFound {
            what: "group member"
        })
    );
    let one = dib::Group {
        kind: GroupKind::Icon,
        entries: vec![g.entries[0]],
    };
    let imgs = res::group_images(&img, &one).unwrap();
    assert!(matches!(&imgs[0], GroupImage::Icon(Picture::Rgba(p)) if p.width == 2));
    let cg = dib::parse_group(
        res::data(&img, res::find(&img, 12, 2).unwrap()).unwrap(),
        GroupKind::Cursor,
    )
    .unwrap();
    assert_eq!((cg.entries[0].width, cg.entries[0].height), (2, 2));
    let cs = res::group_images(&img, &cg).unwrap();
    let GroupImage::Cursor(c) = &cs[0] else {
        panic!("not a cursor")
    };
    assert_eq!(c.hotspot, (1, 1));
    assert_eq!(c.image.pixels[3], 255);
    let decoded = res::decode_all(&img);
    assert_eq!(decoded.len(), 4);
    assert!(decoded.iter().all(|(_, d)| d.is_ok()));
}

#[test]
fn group_errors_are_named() {
    let g = res_group(1, &[(16, 4, 1)]);
    assert!(dib::parse_group(&g, GroupKind::Icon).is_ok());
    assert!(matches!(
        dib::parse_group(&g, GroupKind::Cursor),
        Err(Error::Malformed { .. })
    ));
    let mut v = g.clone();
    v[0] = 1;
    assert!(matches!(
        dib::parse_group(&v, GroupKind::Icon),
        Err(Error::Malformed { .. })
    ));
    assert!(matches!(
        dib::parse_group(&g[..10], GroupKind::Icon),
        Err(Error::Truncated { .. })
    ));
    let mut v = g.clone();
    v[4..6].copy_from_slice(&5000u16.to_le_bytes());
    assert_eq!(
        dib::parse_group(&v, GroupKind::Icon),
        Err(Error::Limit {
            what: "group members"
        })
    );
    assert!(matches!(
        dib::decode_cursor(&[1, 0]),
        Err(Error::Truncated { .. })
    ));
}

#[test]
fn version_info_round_trips() {
    let bytes = image_with(vec![(ResKey::Typed(16, 1), res_version())]);
    let img = Image::parse(&bytes).unwrap();
    let Decoded::Version(v) = res::decode(&img, res::find(&img, 16, 1).unwrap()).unwrap() else {
        panic!("not version info")
    };
    let f = v.fixed.unwrap();
    assert_eq!(f.file_version, (0x0001_0002, 0x0003_0004));
    assert_eq!(f.product_version, (0x0001_0000, 0x0002_0000));
    assert_eq!(f.flags_mask, 0x3F);
    assert_eq!(f.os, 0x0004_0004);
    assert_eq!(f.file_type, 1);
    assert_eq!(v.tables.len(), 1);
    assert_eq!(v.tables[0].key, "040904B0");
    assert_eq!(v.string("FileDescription"), Some("Sample"));
    assert_eq!(v.string("CompanyName"), Some("Acme"));
    assert_eq!(v.string("Missing"), None);
    assert_eq!(v.translations, [(0x409, 0x4B0)]);
}

#[test]
fn version_errors_are_named() {
    let good = res_version();
    assert!(matches!(
        version::parse(&good[..30]),
        Err(Error::Truncated { .. })
    ));
    let mut v = good.clone();
    v[6] = b'X';
    assert!(matches!(version::parse(&v), Err(Error::Malformed { .. })));
    let mut v = good.clone();
    let at = 40;
    v[at] ^= 0xFF;
    assert!(matches!(version::parse(&v), Err(Error::Malformed { .. })));
    let mut v = good.clone();
    v[0..2].copy_from_slice(&3u16.to_le_bytes());
    assert!(matches!(version::parse(&v), Err(Error::Malformed { .. })));
    assert!(matches!(version::parse(&[]), Err(Error::Truncated { .. })));
}

#[test]
fn menu_bar_round_trips() {
    let bytes = image_with(vec![(ResKey::Named("SHMENUBAR", 5), res_menubar())]);
    let img = Image::parse(&bytes).unwrap();
    let Decoded::MenuBar(m) = res::decode(&img, &img.resources[0]).unwrap() else {
        panic!("not a menu bar")
    };
    assert_eq!(m.menu_id, 0x7C);
    assert_eq!(m.buttons.len(), 2);
    assert!(m.buttons[0].is_text_only());
    assert!(!m.buttons[0].has_menu());
    assert_eq!(m.buttons[0].command, 0x9C56);
    assert_eq!(m.buttons[0].state, menubar::TBSTATE_ENABLED);
    assert_eq!(
        m.buttons[1].style,
        menubar::TBSTYLE_DROPDOWN | menubar::TBSTYLE_AUTOSIZE
    );
    assert!(m.buttons[1].has_menu());
    assert_eq!(m.buttons[1].string_id, 0x9C59);
    assert_eq!(m.buttons[1].submenu, 0);
}

#[test]
fn menu_bar_errors_are_named() {
    let good = res_menubar();
    assert!(matches!(
        menubar::parse(&good[..good.len() - 1]),
        Err(Error::Truncated { .. })
    ));
    let mut v = good.clone();
    v.push(0);
    assert!(matches!(menubar::parse(&v), Err(Error::Malformed { .. })));
    let mut v = good.clone();
    v[2..4].copy_from_slice(&200u16.to_le_bytes());
    assert_eq!(menubar::parse(&v), Err(Error::Limit { what: "buttons" }));
}

#[test]
fn rcdata_and_unknown_types_keep_their_size() {
    let bytes = image_with(vec![
        (ResKey::Typed(10, 1), vec![1, 2, 3]),
        (ResKey::Typed(240, 1), vec![9; 5]),
    ]);
    let img = Image::parse(&bytes).unwrap();
    let all = res::decode_all(&img);
    assert_eq!(all[0].1, Ok(Decoded::RcData { len: 3 }));
    assert_eq!(all[1].1, Ok(Decoded::Other { len: 5 }));
}

#[test]
fn bad_resources_inside_an_image_give_errors_not_panics() {
    let bytes = image_with(vec![
        (ResKey::Typed(6, 0), vec![0; 32]),
        (ResKey::Name("junk"), vec![1]),
        (ResKey::Typed(2, 1), vec![1, 2]),
    ]);
    let img = Image::parse(&bytes).unwrap();
    let all = res::decode_all(&img);
    assert!(all.iter().filter(|(_, d)| d.is_err()).count() >= 2);
    assert_eq!(
        res::string_table(&img),
        Err(Error::Malformed {
            what: "string table",
            why: "block 0 does not exist"
        })
    );
}

fn lnk_text(body: &str) -> String {
    format!("{}#{}", body.chars().count(), body)
}

#[test]
fn shortcut_text_forms_parse() {
    let s = lnk::parse(&lnk_text("\\Windows\\app.exe -x -y")).unwrap();
    assert_eq!(s.target, "\\Windows\\app.exe");
    assert_eq!(s.args, "-x -y");
    assert_eq!(s.icon, None);
    let s = lnk::parse(&lnk_text("\"\\My Files\\a.exe\" go now")).unwrap();
    assert_eq!(s.target, "\\My Files\\a.exe");
    assert_eq!(s.args, "go now");
    let s = lnk::parse(&lnk_text("\\Windows\\app.exe?2")).unwrap();
    assert_eq!(s.target, "\\Windows\\app.exe");
    assert_eq!(
        s.icon,
        Some(lnk::Icon {
            path: None,
            index: 2
        })
    );
    let s = lnk::parse(&format!("\u{feff}{}", lnk_text("\\p\\a.exe?\\p\\i.dll,-3"))).unwrap();
    assert_eq!(s.target, "\\p\\a.exe");
    assert_eq!(
        s.icon,
        Some(lnk::Icon {
            path: Some("\\p\\i.dll".into()),
            index: -3
        })
    );
    let s = lnk::parse(&lnk_text("\\a.exe x ?4")).unwrap();
    assert_eq!((s.args.as_str(), s.icon.unwrap().index), ("x", 4));
}

#[test]
fn shortcut_errors_are_named() {
    for bad in ["no hash", "x#abc", "50#short", "5#\"abc", "0#", "3#?1"] {
        assert!(
            matches!(
                lnk::parse(bad),
                Err(Error::Malformed {
                    what: "shortcut",
                    ..
                })
            ),
            "{bad}"
        );
    }
    assert!(lnk::parse(&lnk_text("a.exe?z")).is_err());
}

#[test]
fn error_messages_name_the_problem() {
    assert_eq!(Error::Truncated { what: "x" }.to_string(), "x is cut short");
    assert_eq!(
        Error::Unsupported {
            what: "bitmap depth",
            value: 3
        }
        .to_string(),
        "unsupported bitmap depth 0x3"
    );
    assert_eq!(Error::Limit { what: "x" }.to_string(), "too many x");
    assert_eq!(
        Error::NotFound { what: "x" }.to_string(),
        "no x in the image"
    );
    assert_eq!(
        Error::Malformed {
            what: "a",
            why: "b"
        }
        .to_string(),
        "malformed a: b"
    );
}
