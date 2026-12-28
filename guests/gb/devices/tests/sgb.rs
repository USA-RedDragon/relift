use relift_gb_devices::{
    BTN_A, BTN_B, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_SELECT, BTN_START, BTN_UP, FRAME_DOTS, Rlgbd,
    rlgbd_set_buttons, rlgbd_set_pad_buttons, rlgbd_sgb_border_rgba, rlgbd_sgb_frame_rgb,
};

fn machine(model: u32) -> Rlgbd {
    let mut rom = vec![0; 0x8000];
    rom[0x100..0x104].copy_from_slice(&[0x00, 0xc3, 0x50, 0x01]);
    rom[0x146] = 3;
    rom[0x14b] = 0x33;
    rom[0x150..0x152].copy_from_slice(&[0x18, 0xfe]);
    Rlgbd::new(model, &rom).unwrap()
}

fn send(m: &mut Rlgbd, cmd: u8, params: &[u8]) {
    let mut payload = [0; 16];
    payload[0] = cmd << 3 | 1;
    payload[1..1 + params.len()].copy_from_slice(params);
    m.write(0xff00, 0);
    m.write(0xff00, 0x30);
    for v in payload {
        for i in 0..8 {
            m.write(0xff00, if v & (1 << i) == 0 { 0x20 } else { 0x10 });
            m.write(0xff00, 0x30);
        }
    }
    m.write(0xff00, 0x20);
    m.write(0xff00, 0x30);
}

fn run_frames(m: &mut Rlgbd) {
    for _ in 0..6 * FRAME_DOTS / 4 {
        m.advance(4);
        m.frame_poll();
    }
}

fn transfer(m: &mut Rlgbd, cmd: u8, param: u8, payload: &[u8; 4096]) {
    m.write(0xff40, 0);
    m.write(0xff42, 0);
    m.write(0xff43, 0);
    m.write(0xff47, 0xe4);
    for (offset, &v) in payload.iter().enumerate() {
        let offset = u16::try_from(offset).unwrap();
        m.write(0x8000 + (255 - offset / 16) * 16 + offset % 16, v);
    }
    for t in 0..256u16 {
        m.write(0x9800 + 32 * (t / 20) + t % 20, 255 - t as u8);
    }
    m.write(0xff40, 0x91);
    send(m, cmd, &[param]);
    run_frames(m);
}

#[test]
fn uploaded_palette_and_attribute_files_change_game_pixels() {
    for model in [7, 8] {
        let mut m = machine(model);
        let mut palettes = [0; 4096];
        palettes[2..4].copy_from_slice(&[0x1f, 0]);
        palettes[511 * 8 + 2..511 * 8 + 4].copy_from_slice(&[0xe0, 3]);
        transfer(&mut m, 0x0b, 0, &palettes);
        let mut attributes = [0; 4096];
        attributes[44 * 90] = 0x40;
        transfer(&mut m, 0x15, 0, &attributes);
        m.write(0xff40, 0);
        for row in 0..8 {
            m.write(0x8000 + 2 * row, 0xff);
        }
        for col in 0..20 {
            m.write(0x9800 + col, 0);
        }
        m.write(0xff40, 0x91);
        send(&mut m, 0x0a, &[0, 0, 0xff, 1, 0, 0, 0, 0, 0x80 | 44]);
        run_frames(&mut m);
        assert_eq!(
            &m.frame_rgb()[..3],
            &[0, 255, 0],
            "model {model}: PAL_SET uses uploaded ATF"
        );
        assert_eq!(
            &m.frame_rgb()[24..27],
            &[255, 0, 0],
            "model {model}: adjacent tile"
        );
        send(&mut m, 0x16, &[0]);
        run_frames(&mut m);
        assert_eq!(
            &m.frame_rgb()[..3],
            &[255, 0, 0],
            "model {model}: ATTR_SET clears first tile"
        );
        send(&mut m, 0x16, &[44]);
        run_frames(&mut m);
        assert_eq!(
            &m.frame_rgb()[..3],
            &[0, 255, 0],
            "model {model}: ATTR_SET restores first tile"
        );
    }
}
#[test]
fn uploaded_border_composite_and_layers_match_authored_pixels() {
    let mut rgb = vec![0x5a; 256 * 224 * 3];
    let mut ring = vec![0x5a; 256 * 224 * 4];
    let mut overlay = vec![0x5a; 160 * 144 * 4];
    for model in [0, 7, 8] {
        let mut m = machine(model);
        rgb.fill(0x5a);
        unsafe {
            assert!(!rlgbd_sgb_frame_rgb(&mut m, rgb.as_mut_ptr(), rgb.len()));
        }
        assert_eq!(rgb[0], 0x5a);
        if model == 0 {
            continue;
        }
        let mut tiles = [0; 4096];
        for row in tiles[..16].as_chunks_mut::<2>().0 {
            row[0] = 0x80;
        }
        transfer(&mut m, 0x13, 1, &tiles);
        let mut map = [0; 4096];
        for y in 0..28 {
            for x in 0..32 {
                if (x, y) == (6, 5) || !((6..26).contains(&x) && (5..23).contains(&y)) {
                    let i = 2 * (y * 32 + x);
                    map[i..i + 2].copy_from_slice(&[128, 0x10]);
                }
            }
        }
        map[0x800..0x804].copy_from_slice(&[0, 0, 0x1f, 0]);
        transfer(&mut m, 0x14, 0, &map);
        send(&mut m, 0x00, &[0, 0x7c]);
        send(&mut m, 0x17, &[2]);
        run_frames(&mut m);
        let before = (m.frame_hash(), m.frames(), m.now());
        unsafe {
            assert!(!rlgbd_sgb_frame_rgb(
                &mut m,
                rgb.as_mut_ptr(),
                rgb.len() - 1
            ));
            assert!(
                rlgbd_sgb_frame_rgb(&mut m, rgb.as_mut_ptr(), rgb.len()),
                "model {model}: missing border"
            );
            assert_eq!(
                rlgbd_sgb_border_rgba(
                    &mut m,
                    ring.as_mut_ptr(),
                    ring.len(),
                    overlay.as_mut_ptr(),
                    overlay.len()
                ),
                2
            );
        }
        assert_eq!(before, (m.frame_hash(), m.frames(), m.now()));
        assert!(m.frame_rgb().iter().all(|&b| b == 0));
        for (i, pixel) in rgb.as_chunks::<3>().0.iter().enumerate() {
            let (x, y) = (i % 256, i / 256);
            let in_screen = (48..208).contains(&x) && (40..184).contains(&y);
            let border_pixel: &[u8] = if x % 8 == 0 {
                &[255, 0, 0]
            } else {
                &[0, 0, 255]
            };
            let over = x == 48 && (40..48).contains(&y);
            let ring_pixel = &ring[i * 4..i * 4 + 4];
            if in_screen {
                let j = (y - 40) * 160 + x - 48;
                assert_eq!(ring_pixel[3], 0);
                assert_eq!(overlay[j * 4 + 3], if over { 255 } else { 0 });
                if over {
                    assert_eq!(&overlay[j * 4..j * 4 + 3], border_pixel);
                }
                assert_eq!(
                    pixel,
                    if over { border_pixel } else { &[0, 0, 0] },
                    "model {model}: ({x},{y})"
                );
            } else {
                assert_eq!(ring_pixel[3], 255);
                assert_eq!(&ring_pixel[..3], border_pixel);
                assert_eq!(pixel, border_pixel, "model {model}: ({x},{y})");
            }
        }
    }
}

