use relift_ir::AddrClass::{Device, Memory};
use relift_supervision_analyze::io_map;

#[test]
fn vram_stores_reach_the_scanner_before_mutating_memory() {
    let map = io_map();
    for addr in 0x4000..=0x5fff {
        assert_eq!(map.class_of(addr, false), Memory);
        assert_eq!(map.class_of(addr, true), Device);
    }
    assert_eq!(map.class_of(0x1fff, true), Memory);
}
