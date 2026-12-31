use super::*;
use relift_gpu_amdgpu::lower::fast_body::emit_keyed;

const LOW: u32 = 106;
const HIGH: u32 = 107;
const LOAD: [u32; 3] = [0xf400_1a82, 0xfa00_0020, LG0];
const FORMAT: u32 = 0xe000_0000;
const RAW: u32 = 0xe030_0000;

/// Replace the leader's scalar W load. All four lanes must read 1.0,
/// including when the descriptor drops the trailing raw components.
fn replace(setup: &[u32], op: u32, source: u32) -> Vec<u32> {
    let mut words = body(false);
    let at = words.iter().position(|&w| w == 0xf400_0502).unwrap();
    for branch in &mut words[3..5] {
        *branch = *branch - 1 + setup.len() as u32;
    }
    words.splice(at..at + 4, [op, source << 24 | 0x0003_0c10, VM0]);
    words.splice(at..at, setup.iter().copied());
    words
}

fn check(name: &str, words: &[u32], ranges: Option<u32>, fault: u32, reads: usize) {
    let c = Contract::check(graph(words), tables(0, 1).unwrap()).unwrap();
    for waves in [1, 2] {
        let module = emit_keyed(&c, waves, &USERS, false, None, ranges).expect("checked MUBUF");
        let key = format!("mubuf_{name}{waves}");
        fixture(&key, "reader", &module.reader);
        Case {
            offset: Some((fault, reads)),
            ..Case::default()
        }
        .check(&key, &module);
    }
}

/// RDNA 2 MUBUF op 10 reads the high half of W at byte 22. Reconstruct
/// 1.0 with a shift; a low-half fetch or stale destination changes W.
#[test]
fn unsigned_short() {
    let short = 0xe028_0000;
    let data = 0x8003_0c00;
    let shift = 0x3418_1890;
    prove(&graph(&[short, data, VM0, shift, END])).expect("USHORT retirement");
    assert_eq!(prove(&graph(&[short, data, shift, END])), Err("vmRead"));
    assert_eq!(
        prove(&graph(&[short, data, short, data, END])),
        Err("vmOverwrite")
    );
    assert_eq!(
        prove(&graph(&[short, data | 1 << 23, END])),
        Err("bufferControls")
    );
    let mut words = body(false);
    let at = words.iter().position(|&w| w == 0xf400_0502).unwrap();
    words[at..at + 4].copy_from_slice(&[short | 22, data, VM0, shift]);
    check("ushort", &words, None, 0, 12);
    let indexed = [
        0xbe8d_03ff,
        0x0004_0000,
        0xbe8e_0388,
        0xbe8f_03ff,
        0x0001_4fac,
        0x7e20_0285,
    ];
    let mut index = replace(&indexed, short | 0x2000, 130);
    let at_wait = index.iter().rposition(|&w| w == VM0).unwrap();
    for branch in &mut index[3..5] {
        *branch += 1;
    }
    index.insert(at_wait + 1, shift);
    check("ushort_index", &index, None, 0, 12);
    words[at] = short | 21;
    check("ushort_odd", &words, None, 1 << 20, 8);
}

#[test]
fn checked_mubuf() {
    let low = [0xbeea_0394];
    let high = [0xbeeb_0394];
    for (name, op, src, reads) in [
        ("x", FORMAT, LOW, 12),
        ("xy", 0xe004_0000, HIGH, 12),
        ("xyz", 0xe008_0000, LOW, 12),
        ("xyzw", 0xe00c_0000, HIGH, 12),
        ("raw", RAW, HIGH, 12),
        ("pair", 0xe034_0000, LOW, 16),
        ("triple", 0xe03c_0000, HIGH, 20),
        ("quad", 0xe038_0000, LOW, 20),
    ] {
        let setup = if src == LOW { &low } else { &high };
        let words = replace(setup, op, src);
        check(name, &words, None, 0, reads);
    }
    check("loaded", &replace(&LOAD, FORMAT | 8, LOW), None, 0, 13);
    check("null", &replace(&[], FORMAT | 20, 125), None, 0, 12);
    check("entry", &replace(&[], RAW | 20, LOW), None, 0, 12);
}

/// An OOB3 read at 2^32+4 must not alias byte four. Its zero result is
/// the vector offset of a second load. Also exercise stride and IDXEN.
#[test]
fn combined_address() {
    let carry = [
        0xbeeb_03ff,
        0xffff_fffc,
        RAW | 8,
        0x6b03_1000,
        VM0,
        0xbeea_0394,
    ];
    let words = replace(&carry, FORMAT | 0x1000, LOW);
    check("carry", &words, None, 0, 12);
    let both = [
        0xbe8d_03ff,
        0x0008_0000,
        0xbe8e_0384,
        0xbe8f_03ff,
        0x0001_4fac,
        0x7e20_0281,
        0x7e22_0284,
        0xbeeb_0388,
    ];
    let words = replace(&both, 0xe008_3000, HIGH);
    check("both", &words, None, 0, 12);
    let words = replace(&both, RAW | 0x2004, HIGH);
    check("index", &words, None, 0, 12);
}

#[test]
fn boundaries() {
    let top = [
        0xbe8c_03ff,
        0xffff_fffc,
        0xbe8d_03ff,
        0x0004_ffff,
        0xbe8e_0381,
        0xbe8f_03ff,
        0x0001_4fac,
        0xbeeb_0384,
    ];
    let last = replace(&[0xbeea_039c], FORMAT, LOW);
    check("last", &last, Some(2), 0, 12);
    let denied = replace(&[0xbe8e_03a8, 0xbeeb_03a0], RAW, HIGH);
    check("denied", &denied, Some(2), 1 << 23, 8);
    let wrap = replace(&top, FORMAT, HIGH);
    check("wrap", &wrap, None, 1 << 22, 8);
    let unaligned = replace(&[0xbeea_0392], RAW, LOW);
    check("align", &unaligned, None, 1 << 20, 8);
}

/// Both workers reach the same read. Only the second worker's s3 sets
/// the wave-index bit. A shared or stale VCC would change the fault owner.
#[test]
fn independent_waves() {
    let mut words = body(false);
    words.splice(
        3..3,
        [
            0xbeea_0303,
            0xbe8c_0304,
            0xbe8d_03ff,
            0x0004_0000,
            0xbe8e_0388,
            0xbe8f_03ff,
            0x0001_4fac,
            FORMAT,
            0x6a03_1000,
            VM0,
        ],
    );
    let c = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
    let module = emit(&c, 2, &USERS, false).unwrap();
    fixture("mubuf_peer2", "reader", &module.reader);
    Case {
        offset: Some((0, 13)),
        peer_denied: true,
        ..Case::default()
    }
    .check("mubuf_peer2", &module);
}

#[test]
fn refusal_edges() {
    for op in [RAW, FORMAT] {
        let pending = replace(&LOAD[..2], op, LOW);
        assert_eq!(prove(&graph(&pending)), Err("scalarRead"));
        for (src, why) in [(20, "FAST user capacity"), (124, "FAST entry M0")] {
            let words = replace(&[], op, src);
            let c = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
            assert_eq!(emit(&c, 1, &USERS, false).unwrap_err(), why);
        }
        let words = replace(&[], op, 126);
        let c = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
        let err = emit(&c, 1, &USERS, false).unwrap_err();
        assert!(err.contains("FAST MUBUF scalar offset"), "{err}");
    }
    let store = replace(&[], 0xe070_0000, LOW);
    let error = Contract::check(graph(&store), tables(0, 1).unwrap()).unwrap_err();
    assert_eq!(error, "FAST store");
}
