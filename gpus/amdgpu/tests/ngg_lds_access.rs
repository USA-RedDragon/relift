use relift_gpu_amdgpu::{
    Isa,
    cfg::Graph,
    lower::{NggLdsAccess, ngg_lds_payload},
};

#[test]
fn ngg_payload_writer_and_value_survive_two_exchanges() {
    let words = [
        0xbefe0481, 0xbefe04c1, 0x7e1202f2, 0xbefe04bf, 0x34020a82, 0xbf880003, 0xd8340000, 0x501,
        0xbf8c0000, 0xbf8a0000, 0xbefe0487, 0xd8d8000c, 0x02000001, 0xbf8c0000, 0xbf8a0000,
        0x4a040481, 0xd8340000, 0x201, 0xbf8c0000, 0xbf8a0000, 0xd8d80000, 0x03000001, 0xbf8c0000,
        0xbf900009, 0xf8000941, 0, 0xf80008cf, 0x0d0c0b0a, 0xbf810000,
    ];
    let graph = Graph::decode(Isa::Ps5, &words).unwrap();
    for vertices in [0, 3, 7, 33] {
        assert!(ngg_lds_payload(&graph, vertices).is_none());
    }
    let events = ngg_lds_payload(&graph, 6).unwrap();
    assert_eq!(events.len(), 15);
    for lane in 0..3 {
        assert_eq!(
            events[6 + lane as usize],
            NggLdsAccess {
                node: 10,
                lane,
                byte: 12 + lane * 4,
                writer: 6,
                writer_lane: 3 + lane,
                value: 3 + lane,
            }
        );
        assert_eq!(
            events[12 + lane as usize],
            NggLdsAccess {
                node: 17,
                lane,
                byte: lane * 4,
                writer: 14,
                writer_lane: lane,
                value: 4 + lane,
            }
        );
    }
}
