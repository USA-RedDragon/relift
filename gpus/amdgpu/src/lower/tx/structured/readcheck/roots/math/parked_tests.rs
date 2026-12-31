use super::super::{Proof, decode, prove};
use super::{Graph, Options, Plan, Res};
use crate::Isa;
use crate::lower::Stage;

const WRITE: u32 = 0xd761_0018;
const READ: u32 = 0xd760_0002;
const LO: u32 = 0x10000;
const SLOT: u32 = 0x10118;

fn trace(body: &[u32], wide: bool) -> Res<Vec<[u32; 2]>> {
    let mut options = Options::graphics(Stage::Pixel, 6, 0x302);
    options.wave64 = wide;
    let words = [body, &[0xf400_0201, 0xfa00_0000, 0xbf8c_c07f, 0xbf81_0000]].concat();
    let graph = Graph::decode(Isa::Ps5, &words).unwrap();
    let mut proof = Proof {
        math: false,
        recipes: Vec::new(),
        buffers: Vec::new(),
        on_demand: false,
        sites: Vec::new(),
        reads: vec![None; graph.nodes.len()],
        cutoff: None,
        runs: None,
    };
    for (n, node) in graph.nodes.iter().enumerate() {
        if node.inst.encoding().name == "ENC_SMEM" {
            let (dst, site) = decode(&node.inst)?;
            proof.reads[n] = Some((proof.sites.len() as u32, dst));
            proof.sites.push(site);
        }
    }
    let mut plan = Plan::default();
    prove(&graph, &options, &mut proof, Some(&mut plan))?;
    let pair = plan.sites.last().unwrap()[3];
    Ok([pair & 65535, pair >> 16]
        .map(|id| plan.rows[id as usize - 1])
        .to_vec())
}

#[test]
fn parked_pointer_halves() {
    for wide in [false, true] {
        let half = [WRITE, LO, 0xbe80_0304, READ, SLOT];
        assert_eq!(
            trace(&half, wide).expect("parked pointer half"),
            [[0, 0], [0, 3]]
        );
        let both = [WRITE, LO, WRITE, LO + 513, READ + 1, SLOT + 512, READ, SLOT];
        assert_eq!(trace(&both, wide).unwrap(), [[0, 0], [0, 1]]);
        let prior = [
            0xf404_0100,
            0xfa00_0000,
            0xbf8c_c07f,
            WRITE,
            LO + 5,
            READ,
            SLOT,
        ];
        assert_eq!(trace(&prior, wide).unwrap(), [[1, 65536], [0, 3]]);
    }
}

fn reject(body: &[u32], reason: &str) {
    let error = trace(body, false).unwrap_err();
    assert!(error.to_string().contains(reason), "{reason}: {error}");
}

#[test]
fn parked_paths() {
    let inline = [WRITE, LO + 132, READ, SLOT];
    let literal = [WRITE, LO + 255, 4, READ, SLOT];
    for words in [inline.as_slice(), literal.as_slice()] {
        assert_eq!(trace(words, false).unwrap(), [[2, 4], [0, 3]]);
    }
    let mut arms = [0xbf84_0003, WRITE, LO, 0xbf82_0002, WRITE, LO, READ, SLOT];
    assert_eq!(trace(&arms, false).unwrap(), [[0, 0], [0, 3]]);
    arms[5] += 1;
    reject(&arms, "lane join");
    reject(&[0xbf84_0002, WRITE, LO, READ, SLOT], "lane missing");
    reject(&[READ, SLOT, WRITE, LO, 0xbf84_fffb], "lane missing");
    let stable = [WRITE, LO, READ, SLOT, 0xbf84_fffd];
    assert_eq!(trace(&stable, false).unwrap(), [[0, 0], [0, 3]]);
    let carried = [WRITE, LO, READ, SLOT, WRITE, LO + 1, 0xbf84_fffb];
    reject(&carried, "lane recurrence");
}

#[test]
fn parked_vcc_low_keeps_only_scalar_high() {
    let mut body = [
        0xf404_1a80,
        0xfa00_0000,
        0xbf8c_c07f,
        0xbf80_0000,
        0xbeea_0304,
        0xbe85_036a,
        WRITE,
        LO + 5,
        0xbe85_0380,
        READ,
        SLOT,
        0xbe83_036b,
    ];
    assert_eq!(trace(&body, true).unwrap(), [[0, 4], [1, 1 << 16]]);
    body[3] = 0x7c02_04f2;
    let error = trace(&body, true).unwrap_err();
    assert!(error.to_string().contains("wave writer"), "{error}");
}

#[test]
fn parked_alias_and_selector() {
    reject(&[WRITE, LO, 0x7e30_0200, READ, SLOT], "vector alias");
    reject(&[WRITE, LO, 0x7e32_0318, READ, SLOT], "vector alias");
    reject(&[WRITE + 1, LO, READ, SLOT], "lane missing");
    reject(&[WRITE, LO + 512, READ, SLOT], "lane missing");
    reject(&[WRITE, 0, READ, SLOT], "dynamic index");
    reject(&[WRITE, LO, READ, 0x118], "dynamic index");
    reject(&[WRITE, LO, WRITE, 0, READ, SLOT], "dynamic index");
    for other in [
        [WRITE + 1, 0],
        [READ + 8, 0x119],
        [READ + 8, 0x118],
        [WRITE + 1, LO + 106],
    ] {
        let words = [&[WRITE, LO][..], &other, &[READ, SLOT]].concat();
        let rows = trace(&words, false).expect("unrelated lane access");
        assert_eq!(rows, [[0, 0], [0, 3]]);
    }
    let high = [WRITE, LO + 0x4000, READ, SLOT + 0x4000];
    reject(&high, "lane range");
    assert_eq!(trace(&high, true).unwrap(), [[0, 0], [0, 3]]);
    reject(&[WRITE, LO + 0x4000, READ, SLOT], "lane range");
}
