use relift_gb_devices::{
    FRAME_DOTS, Rlgbd, rlgbd_audio_enable, rlgbd_audio_take, rlgbd_dot_hz, rlgbd_set_sgb_pal,
    rlgbd_sgb_pal,
};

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
#[test]
fn external_pcm_cadence_matches_the_frame_pacing_clock() {
    let rom = vec![0; 0x8000];
    for (model, pal) in [(7, false), (7, true), (8, false), (8, true)] {
        let mut m = Rlgbd::new(model, &rom).unwrap();
        let hz = unsafe {
            rlgbd_set_sgb_pal(&mut m, pal);
            rlgbd_audio_enable(&mut m, 1);
            rlgbd_dot_hz(&mut m)
        };
        let mut pcm = [0.0; 2 * 1024];
        let mut drain =
            |m: &mut Rlgbd| unsafe { rlgbd_audio_take(m, pcm.as_mut_ptr(), pcm.len() / 2) };
        for _ in 0..2 {
            m.advance(FRAME_DOTS);
            drain(&mut m);
        }
        let start = m.now();
        let mut samples = 0;
        for _ in 0..60 {
            m.advance(FRAME_DOTS);
            let n = drain(&mut m);
            assert!(n < 1024, "measurement must drain all the queued PCM");
            samples += u64::try_from(n).unwrap();
        }
        assert_eq!(m.now() - start, 60 * FRAME_DOTS);
        let expected = (m.now() - start) * 44_100 / u64::from(hz);
        assert!(
            samples.abs_diff(expected) <= 1,
            "model {model}, PAL {pal}: PCM {samples}, clock predicts {expected}"
        );
    }
}
