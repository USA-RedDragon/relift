use relift_gpu_amdgpu::{Isa, cfg::Graph, lower::analyze_ngg_paths};

const WRITE: u32 = 0xd8340000;
const READ: u32 = 0xd8d80000;
const FENCE: u32 = 0xbf8a0000;
const WAIT: u32 = 0xbf8c0000;
const SIX: u32 = 0xbefe04bf;
const THREE: u32 = 0xbefe0487;
const ADDRESS: u32 = 0x34020a82;
const PAYLOAD: &str = "NGG LDS payload unproved";
const LAUNCH: &str = "NGG LDS launch unproved";

fn graph(body: &[u32]) -> Graph {
    let mut words = body.to_vec();
    words.extend([
        0xbf900009, 0xf8000941, 0, 0xf80008cf, 0x0d0c0b0a, 0xbf810000,
    ]);
    Graph::decode(Isa::Ps5, &words).unwrap()
}

fn exchange() -> Vec<u32> {
    vec![
        SIX,
        ADDRESS,
        WRITE,
        0x501,
        WAIT,
        FENCE,
        THREE,
        READ | 12,
        0x02000001,
        WAIT,
    ]
}

#[test]
fn ngg_payload_cross_lane() {
    assert_eq!(analyze_ngg_paths(&graph(&exchange()), 0), LAUNCH);
}
#[test]
fn ngg_payload_refuses_undefined_or_aliased_data() {
    for (at, value) in [
        (0, THREE),
        (1, 0x7e020280),
        (1, 0x34020a81),
        (1, 0x34020a87),
        (3, 0x601),
        (3, 0x502),
        (7, READ | 16),
        (7, READ | 13),
        (8, 0x02000004),
    ] {
        let mut words = exchange();
        words[at] = value;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD, "{at}");
    }
    for insert in [vec![WRITE, 0x501, WAIT], vec![0xbefe0480], vec![0xbf890003]] {
        let mut words = exchange();
        words.splice(2..2, insert);
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    }
}
