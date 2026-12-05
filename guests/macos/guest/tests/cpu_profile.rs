//! The commpage bits and the `hw.optional` sysctls come from one profile:
//! the committed C file is the generator's output, every feature both
//! report agrees, and nothing outside the profile is advertised.

use relift_cpu_arm64::decode::Feature;
use relift_macos::profile::{self, FLAGS, MACOS_CPU, Source, caps, commpage_bits, present};

#[test]
fn the_committed_c_file_is_the_generators_output() {
    let committed = include_str!("../../../../runtime/guests/macos/cpu_profile.c");
    assert_eq!(
        committed,
        profile::c_source(MACOS_CPU),
        "regenerate with: cargo run -p relift-macos --example cpu_profile > runtime/guests/macos/cpu_profile.c"
    );
}

#[test]
fn commpage_and_sysctl_agree_on_every_feature() {
    let bits = commpage_bits(MACOS_CPU);
    let cap = caps(MACOS_CPU);
    for fl in FLAGS {
        let on = present(fl, MACOS_CPU);
        if fl.commpage != 0 {
            assert_eq!(bits & fl.commpage != 0, on, "{} commpage", fl.sysctl);
        }
        if let Some(n) = fl.cap_bit {
            assert_eq!(
                cap[(n / 8) as usize] >> (n % 8) & 1 == 1,
                on,
                "{} caps",
                fl.sysctl
            );
        }
        for other in FLAGS
            .iter()
            .filter(|o| o.source == fl.source && !o.sysctl.is_empty())
        {
            assert_eq!(
                present(other, MACOS_CPU),
                on,
                "{} and {}",
                fl.sysctl,
                other.sysctl
            );
        }
    }
}

#[test]
fn every_advertised_feature_is_in_the_profile() {
    for fl in FLAGS.iter().filter(|fl| present(fl, MACOS_CPU)) {
        if let Source::Feat(names) = fl.source {
            for n in names {
                let f =
                    Feature::from_name(n).unwrap_or_else(|| panic!("{n} is not a relift feature"));
                assert!(MACOS_CPU.has(f), "{} advertised without {n}", fl.sysctl);
            }
        }
    }
}

#[test]
fn features_relift_does_not_model_are_absent() {
    for name in [
        "hw.optional.arm.FEAT_PACIMP",
        "hw.optional.armv8_gpi",
        "hw.optional.arm.FEAT_AFP",
        "hw.optional.arm.FEAT_MTE",
        "hw.optional.arm.FEAT_SME",
        "hw.optional.arm.FP_SyncExceptions",
        "hw.optional.watchpoint",
    ] {
        let fl = FLAGS.iter().find(|f| f.sysctl == name).expect(name);
        assert!(!present(fl, MACOS_CPU), "{name}");
    }
}
