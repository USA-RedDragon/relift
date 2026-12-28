use relift_gb_devices::{FRAME_DOTS, Rlgbd};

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
