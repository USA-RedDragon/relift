use super::super::{OrdinaryLaunch, ordinary_launch};
use relift_gpu_amdgpu::cfg::Graph;
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;

/// Apply the same launch policy as the graphics catalog before discarding
/// a system-debug edge. A fragment or a partial entry is not sufficient.
pub(super) fn decode(
    words: &[u32],
    rsrc1: u32,
    rsrc2: u32,
) -> Result<OrdinaryGraph<'_>, &'static str> {
    ordinary_launch(rsrc1, rsrc2)?;
    let graph = Graph::decode(OrdinaryLaunch, words).map_err(|_| "FAST ordinary graph")?;
    OrdinaryGraph::compare(words, &graph)
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_gpu_amdgpu::Isa;
    use relift_gpu_amdgpu::cfg::Flow;
    use relift_gpu_amdgpu::lower::{NggMaskInput, ngg_wave64_masks};

    const END: u32 = 0xbf810000;
    const DEBUG: u32 = 0xbf970003;
    const PREFETCH: u32 = 0xbfa00001;
    const NOP: u32 = 0xbf800000;

    #[test]
    fn ordinary_edges_keep_both_paths_and_skip_only_debug() {
        let words = [DEBUG, 0xbf850001, PREFETCH, END, 0xbf920000];
        assert!(Graph::decode(Isa::Ps5, &words).is_err());
        let proof = decode(&words, 0, 0).unwrap();
        assert_eq!(proof.original(), words);
        assert_eq!(proof.map(), [0, 1, 2, 3]);
        assert_eq!(proof.normalized(), [NOP, words[1], NOP, END, words[4]]);
        for (scc, path) in [(false, &[0, 1, 2, 3][..]), (true, &[0, 1, 3][..])] {
            let state = ngg_wave64_masks(
                proof.normalized(),
                NggMaskInput {
                    wave_index: 0,
                    wave_count: 1,
                    start: 0,
                    end: 3,
                    exec: 0xaaaa,
                    scc: Some(scc),
                    vectors: &[(2, [37; 64])],
                    scalars: &[(3, 19), (106, 1), (107, 2)],
                    broadcast: None,
                },
            )
            .unwrap();
            assert_eq!(state.path(), path);
            assert_eq!(state.exec(), 0xaaaa);
            assert_eq!(state.scc(), Some(scc));
            assert_eq!(state.vcc(), Some(0x200000001));
            assert_eq!(state.scalar(3), Some(19));
            assert_eq!(state.vector(2, 7), Some(37));
        }
    }

    #[test]
    fn exports_and_emitter_redecode_the_ordinary_words() {
        use relift_gpu_amdgpu::lower::{
            LowerError, NggExportRead as Read, lower_ps5_fast_wave64, ngg_wave64_exports,
        };

        let words = [
            0xbf970008, PREFETCH, 0x887c1110, 0xbf900009, 0xf8000941, 7, 0xf80008cf, 0x03020100,
            END, 0xbf920000,
        ];
        let proof = decode(&words, 0, 0).unwrap();
        assert_eq!(proof.map(), [0, 1, 2, 3, 4, 6, 8]);
        let path = &[0, 1, 2, 3, 4, 5, 6][..];
        let out = ngg_wave64_exports(proof.normalized(), 1, &[path], &[], |_, at, read| {
            match (at, read) {
                (2, Read::Scalar(16)) | (4 | 5, Read::Exec) => Some(1),
                (2, Read::Scalar(17)) => Some(1 << 12),
                (3, Read::M0) => Some(4097),
                (4, Read::Vector(7, 0)) => Some(0),
                (5, Read::Vector(r, 0)) => Some(u64::from(r)),
                _ => None,
            }
        })
        .unwrap();
        assert_eq!(out.positions, [[0, 1, 2, 3]]);
        assert_eq!(out.primitives, [Some([0, 0, 0])]);
        for (code, reason) in [
            (proof.original(), "NGG FAST graph"),
            (proof.normalized(), "NGG FAST trailing program"),
        ] {
            assert_eq!(
                lower_ps5_fast_wave64(code, 1).unwrap_err(),
                LowerError::Unsupported(reason.into())
            );
        }
    }

    #[test]
    fn launch_and_control_refusals() {
        for (a, b, reason) in [
            (1 << 20, 0, "unsupported PGM_RSRC1.PRIV"),
            (1 << 22, 0, "unsupported PGM_RSRC1.DEBUG_MODE"),
            (0, 1 << 6, "unsupported PGM_RSRC2.TRAP_PRESENT"),
        ] {
            assert_eq!(decode(&[DEBUG, END], a, b).unwrap_err(), reason);
        }
        for op in [3, 11, 13, 17, 18, 22, 24, 25, 26, 27, 30, 31, 36, 37, 40] {
            assert!(decode(&[0xbf800000 | op << 16, END], 0, 0).is_err());
        }
        for word in [0xbf820002, 0xbf82ffff, 0xbe802000, 0xbe802100] {
            assert!(decode(&[word, END], 0, 0).is_err());
        }
    }

    #[test]
    fn endpoints_must_match_even_when_both_exits_are_valid() {
        let words = [0xbf850001, END, END];
        let mut ordinary = Graph::decode(OrdinaryLaunch, &words).unwrap();
        ordinary.nodes[0].flow = Flow::Branch {
            taken: 1,
            fallthrough: 2,
        };
        assert_eq!(
            OrdinaryGraph::compare(&words, &ordinary).unwrap_err(),
            "FAST graph endpoint"
        );
    }
}
