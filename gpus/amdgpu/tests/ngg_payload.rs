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
fn ngg_cull_launch_payload_precedence() {
    use relift_gpu_amdgpu::lower::analyze_ngg_triangle;
    assert_eq!(
        analyze_ngg_triangle(&graph(&exchange()), Ok(())),
        "NGG LDS single triangle payload unproved"
    );
    let mut words = scheduled(&[0xd765000a, 0x000100c1, 0xd766000a, 0x000214c1]);
    assert_eq!(
        analyze_ngg_triangle(&graph(&words), Ok(())),
        "NGG LDS launch unproved; wave-zero v5 broadcast"
    );
    words[1] = 0xbefe0481;
    assert_eq!(
        analyze_ngg_triangle(&graph(&words), Ok(())),
        "NGG LDS v5 lane order unproved"
    );
    words[10] = 0x101;
    assert_eq!(
        analyze_ngg_triangle(&graph(&words), Ok(())),
        "NGG LDS draw witness required; cull predicate unproved"
    );
    words[10] = 0x601;
    assert_eq!(
        analyze_ngg_triangle(&graph(&words), Err("header".into())),
        PAYLOAD
    );
    words[12] = 0xbf800000;
    assert_eq!(
        analyze_ngg_triangle(&graph(&words), Err("header".into())),
        "NGG LDS/repack unproved"
    );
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

fn guarded_broadcast() -> Vec<u32> {
    vec![
        0xbfa00001, 0xbefe04c1, 0xbe900408, 0xbe92030a, 0x9394ff03, 0x00040018, 0xbf850005,
        0xbefe0481, 0x7e020280, WRITE, 0x501, 0xbefe04c1, WAIT, FENCE, 0x7e060280, 0xf4080402,
        0xfa000010, 0x87158103, READ, 0x02000003, WAIT, 0x7e140502,
    ]
}

#[test]
fn ngg_payload_single_word() {
    let g = graph(&guarded_broadcast());
    let program: Vec<_> = g.nodes.iter().map(|n| n.inst).collect();
    use relift_gpu_amdgpu::lower::{Options, Stage, lower_ngg_window};
    let err = lower_ngg_window(&program, &Options::graphics(Stage::Geometry, 4, 0)).unwrap_err();
    assert!(err.to_string().contains(LAUNCH), "{err}");
    assert_eq!(analyze_ngg_paths(&g, 0), LAUNCH);
    let events = relift_gpu_amdgpu::lower::ngg_lds_payload(&g, 6).unwrap();
    assert_eq!(events.len(), 33);
    for (lane, load) in events[1..].iter().enumerate() {
        assert_eq!(load.lane as usize, lane);
        assert_eq!(
            (load.writer, load.writer_lane, load.byte, load.value),
            (8, 0, 0, 0)
        );
    }
}

#[test]
fn ngg_payload_single_word_scalar_copies() {
    for moves in [[0xbe900408, 0xbe92040a], [0xbe900308, 0xbe910309]] {
        let mut words = guarded_broadcast();
        words[2..4].copy_from_slice(&moves);
        words[7] = 0xbefe0484;
        let events = relift_gpu_amdgpu::lower::ngg_lds_payload(&graph(&words), 3).unwrap();
        assert_eq!(events.len(), 33);
        assert!(events.iter().all(|e| e.writer_lane == 2 && e.value == 2));
    }
}

#[test]
fn ngg_payload_single_word_misses() {
    for (at, value, stop) in [
        (12, 0xbf800000, "NGG LDS/repack unproved"),
        (20, 0xbf800000, "NGG LDS/repack unproved"),
        (2, 0xbe820408, PAYLOAD),
        (2, 0xbeea0408, PAYLOAD),
        (17, 0x87158110, PAYLOAD),
        (17, 0x877e8103, PAYLOAD),
        (4, 0x9394ff04, PAYLOAD),
        (5, 0x00040010, PAYLOAD),
        (6, 0xbf840005, PAYLOAD),
        (7, THREE, PAYLOAD),
        (10, 0x601, PAYLOAD),
        (13, 0xbf800000, "NGG LDS/repack unproved"),
        (14, 0x7e060284, PAYLOAD),
        (18, READ | 4, PAYLOAD),
    ] {
        let mut words = guarded_broadcast();
        words[at] = value;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), stop, "{at}");
    }
}

#[test]
fn ngg_payload_and_destination() {
    let mut words = guarded_broadcast();
    words[17] = 0x876b8103;
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    for op in [0x876c8103, 0x877c8103, 0x877d8103, 0x877e8103] {
        words[17] = op;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    }
    let mut words = guarded_broadcast();
    words.insert(6, 0x876b8103);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
}

#[test]
fn ngg_payload_vcc_dependencies() {
    let mut words = guarded_broadcast();
    words[17] = 0x876b8103;
    words.insert(18, 0x8715816a);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    words.insert(19, 0xbf800000);
    for op in [
        0x8715816b, 0x871581fb, 0x02140f02, 0x50140f02, 0xbf860001, 0xbf870001,
    ] {
        words[18] = op;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), "NGG LDS VCC unproved");
    }
}

#[test]
fn ngg_payload_bfe_destination() {
    let mut words = guarded_broadcast();
    for op in [0x93eaff03, 0x93ebff03] {
        words[4] = op;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    }
    for op in [0x93ecff03, 0x93fcff03, 0x93fdff03] {
        words[4] = op;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    }
    words[4] = 0x93eaff03;
    words[17] = 0x8715816a;
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), "NGG LDS VCC unproved");
}

