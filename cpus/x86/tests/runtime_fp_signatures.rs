use relift_cpu_x86::{X64, X86, lift::fp::FNS};
use relift_guest::Frontend;

#[test]
fn every_floating_point_intrinsic_has_a_runtime_signature() {
    for frontend in [&X86 as &dyn Frontend, &X64, &X64::WIN64] {
        for fp in FNS {
            let signatures: Vec<_> = frontend
                .intrinsic_list()
                .iter()
                .filter(|sig| sig.name == fp.name)
                .collect();
            assert_eq!(signatures.len(), 1, "{}", fp.name);
            assert_eq!(signatures[0].args, fp.args + 1, "{}", fp.name);
            assert!(signatures[0].result, "{}", fp.name);
            let args = vec![String::from("0"); fp.args + 1];
            assert!(frontend.intrinsic(fp.name, &args).is_some(), "{}", fp.name);
        }
    }
}
