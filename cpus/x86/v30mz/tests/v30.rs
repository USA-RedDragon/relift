use relift_cpu_x86_v30mz::{DecodeError, LiftError, Options, Profile, lift_bytes_for};
use relift_ir::IoMap;

#[test]
fn nec_opcode_page_and_prefixes_are_profile_specific() {
    let opts = Options::new(IoMap::memory());
    let lift = |profile, bytes: &[u8]| lift_bytes_for(profile, bytes, 0, &opts);
    assert_eq!(lift(Profile::V30mz, &[0x0F]).unwrap().len, 1);
    assert_eq!(lift(Profile::V30mz, &[0x64]).unwrap().len, 1);
    assert_eq!(lift(Profile::V30, &[0x0F, 0x14, 0xC0]).unwrap().len, 3);
    assert_eq!(lift(Profile::V30, &[0x65, 0x26, 0xA4]).unwrap().len, 3);
    assert!(matches!(
        lift(Profile::V30, &[0x0F]),
        Err(LiftError::Decode(DecodeError::Short))
    ));
    assert!(matches!(
        lift(Profile::V30, &[0x0F, 0x1C, 0xC0]),
        Err(LiftError::Decode(DecodeError::Short))
    ));
    assert!(matches!(
        lift(Profile::V30, &[0x0F, 0xFF, 0x00]),
        Err(LiftError::Unsupported(_))
    ));
}
