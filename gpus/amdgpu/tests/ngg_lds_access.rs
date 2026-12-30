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

#[test]
fn ngg_scc_publication_provenance() {
    use relift_gpu_amdgpu::lower::{NggLdsBroadcast, ngg_lds_broadcast};
    let words = [
        0xbefe04c1, 0x93eaff03, 0x00040018, 0xbf850005, 0xbefe0481, 0x7e100280, 0xd834001c, 0x508,
        0xbefe04c1, 0xbf8cc07f, 0xbf8a0000, 0x7e140280, 0xd765000b, 0x000100c1, 0xd8d8001c,
        0x1700000a, 0xd766000b, 0x000216c1, 0xbf8c0000, 0xbf900009, 0xf8000941, 0, 0xf80008cf,
        0x0d0c0b0a, 0xbf810000,
    ];
    let prove = |body: &[u32]| ngg_lds_broadcast(&Graph::decode(Isa::Ps5, body).unwrap());
    assert_eq!(
        prove(&words),
        Some(NggLdsBroadcast {
            writer: 5,
            reader: 11,
            byte: 28,
            destination: 23,
        })
    );
    for (at, value) in [
        (0, 0xbf800000),
        (1, 0x93eaff04),
        (3, 0xbf840005),
        (4, 0xbefe0483),
        (5, 0x7e0a0280),
        (6, 0xd836001c),
        (7, 0x808),
        (8, 0xbefe0481),
        (11, 0x7e140308),
        (12, 0xd765000a),
        (14, 0xd8d80020),
        (16, 0xd7660017),
        (18, 0xbf8c0100),
    ] {
        let mut bad = words;
        bad[at] = value;
        assert_eq!(prove(&bad), None, "{at}");
    }
}
