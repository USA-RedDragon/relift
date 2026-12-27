use relift_nds_formats::{Banner, checksum::crc16};

fn seal(data: &mut [u8]) {
    for (field, range) in [
        (2, 0x20..0x840),
        (4, 0x20..0x940),
        (6, 0x20..0xa40),
        (8, 0x1240..0x23c0),
    ] {
        if let Some(payload) = data.get(range) {
            let crc = crc16(payload);
            data[field..field + 2].copy_from_slice(&crc.to_le_bytes());
        }
    }
}

fn blank(version: u16, len: usize) -> Vec<u8> {
    let mut data = vec![0; len];
    data[..2].copy_from_slice(&version.to_le_bytes());
    seal(&mut data);
    data
}

#[test]
fn only_complete_known_banners_with_matching_crcs_are_accepted() {
    assert!(Banner::parse(&[]).is_none());
    for version in [0, 4, 0x101, 0xffff] {
        assert!(Banner::parse(&blank(version, 0x23c0)).is_none());
    }
    for (version, len, checks) in [
        (1, 0x840, 1),
        (2, 0x940, 2),
        (3, 0xa40, 3),
        (0x103, 0x23c0, 4),
    ] {
        let mut data = blank(version, len);
        assert_eq!(Banner::parse(&data).unwrap().version, version);
        assert!(Banner::parse(&data[..len - 1]).is_none());
        for i in 1..=checks {
            data[i * 2] ^= 1;
            assert!(Banner::parse(&data).is_none());
            data[i * 2] ^= 1;
        }
        data[len - 1] ^= 1;
        assert!(Banner::parse(&data).is_none());
    }
}

fn put_title(bytes: &mut [u8], slot: usize, text: &str) {
    let start = 0x240 + 0x100 * slot;
    let field = &mut bytes[start..start + 0x100];
    field.fill(0);
    for (word, code) in field
        .as_chunks_mut::<2>()
        .0
        .iter_mut()
        .zip(text.encode_utf16())
    {
        word.copy_from_slice(&code.to_le_bytes());
    }
}

#[test]
fn reads_only_the_advertised_language_slots_without_rewriting_lines() {
    let titles = [
        "\u{65e5}",
        " \n  Kite \r\nA second line\nThird \0hidden",
        "\u{1f340}",
        "D",
        "I",
        "E",
        "\u{4e2d}",
        "\u{d55c}",
    ];
    for (version, count) in [(1, 6), (2, 7), (3, 8), (0x103, 8)] {
        let mut data = blank(version, 0x23c0);
        for (index, title) in titles.iter().enumerate() {
            put_title(&mut data, index, title);
        }
        seal(&mut data);
        let banner = Banner::parse(&data).unwrap();
        let expected: Vec<_> = titles[..count]
            .iter()
            .map(|s| s.split('\0').next().unwrap())
            .collect();
        assert_eq!(banner.titles, expected);
    }
}

#[test]
fn title_selection_skips_blank_and_invalid_slots_and_preserves_raw_text() {
    let mut data = blank(1, 0x840);
    assert!(Banner::parse(&data).unwrap().display_title(0).is_none());
    let english = "  \r\n  Balloon\t \r\nSky\n \n";
    put_title(&mut data, 0, "First");
    put_title(&mut data, 1, english);
    put_title(&mut data, 2, "  \n\t");
    put_title(&mut data, 5, &"z".repeat(128));
    seal(&mut data);
    let banner = Banner::parse(&data).unwrap();
    assert_eq!(banner.title(2), Some(english));
    assert_eq!(banner.title(5).unwrap().len(), 128);
    assert_eq!(banner.display_title(usize::MAX), Some("Balloon"));
    assert_eq!(banner.display_title(0), Some("First"));
    data[0x340..0x342].copy_from_slice(&0xdc00u16.to_le_bytes());
    seal(&mut data);
    let banner = Banner::parse(&data).unwrap();
    assert_eq!(banner.title(1), Some("First"));
    assert_eq!(banner.titles[1], "");
}