#[test]
fn joyp_reports_each_slot_buttons_and_release() {
    for model in [7, 8] {
        let mut m = machine(model);
        unsafe {
            for (slot, mask) in [
                BTN_A | BTN_RIGHT,
                BTN_B | BTN_LEFT,
                BTN_SELECT | BTN_UP,
                BTN_START | BTN_DOWN,
            ]
            .into_iter()
            .enumerate()
            {
                assert!(rlgbd_set_pad_buttons(
                    &mut m,
                    u32::try_from(slot).unwrap(),
                    mask
                ));
            }
            assert!(!rlgbd_set_pad_buttons(&mut m, 4, BTN_A));
        }
        send(&mut m, 0x11, &[3]);
        m.write(0xff00, 0x30);
        for _ in 0..4 {
            let slot = 0x0f - (m.read(0xff00) & 0x0f);
            m.write(0xff00, 0x20);
            assert_eq!(
                m.read(0xff00) & 0x0f,
                0x0f ^ (1 << slot),
                "model {model}: direction slot {slot}"
            );
            m.write(0xff00, 0x10);
            assert_eq!(
                m.read(0xff00) & 0x0f,
                0x0f ^ (1 << slot),
                "model {model}: slot {slot}"
            );
            unsafe { assert!(rlgbd_set_pad_buttons(&mut m, u32::from(slot), 0)) };
            assert_eq!(m.read(0xff00) & 0x0f, 0x0f);
            m.write(0xff00, 0x30);
            assert_eq!(0x0f - (m.read(0xff00) & 0x0f), (slot + 1) & 3);
        }
    }
    let mut m = machine(0);
    unsafe { assert!(!rlgbd_set_pad_buttons(&mut m, 1, BTN_A)) };
}
#[test]
fn legacy_buttons_mirror_until_a_second_pad_is_supplied() {
    for model in [7, 8] {
        let mut m = machine(model);
        send(&mut m, 0x11, &[1]);
        for (first, second, split) in [(BTN_A, BTN_A, false), (BTN_SELECT, BTN_B, true)] {
            unsafe { rlgbd_set_buttons(&mut m, first) };
            if split {
                unsafe { assert!(rlgbd_set_pad_buttons(&mut m, 1, second)) };
            }
            for _ in 0..2 {
                let slot = 0x0f - (m.read(0xff00) & 0x0f);
                m.write(0xff00, 0x10);
                let mask = if slot == 0 { first } else { second };
                assert_eq!(
                    m.read(0xff00) & 0x0f,
                    0x0f ^ mask,
                    "model {model}: slot {slot}, split {split}"
                );
                m.write(0xff00, 0x30);
            }
        }
    }
}
