use relift_gpu_amdgpu::{Decode, Isa, cfg::Layout};

#[test]
fn checked_targets_use_next_word_and_instruction_boundaries() {
    let program = Isa::Ps5
        .decode_all(&[0xbf820002, 0x7e0002ff, 0, 0xbf82fffc, 0xbf820000])
        .unwrap();
    let map = Layout::new(&program).unwrap();
    assert_eq!(map.target(0), Some(2));
    assert_eq!(map.target(2), Some(0));
    assert_eq!(map.target(3), Some(program.len()));
    assert_eq!(map.target(1), None);
    assert_eq!(map.target(program.len()), None);
    for displacement in [1, 5, 0xffff, 0xfffe, 0x8000, 0x7fff] {
        let mut p = program.clone();
        p[0] = Isa::Ps5.decode(&[0xbf820000 | displacement]).unwrap();
        let target = Layout::new(&p).unwrap().target(0);
        assert_eq!(target, (displacement == 0xffff).then_some(0));
    }
}