#[test]
fn static_icon_unpacks_low_nibble_first_across_tile_rows() {
    let mut data = blank(1, 0x840);
    for (i, color) in [0x7fffu16, 0x001f, 0x03e0, 0x7c00, 0x8010]
        .into_iter()
        .enumerate()
    {
        let start = 0x220 + 2 * i;
        data[start..start + 2].copy_from_slice(&color.to_le_bytes());
    }
    data[0x20] = 0x21;
    data[0x40] = 3;
    data[0xa0] = 4;
    data[0x21f] = 0x10;
    seal(&mut data);
    let rgba = Banner::parse(&data).unwrap().icon_rgba;
    let pixel = |x: usize, y: usize| {
        let p = 4 * (32 * y + x);
        &rgba[p..p + 4]
    };
    assert_eq!(rgba.len(), 32 * 32 * 4);
    assert_eq!(pixel(0, 0), [255, 0, 0, 255]);
    assert_eq!(pixel(1, 0), [0, 255, 0, 255]);
    assert_eq!(pixel(2, 0), [0, 0, 0, 0]);
    assert_eq!(pixel(8, 0), [0, 0, 255, 255]);
    assert_eq!(pixel(0, 8), [132, 0, 0, 255]);
    assert_eq!(pixel(31, 31), [255, 0, 0, 255]);
}

#[test]
fn animation_selects_independent_bitmap_and_palette_and_flips_each_axis() {
    let mut data = blank(0x103, 0x23c0);
    data[0x1240 + 7 * 0x200] = 0x21;
    let palette = 0x2240 + 6 * 0x20;
    data[palette + 2..palette + 4].copy_from_slice(&0x001fu16.to_le_bytes());
    data[palette + 4..palette + 6].copy_from_slice(&0x7c00u16.to_le_bytes());
    for (i, token) in [0x3702u16, 0x7703, 0xb704, 0xf705, 0, 0x3706]
        .into_iter()
        .enumerate()
    {
        let start = 0x2340 + 2 * i;
        data[start..start + 2].copy_from_slice(&token.to_le_bytes());
    }
    seal(&mut data);
    let banner = Banner::parse(&data).unwrap();
    let frames = banner.animation.as_ref().unwrap();
    assert_eq!(frames.len(), 4);
    for (frame, (ticks, x, y, next_x)) in
        frames
            .iter()
            .zip([(2, 0, 0, 1), (3, 31, 0, 30), (4, 0, 31, 1), (5, 31, 31, 30)])
    {
        assert_eq!(frame.duration_ticks, ticks);
        assert_eq!(frame.rgba.len(), 32 * 32 * 4);
        let pixel = |x: usize, y: usize| &frame.rgba[4 * (y * 32 + x)..4 * (y * 32 + x) + 4];
        assert_eq!(pixel(x, y), [255, 0, 0, 255]);
        assert_eq!(pixel(next_x, y), [0, 0, 255, 255]);
        assert_eq!(pixel(15, 15), [0, 0, 0, 0]);
    }
    assert!(banner.icon_rgba.iter().all(|&byte| byte == 0));
    assert!(
        Banner::parse(&blank(0x103, 0x23c0))
            .unwrap()
            .animation
            .is_none()
    );
    assert!(Banner::parse(&blank(3, 0xa40)).unwrap().animation.is_none());
}

#[test]
fn missing_or_damaged_banner_does_not_prevent_header_fallback() {
    use relift_nds_formats::Header;
    use relift_nds_formats::synth::{self, Spec};
    let mut image = synth::rom(&Spec {
        title: "PLAIN".to_owned(),
        ..Spec::default()
    });
    let start = image.len();
    image.extend(blank(1, 0x840));
    assert!(Banner::from_rom(&image[..0x6b]).is_none());
    for offset in [0, 0x100, u32::MAX, image.len() as u32] {
        image[0x68..0x6c].copy_from_slice(&offset.to_le_bytes());
        assert!(Banner::from_rom(&image).is_none());
    }
    image[0x68..0x6c].copy_from_slice(&(start as u32).to_le_bytes());
    assert_eq!(Banner::from_rom(&image).unwrap().version, 1);
    image[start + 0x20] ^= 1;
    assert!(Banner::from_rom(&image).is_none());
    assert_eq!(Header::parse(&image).unwrap().title, "PLAIN");
}
