use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::compute::{
    Refusal, Word,
    image_sources::{Plan, prove},
};
use relift_gpu_amdgpu::cfg::{
    Graph,
    WaveSize::{self, Wave32, Wave64},
};

const WAIT: u32 = 0xbf8c_c07f;
const LOAD: u32 = 0xf000_1108;
const SAMPLE: u32 = 0xf090_0108;
const X8: u32 = 0xf40c_0402;
const X16: u32 = 0xf410_0402;
const OFFSET: u32 = 0xfa00_0010;
const END: u32 = 0xbf81_0000;

fn image(prefix: &[u32], op: u32, base: u32, wave: WaveSize) -> Result<Plan, Refusal> {
    let mut words = prefix.to_vec();
    words.extend([op, (base / 4) << 16 | 0xa14, END]);
    let graph = Graph::decode(Isa::Ps5, &words).unwrap();
    prove(&graph, 16, wave, graph.nodes.len() - 2)
}

#[test]
fn sampled_consumers_share_the_waited_table() {
    for wave in [Wave32, Wave64] {
        for op in [
            SAMPLE,
            0xf080_0108,
            0xf15c_0108,
            0xf09c_0108,
            0xf11c_0108,
            0xf038_0108,
            LOAD,
            0xf020_1108,
            0xf004_1108,
            0xf024_1108,
        ] {
            for base in [16, 24] {
                let plan =
                    image(&[X16, OFFSET, WAIT], op, base, wave).expect("waited sampled T# source");
                assert_eq!(
                    plan.words,
                    std::array::from_fn(|n| Word::Read {
                        site: 0,
                        pair: 4,
                        offset: 16,
                        words: 16,
                        word: (base - 16) as u8 + n as u8
                    })
                );
            }
        }
    }
}

#[test]
fn scalar_effects_do_not_kill_disjoint_words() {
    for wave in [Wave32, Wave64] {
        let plain = image(&[X8, OFFSET, WAIT], LOAD, 16, wave).unwrap();
        for inst in [
            0xb020_1234,
            0x8da0_0c08,
            0x9320_0c08,
            0x9120_0c08,
            0x82a0_0c08,
            0xbf08_0c08,
            0xbf0d_0c08,
            0x7c08_0f02,
            0xbbfd_0000,
        ] {
            assert_eq!(image(&[X8, OFFSET, WAIT, inst], LOAD, 16, wave), Ok(plain));
        }
        for inst in [
            0xb010_1234,
            0x8d90_0c08,
            0x9310_0c08,
            0x9110_0c08,
            0x8290_0c08,
        ] {
            assert!(image(&[X8, OFFSET, WAIT, inst], LOAD, 16, wave).is_err());
        }
    }
    let cmp = [X8, OFFSET, WAIT, 0xd404_000f, 0x0000_0902];
    assert!(image(&cmp, LOAD, 16, Wave32).is_ok());
    assert!(image(&cmp, LOAD, 16, Wave64).is_err());
    let hit = [X8, OFFSET, WAIT, 0xd404_0010, 0x0000_0902];
    assert!(image(&hit, LOAD, 16, Wave32).is_err());
}

#[test]
fn joins_require_identical_definitions_and_waits() {
    let stable = [X8, OFFSET, WAIT, 0xbf84_0001, 0xb020_1234];
    assert!(image(&stable, LOAD, 16, Wave64).is_ok());
    let changed = [X8, OFFSET, WAIT, 0xbf84_0001, 0xb010_1234];
    assert_eq!(image(&changed, LOAD, 16, Wave64), Err(Refusal::Ambiguous));
    let skipped = [X8, OFFSET, 0xbf84_0001, WAIT];
    assert_eq!(image(&skipped, LOAD, 16, Wave64), Err(Refusal::MissingWait));
    let two_sites = [0xbf84_0003, X8, OFFSET, 0xbf82_0002, X8, OFFSET, WAIT];
    assert_eq!(image(&two_sites, LOAD, 16, Wave32), Err(Refusal::Ambiguous));
}

