use super::catalog_inputs;

#[test]
fn center_pair_reuses_i_only_at_its_final_read() {
    for users in [0, 4] {
        let words = [
            0xbefc_0300 | users,
            0xc800_0200,
            0xc801_0201,
            0xf800_1801,
            0,
            0xbf81_0000,
        ];
        let launch = |p: &[u32]| catalog_inputs(p, 1, [2, 2, users, 0xc0000, 1 << 24, 1]);
        let c = launch(&words).expect("final center I read");
        let key = c.entries.keys().next().unwrap();
        assert_eq!(key.requirements, 256 | 128);
        assert_eq!(key.inputs, 2);
        let mut later = words.to_vec();
        later.splice(3..3, [0xc808_0100, 0xc809_0101]);
        assert!(launch(&later).is_err());
        let mut before = words.to_vec();
        before.splice(1..1, [0xc808_0100, 0xc809_0101]);
        assert!(launch(&before).is_ok());
        let mut clobber_j = words;
        clobber_j[1] |= 1 << 18;
        clobber_j[2] |= 1 << 18;
        clobber_j[4] = 1;
        assert!(launch(&clobber_j).is_err());
        for (index, value) in [(2, 0xc801_0101), (4, 1)] {
            let mut bad = words;
            bad[index] = value;
            assert!(launch(&bad).is_err());
        }
    }
}
