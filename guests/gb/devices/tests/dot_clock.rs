use relift_gb_devices::{Rlgbd, rlgbd_dot_hz};

#[test]
fn cgb_native_dot_clock_does_not_follow_cpu_speed() {
    for model in [1, 2, 3, 9] {
        let mut rom = vec![0; 0x8000];
        rom[0x143] = 0xC0;
        rom[0x150..0x152].copy_from_slice(&[0x10, 0]);
        let mut m = Rlgbd::new(model, &rom).unwrap();
        m.set_ime(false);
        assert_eq!(m.peek(0xFF4D) & 0x81, 0);
        assert_eq!(unsafe { rlgbd_dot_hz(&mut m) }, 4_194_304);
        for (port, value) in [(0xFF00, 0x30), (0xFFFF, 0), (0xFF4D, 1)] {
            assert_eq!(m.begin(), Some(0));
            m.write(port, value);
            m.end(8);
        }
        let mut regs = m.regs();
        regs.pc = 0x150;
        m.set_regs(&regs);
        assert_eq!(m.begin(), Some(0x10));
        assert!(m.control(0x10).is_some());
        let resume = (0..80_000).find_map(|_| m.begin());
        assert_eq!(resume, Some(0));
        m.end(2);
        assert_eq!(m.peek(0xFF4D) & 0x81, 0x80);
        assert_eq!(unsafe { rlgbd_dot_hz(&mut m) }, 4_194_304);
    }
}