#[test]
fn direct_and_split_table_words_have_exact_sources() {
    let user = image(&[], LOAD, 8, Wave64).unwrap();
    assert_eq!(user.words, std::array::from_fn(|n| Word::User(8 + n as u8)));
    assert_eq!(image(&[], LOAD, 12, Wave64), Err(Refusal::Unbound));
    let paired = [0xf408_0402, OFFSET, 0xf408_0502, OFFSET + 16, WAIT];
    let plan = image(&paired, SAMPLE, 16, Wave32).unwrap();
    assert_eq!(
        plan.words,
        std::array::from_fn(|i| Word::Read {
            site: i / 4,
            pair: 4,
            offset: 16 + 16 * (i / 4) as u32,
            words: 4,
            word: (i % 4) as u8
        })
    );
    let mut gap = paired;
    gap[3] += 4;
    assert_eq!(image(&gap, SAMPLE, 16, Wave32), Err(Refusal::SplitPair));
    let mut overlap = paired;
    overlap[2] = overlap[0];
    assert!(image(&overlap, SAMPLE, 16, Wave32).is_err());
    let indirect = [0xf408_0202, OFFSET, WAIT, 0xf40c_0404, OFFSET, WAIT];
    assert_eq!(image(&indirect, LOAD, 16, Wave64), Err(Refusal::Indirect));
}

#[test]
fn early_reads_unstable_pointers_and_illegal_uses_stop() {
    for prefix in [vec![X8, OFFSET], vec![X8, OFFSET, WAIT | 0x100]] {
        assert_eq!(image(&prefix, LOAD, 16, Wave64), Err(Refusal::MissingWait));
    }
    assert!(image(&[X8, OFFSET, 0xbea0_0310, WAIT], LOAD, 16, Wave64).is_err());
    assert!(image(&[X8, OFFSET, WAIT, 0xbe90_0380], LOAD, 16, Wave64).is_err());
    assert_eq!(
        image(&[X8, OFFSET + 1, WAIT], LOAD, 16, Wave64),
        Err(Refusal::Alignment)
    );
    assert_eq!(
        image(&[X8, OFFSET ^ 0x0200_0000, WAIT], LOAD, 16, Wave64),
        Err(Refusal::Dynamic)
    );
    assert!(image(&[0xf40c_0102, OFFSET, WAIT], LOAD, 4, Wave64).is_err());
    assert!(
        image(
            &[0xbf84_0004, X8, OFFSET, WAIT, 0xbf80_0000],
            LOAD,
            16,
            Wave64
        )
        .is_err()
    );
    let g = Graph::decode(Isa::Ps5, &[END]).unwrap();
    assert_eq!(prove(&g, 16, Wave32, 0), Err(Refusal::Consumer("S_ENDPGM")));
    assert_eq!(prove(&g, 16, Wave32, 1), Err(Refusal::BadUse));
    assert_eq!(prove(&g, 17, Wave32, 0), Err(Refusal::Users));
}

#[test]
fn pending_overwrite_cannot_forge_a_user_source() {
    let copy = [0xbe90_0408, 0xbe92_040a, 0xbe94_040c, 0xbe96_040e];
    let mut prefix = vec![X8, OFFSET];
    prefix.extend(copy);
    prefix.push(WAIT);
    assert!(image(&prefix, LOAD, 16, Wave32).is_err());
    prefix.insert(2, WAIT);
    assert_eq!(
        image(&prefix, LOAD, 16, Wave32),
        image(&[], LOAD, 8, Wave32)
    );
}

#[test]
fn an_untaken_load_must_not_be_prefetched() {
    let code = [0xbf84_0005, X8, OFFSET, WAIT, LOAD, 0x0004_0a14, END];
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    assert_eq!(prove(&graph, 16, Wave64, 3), Err(Refusal::Control));
    let edit = [X16, OFFSET, WAIT, 0x8813_ff13, 0x0000_0fac];
    assert_eq!(
        image(&edit, LOAD, 16, Wave64),
        Err(Refusal::Producer("S_OR_B32"))
    );
}

