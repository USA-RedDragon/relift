use relift_gb_devices::Rlgbd;

fn begin_serial(model: u32, color: bool, double: bool, fast: bool) -> Rlgbd {
    let mut rom = vec![0; 0x8000];
    if color {
        rom[0x143] = 0x80;
    }
    rom[0x150..0x152].copy_from_slice(&[0x10, 0]);
    let mut m = Rlgbd::new(model, &rom).unwrap();
    m.set_ime(false);
    let io = |m: &mut Rlgbd, port, value, dots| {
        assert_eq!(m.begin(), Some(0));
        m.write(port, value);
        m.end(dots);
    };
    if double {
        io(&mut m, 0xFF00, 0x30, 8);
        io(&mut m, 0xFFFF, 0, 8);
        io(&mut m, 0xFF4D, 1, 8);
        let mut regs = m.regs();
        regs.pc = 0x150;
        m.set_regs(&regs);
        assert_eq!(m.begin(), Some(0x10));
        assert!(m.control(0x10).is_some());
        let mut resumed = false;
        for _ in 0..80_000 {
            if let Some(op) = m.begin() {
                assert_eq!(op, 0);
                m.end(2);
                resumed = true;
                break;
            }
        }
        assert!(resumed);
        assert_eq!(m.peek(0xFF4D) & 0x81, 0x80);
    }
    let dots = if double { 4 } else { 8 };
    io(&mut m, 0xFF0F, 0, dots);
    io(&mut m, 0xFF01, 0, dots);
    io(&mut m, 0xFF02, if fast { 0x83 } else { 0x81 }, dots);
    m
}

#[test]
fn internal_serial_interrupt_is_requested_on_the_eighth_shift() {
    for (model, color, double, fast) in [
        (0, false, false, false),
        (4, false, false, false),
        (7, false, false, false),
        (8, false, false, false),
        (2, false, false, false),
        (2, true, false, false),
        (2, true, false, true),
        (2, true, true, false),
        (2, true, true, true),
        (3, true, false, false),
        (3, true, false, true),
        (3, true, true, false),
        (3, true, true, true),
    ] {
        let mut m = begin_serial(model, color, double, fast);
        let mut shifts = 0;
        let mut previous = 0;
        for dot in 0..=(4096 + 512) {
            let sb = m.peek(0xFF01);
            if sb != previous {
                assert_eq!(sb, (previous << 1) | 1, "serial shift at {dot}");
                previous = sb;
                shifts += 1;
            }
            let eighth = shifts == 8;
            assert_eq!(
                m.peek(0xFF0F) & 8 != 0,
                eighth,
                "serial IRQ at shift {shifts}, dot {dot}, model {model}, double={double}, fast={fast}"
            );
            assert_eq!(
                m.peek(0xFF02) & 0x80 == 0,
                eighth,
                "SC busy at shift {shifts}, dot {dot}"
            );
            if eighth {
                break;
            }
            m.advance(1);
        }
        assert_eq!(
            shifts, 8,
            "transfer did not complete: model {model}, double={double}, fast={fast}"
        );
    }
}
