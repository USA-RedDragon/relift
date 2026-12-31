use super::super::{Stage, checkedimage};
use super::{Graph, Isa, Options, Proof, Res, coverage, roots, stop};

const WAIT: u32 = 0xbf8c_c07f;
const END: u32 = 0xbf81_0000;
const VCC: u32 = 0xf404_1a80;
const VIA: u32 = 0xf400_0235;
const HIGH: u32 = 0xd600_0004;
const DIRECT: u32 = 0xfa00_0000;

fn graph(load: u32, writer: u32, read: u32, offset: u32) -> Graph {
    Graph::decode(
        Isa::Ps5,
        &[load, DIRECT, WAIT, writer, read, offset, WAIT, END],
    )
    .unwrap()
}

fn launch(wide: bool) -> Options {
    let mut options = Options::graphics(Stage::Pixel, 6, 0x302);
    options.wave64 = wide;
    options
}

fn trace(graph: &Graph, wide: bool) -> Res<super::CheckedRead> {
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
    for n in [0, 3] {
        let (dst, site) = roots::decode(&graph.nodes[n].inst)?;
        proof.reads[n] = Some((proof.sites.len() as u32, dst));
        proof.sites.push(site);
    }
    roots::prove(graph, &launch(wide), &mut proof, None)?;
    Ok(proof.recipes[1])
}

#[test]
fn unrelated_writes_preserve_pointer_not_mask_authority() {
    for (word, wide, reason) in [
        (0xbe90_0a08, true, "checked WQM source or destination"),
        (0xbe90_0908, false, "checked WQM source or destination"),
        (0xbefe_0480, true, "checked EXEC source"),
        (0xbefe_0380, false, "checked EXEC source"),
        (0xbefe_097e, true, "checked WQM width"),
        (0xbefe_047e, false, "checked EXEC width"),
        (0xbeeb_037e, false, "checked EXEC destination"),
        (0x7ed4_0502, true, "checked image peer or coverage effect"),
    ] {
        let g = graph(0xf404_0300, word, 0xf400_0206, DIRECT);
        let read = trace(&g, wide).expect("unrelated mask killed pointer");
        assert_eq!(read.source, Some((1, 0)));
        assert_eq!(
            checkedimage::prove(&g, &launch(wide), &[], true, false, None).err(),
            Some(stop(reason))
        );
        let mut plan = roots::math::Plan::default();
        assert_eq!(
            checkedimage::prove(&g, &launch(wide), &[], true, false, Some(&mut plan)).err(),
            Some(stop(reason))
        );
    }
}

#[test]
fn image_checks_mask_only_after_pointer() {
    let options = launch(true);
    let check = |writer| {
        let graph = graph(0xf404_0300, writer, 0xf400_0206, DIRECT);
        checkedimage::prove(&graph, &options, &[], true, false, None).err()
    };
    assert_eq!(
        check(0xbe8c_0a7e),
        Some(stop("checked base computed or split"))
    );
    let unrelated = graph(0xf404_0300, 0xbe90_0a7e, 0xf400_0206, DIRECT);
    assert_eq!(trace(&unrelated, true).unwrap().source, Some((1, 0)));
    let refusal = Some(stop("checked WQM source or destination"));
    assert_eq!(coverage::check_masks(&unrelated, true).err(), refusal);
    assert_eq!(check(0xbe90_0a7e), refusal);
}

#[test]
fn mask_or_lane_cannot_supply_a_base() {
    for (load, writer, read) in [
        (VCC, 0xbeea_0a7e, VIA),
        (VCC, 0x7ed4_0502, VIA),
        (0xf404_0300, 0xbe8c_0a7e, 0xf400_0206),
        (0xf404_0300, 0xbe8c_047e, 0xf400_0206),
        (0xf404_0300, 0x7e1a_0502, 0xf400_0206),
    ] {
        let g = graph(load, writer, read, DIRECT);
        assert_eq!(trace(&g, true), Err(stop("checked base computed or split")));
    }
}

#[test]
fn vcc_alias_invalidates_high_offset_only_in_wave64() {
    for writer in [0xbeea_097e, 0x7ed4_0502] {
        let g = graph(VCC, writer, 0xf400_0200, HIGH);
        assert_eq!(trace(&g, false).unwrap().delta, Some((1, 1)));
        assert_eq!(
            trace(&g, true),
            Err(stop("checked offset computed or split")),
            "stale VCC high offset"
        );
    }
}

#[test]
fn decoded_writes_include_scc_and_fail_closed() {
    for (word, mask, scc) in [
        (0xbe90_0a08, 3 << 16, true),
        (0xbe90_0908, 1 << 16, true),
        (0xbefe_0480, 3 << 126, false),
        (0xbefe_0380, 1 << 126, false),
        (0x7ed4_0502, 1 << 106, false),
        (0xbe91_0a08, u128::MAX, true),
    ] {
        let g = graph(VCC, word, VIA, DIRECT);
        assert_eq!(coverage::mask_writes(&g.nodes[2].inst), (mask, scc));
    }
}
