use relift_orbis::{Program, lift};
use relift_orbis_formats::synth::{Spec, build};

#[test]
fn add_sub_family_emits_compact_parity() {
    for ps5_tags in [false, true] {
        for code in [
            &[0x48, 0x01, 0x07, 0xc3][..],
            &[0x48, 0x29, 0xd8, 0xc3],
            &[0x48, 0x83, 0xf8, 7, 0xc3],
        ] {
            let p = Program::parse(&build(&Spec {
                code: code.to_vec(),
                ps5_tags,
                ..Spec::default()
            }))
            .expect("parse synthetic program");
            let emitted = lift(&p).output;
            assert_eq!(emitted.undefined, 0);
            let compact = emitted
                .files
                .iter()
                .filter(|file| file.name.starts_with("shard") && file.name.ends_with(".c"))
                .map(|file| file.text.matches("__builtin_popcountll").count())
                .sum::<usize>();
            assert_eq!(compact, 1, "profile {ps5_tags}: {code:x?}");
        }
    }
}
