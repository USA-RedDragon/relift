use relift_vita_nids::{function_name, libraries, library, library_name, nid_of, variable_name};

#[test]
fn a_user_library_and_its_functions_resolve() {
    let (name, kernel) = library_name(0xCAE9ACE6).expect("SceLibKernel");
    assert_eq!(name, "SceLibKernel");
    assert!(!kernel);
    assert_eq!(function_name(0xCAE9ACE6, 0x14E9DBD7), Some("sceClibMemcpy"));
    assert_eq!(function_name(0xCAE9ACE6, 0x632980D7), Some("sceClibMemset"));
    assert_eq!(function_name(0xCAE9ACE6, 0x00000000), None);
}

#[test]
fn the_names_map_back_to_their_nids() {
    assert_eq!(nid_of("sceClibMemcpy"), Some(0x14E9DBD7));
    assert_eq!(nid_of("no_such_function"), None);
    assert_eq!(nid_of(""), None);
}

#[test]
fn the_firmware_363_kernel_library_sits_beside_the_360_one() {
    let (name, kernel) = library_name(0x02451F0F).expect("3.63 SceSysmemForKernel");
    assert_eq!((name, kernel), ("SceSysmemForKernel", true));
    let (name, kernel) = library_name(0x63A519E5).expect("3.60 SceSysmemForKernel");
    assert_eq!((name, kernel), ("SceSysmemForKernel", true));
}

#[test]
fn an_unknown_library_has_no_names() {
    assert!(library(0xFFFF_FFFF).is_none());
    assert_eq!(function_name(0xFFFF_FFFF, 0), None);
    assert_eq!(variable_name(0xFFFF_FFFF, 0), None);
}

#[test]
fn every_function_and_variable_round_trips() {
    let libs = libraries();
    assert!(libs.len() > 250);
    let mut functions = 0;
    let mut variables = 0;
    for pair in libs.windows(2) {
        assert!(pair[0].nid() < pair[1].nid());
    }
    for lib in libs {
        assert!(!lib.name().is_empty());
        assert!(lib.functions().windows(2).all(|w| w[0] <= w[1]));
        assert!(lib.variables().windows(2).all(|w| w[0] <= w[1]));
        for &(nid, name) in lib.functions() {
            functions += 1;
            assert!(lib.function(nid).is_some());
            assert!(function_name(lib.nid(), nid).is_some());
            assert!(nid_of(name).is_some(), "{name}");
        }
        for &(nid, name) in lib.variables() {
            variables += 1;
            assert!(lib.variable(nid).is_some());
            assert!(nid_of(name).is_some(), "{name}");
        }
    }
    assert!(functions > 9000, "{functions}");
    assert!(variables >= 9, "{variables}");
}
