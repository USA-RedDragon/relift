use relift_gb_devices::{Rlgbd, rlgbd_dot_hz, rlgbd_set_sgb_pal, rlgbd_sgb_pal};

#[test]
fn sgb_device_uses_model_and_region_clock() {
    let rom = vec![0; 0x8000];
    for (model, ntsc, pal) in [
        (0, 4_194_304, 4_194_304),
        (7, 21_477_270 / 5, 21_281_370 / 5),
        (8, 4_194_304, 4_194_304),
    ] {
        let mut m = Rlgbd::new(model, &rom).unwrap();
        let now = m.now();
        unsafe {
            assert!(!rlgbd_sgb_pal(&mut m));
            assert_eq!(rlgbd_dot_hz(&mut m), ntsc, "model {model}: NTSC");
            rlgbd_set_sgb_pal(&mut m, true);
            assert!(rlgbd_sgb_pal(&mut m));
            assert_eq!(rlgbd_dot_hz(&mut m), pal, "model {model}: PAL");
            rlgbd_set_sgb_pal(&mut m, false);
            assert_eq!(rlgbd_dot_hz(&mut m), ntsc, "model {model}: restored NTSC");
        }
        assert_eq!(m.now(), now);
    }
}