#[test]
fn ngg_payload_bitcmp() {
    let mut words = guarded_broadcast();
    words[17] = 0xbf0d0c08;
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    for op in [0xbf0d0c10, 0xbf0d1008] {
        words[17] = op;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    }
    let mut words = guarded_broadcast();
    words.insert(6, 0xbf0d0c08);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
}

#[test]
fn ngg_payload_pending_loads() {
    let mut words = guarded_broadcast();
    words.splice(17..17, [0xf4080602, 0xfa000010]);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    for (at, value) in [
        (17, 0xf4080402),
        (17, 0xf4080608),
        (18, 0x20000010),
        (19, 0x87158110),
        (19, 0x87158118),
    ] {
        let mut bad = words.clone();
        bad[at] = value;
        assert_eq!(analyze_ngg_paths(&graph(&bad), 0), PAYLOAD);
    }
    words.insert(17, WAIT);
    words[20] = 0x87158110;
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
}

fn scheduled(after: &[u32]) -> Vec<u32> {
    let mut words = guarded_broadcast();
    words.splice(20..20, after.iter().copied());
    words.splice(18..18, [0x90168103, 0xbf088016]);
    words
}

#[test]
fn ngg_payload_scheduled() {
    let mut words = scheduled(&[
        0xd765000a, 0x000100c1, 0xd766000a, 0x000214c1, 0xd746000b, 0x0429050a,
    ]);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    let loads = relift_gpu_amdgpu::lower::ngg_lds_payload(&graph(&words), 3).unwrap();
    assert_eq!(loads.len(), 33);
    assert!(loads.iter().all(|e| e.writer_lane == 0 && e.value == 0));
    let mut vector_only = words.clone();
    vector_only.drain(18..20);
    assert_eq!(analyze_ngg_paths(&graph(&vector_only), 0), LAUNCH);
    words[18..26].rotate_left(2);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), LAUNCH);
    assert_eq!(analyze_ngg_paths(&graph(&scheduled(&[])), 0), LAUNCH);
}

#[test]
fn ngg_payload_scheduled_scalar_dependencies() {
    for (at, op) in [
        (18, 0x90168110),
        (18, 0x90161003),
        (18, 0x90108103),
        (18, 0x907e8103),
        (19, 0xbf088010),
        (19, 0xbf081016),
    ] {
        let mut words = scheduled(&[]);
        words[at] = op;
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    }
    for op in [0x90168103, 0xbf088016] {
        let mut words = guarded_broadcast();
        words.insert(6, op);
        assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    }
    let mut words = scheduled(&[]);
    words[18] = 0x906b8103;
    words[19] = 0xbf08806b;
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), "NGG LDS VCC unproved");
}

#[test]
fn ngg_payload_scheduled_vector_dependencies() {
    for pair in [
        [0xd7660002, 0x000214c1],
        [0xd766000a, 0x00021502],
        [0xd766000a, 0x000204c1],
        [0xd746000b, 0x0409050a],
        [0xd766000a, 0x00021410],
        [0xd766010a, 0x000214c1],
        [0xd766000a, 0x000614c1],
        [0xd746000b, 0x8429050a],
    ] {
        assert_eq!(analyze_ngg_paths(&graph(&scheduled(&pair)), 0), PAYLOAD);
    }
    let mut words = scheduled(&[0xd7660003, 0x000214c1]);
    words.splice(25..25, [READ, 0x02000003, WAIT]);
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), PAYLOAD);
    let mut words = scheduled(&[0xd766000a, 0x0002146b]);
    words[17] = 0x876b8103;
    assert_eq!(analyze_ngg_paths(&graph(&words), 0), "NGG LDS VCC unproved");
}

fn scc_publication_stop(words: &[u32]) -> String {
    use relift_gpu_amdgpu::lower::{Options, Stage, lower_ngg_window};
    let g = graph(words);
    let program: Vec<_> = g.nodes.iter().map(|n| n.inst).collect();
    lower_ngg_window(&program, &Options::graphics(Stage::Geometry, 4, 0))
        .unwrap_err()
        .to_string()
}

#[test]
fn ngg_scc_publication_symbolic() {
    let mut words = guarded_broadcast();
    for offset in [0, 4, 508] {
        words[9] = WRITE | offset;
        words[18] = READ | offset;
        let stop = scc_publication_stop(&words);
        assert!(stop.contains("wave-zero v5 broadcast"), "{stop}");
        assert!(stop.contains(LAUNCH));
    }
}

#[test]
fn ngg_scc_publication_misses() {
    for (at, value) in [
        (1, 0xbefe0481),
        (4, 0x9394ff04),
        (5, 0x00040010),
        (6, 0xbf850004),
        (6, 0xbf850006),
        (7, 0xbefe0482),
        (8, 0x7e0a0280),
        (9, WRITE | 512),
        (10, 0x101),
        (11, 0xbefe0481),
        (12, WAIT | 0x100),
        (13, 0xbf800000),
        (14, 0x7e060301),
        (18, READ | 4),
        (20, WAIT | 0x100),
    ] {
        let mut words = guarded_broadcast();
        words[at] = value;
        let stop = scc_publication_stop(&words);
        assert!(!stop.contains("wave-zero v5 broadcast"), "{at}: {stop}");
    }
}