#[test]
fn image_provenance_is_not_legacy_binding_admission() {
    use relift_gpu_amdgpu::cfg::compute::Origins;
    let graph = Graph::decode(Isa::Ps5, &[X8, OFFSET, WAIT, SAMPLE, 0x0004_0a14, END]).unwrap();
    assert!(prove(&graph, 16, Wave32, 2).is_ok());
    assert_eq!(
        Origins::analyze(&graph, 16).unwrap().image_descriptor(2),
        Err(Refusal::Consumer("IMAGE_SAMPLE_L"))
    );
    assert_eq!(
        image(&[0xf42c_0402, OFFSET, WAIT], LOAD, 16, Wave64),
        Err(Refusal::Producer("S_BUFFER_LOAD_DWORDX8"))
    );
    assert_eq!(
        image(&[X8, OFFSET, WAIT], LOAD | 0x8000, 16, Wave32),
        Err(Refusal::Consumer("IMAGE_LOAD"))
    );
    assert_eq!(
        image(&[X8, OFFSET, WAIT], LOAD, 100, Wave32),
        Err(Refusal::Alignment)
    );
    assert_eq!(
        image(&[X8, OFFSET, WAIT, 0xbf84_ffff], LOAD, 16, Wave64),
        Err(Refusal::Control)
    );
    assert_eq!(
        image(&[X8, OFFSET, 0xbbfd_0000], LOAD, 16, Wave64),
        Err(Refusal::MissingWait)
    );
}

/// Exercise the existing unguarded wave lowering separately from the source
/// proof. The gate compares every SSBO word on llvmpipe, including padding.
#[test]
fn wave_table_load_preserves_registers_and_pixels() {
    use relift_gpu_amdgpu::Decode;
    use relift_gpu_amdgpu::lower::{ABI_WORDS, Lower, Options};
    for (wave, lanes) in [(Wave32, 32_u32), (Wave64, 64)] {
        let mut code = vec![
            X8,
            OFFSET,
            WAIT,
            0x8da0_0c08,
            0x9122_0c08,
            0x82a3_0c00,
            0xbbfd_0000,
            0xbea4_03fd,
            0x7e02_0280,
            LOAD,
            0x0004_0400,
            0xbf8c_3f70,
            0x3406_0082,
        ];
        for (index, reg) in (32..=36_u32).enumerate() {
            code.extend([
                0x7e0a_0200 | reg,
                0xdc70_8000 | ((index as u32 + 1) << 8),
                0x0000_0503,
            ]);
        }
        code.extend([0xdc70_8000, 0x0000_0403, 0xbbfd_0000, END]);
        let graph = Graph::decode(Isa::Ps5, &code).unwrap();
        let at = graph
            .nodes
            .iter()
            .position(|n| n.inst.name() == "IMAGE_LOAD")
            .unwrap();
        assert_eq!(
            prove(&graph, 14, wave, at).unwrap().words,
            std::array::from_fn(|n| Word::Read {
                site: 0,
                pair: 4,
                offset: 16,
                words: 8,
                word: n as u8
            })
        );
        let mut options = Options::compute_wave(14, [lanes, 1, 1], 0, 0);
        options.wave64 = wave == Wave64;
        options.float_mode = 0xc0;
        options.ieee = false;
        let program = Isa::Ps5.decode_all(&code).unwrap();
        let spv = Isa::Ps5.lower(&program, &options).unwrap();
        let mut abi = [0_u32; ABI_WORDS as usize];
        abi[4] = 2048;
        abi[8] = 0xffff_fff8;
        abi[9] = 0x1200_0021;
        abi[12] = 2;
        abi[13] = 0x0034_0000;
        let mut input = vec![0xa55a_1337; 1152];
        input[516..524].copy_from_slice(&[
            16,
            (20 << 20) | (3 << 30),
            (1 << 31) | 15,
            (9 << 28) | 0x204,
            63,
            0,
            0,
            0,
        ]);
        for lane in 0..64 {
            input[1024 + lane] = 0x6000_0000 | lane as u32;
        }
        let mut want = input.clone();
        for lane in 0..lanes as usize {
            want[lane] = input[1024 + lane];
            for (n, val) in [
                !(abi[8] | abi[12]),
                !(abi[9] | abi[13]),
                0xffff_fffe,
                0xffff_fffd,
                1,
            ]
            .into_iter()
            .enumerate()
            {
                want[64 * (n + 1) + lane] = val;
            }
        }
        if let Some(dir) = std::env::var_os("RELIFT_IMAGE_SOURCE_FIXTURES") {
            for (ext, words) in [
                ("spv", spv.as_slice()),
                ("abi", &abi[..]),
                ("in", &input[..]),
                ("want", &want[..]),
            ] {
                let path = std::path::Path::new(&dir).join(format!("wave{lanes}.{ext}"));
                let bytes: Vec<_> = words.iter().flat_map(|x| x.to_le_bytes()).collect();
                relift_cache::write_if_changed(&path, &bytes).unwrap();
            }
        }
    }
}
