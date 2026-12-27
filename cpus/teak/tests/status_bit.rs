use relift_cpu_teak::lift_words;
#[test]
fn extended_status_bit() {
    for n in 0..32 {
        lift_words(0x100, &[0x0028, n]).unwrap().verify().unwrap();
    }
    for n in [32, 33, 65535] {
        assert!(lift_words(0x100, &[0x0028, n]).is_err(), "index {n}");
    }
}
