//! The `cfrg` resource and data fork readers against synthetic bytes.

use relift_macppc_formats::Error;
use relift_macppc_formats::cfrg::{Cfrg, GOES_TO_EOF, Location, Usage};
use relift_macppc_formats::datafork;
use relift_macppc_formats::pef::Architecture;
use relift_macppc_formats::synth::{self, Section};

#[test]
fn cfrg_members_decode() {
    let r = synth::cfrg(&[
        (*b"pwpc", 1, 1, 0, GOES_TO_EOF, "Demo App"),
        (*b"m68k", 0, 2, u32::from_be_bytes(*b"CODE"), 128, "Lib"),
        (*b"pwpc", 2, 0, 0, 0, "X"),
    ]);
    let c = Cfrg::parse(&r).expect("a cfrg");
    assert_eq!(c.version, 1);
    assert_eq!(c.members.len(), 3);
    let a = &c.members[0];
    assert_eq!(a.architecture, Architecture::PowerPc);
    assert_eq!(a.usage, Usage::Application);
    assert_eq!(a.location, Location::DataFork);
    assert_eq!(a.name, "Demo App");
    assert_eq!(a.update_level, 1);
    assert_eq!(a.current_version, 0x0100_8000);
    assert_eq!(a.old_def_version, 0x0100_0000);
    assert_eq!(a.app_stack_size, 0x0001_0000);
    assert_eq!(a.member_size % 4, 0);
    let b = &c.members[1];
    assert_eq!(b.architecture, Architecture::M68k);
    assert_eq!(
        (b.usage, b.location),
        (Usage::ImportLibrary, Location::Resource)
    );
    assert_eq!((b.offset, b.length), (u32::from_be_bytes(*b"CODE"), 128));
    assert_eq!(c.members[2].usage, Usage::DropIn);
    assert_eq!(c.members[2].location, Location::Memory);
}

#[test]
fn every_usage_and_location_has_a_name() {
    let u: Vec<_> = (0..6).map(|v| Usage::from_byte(v).name()).collect();
    assert_eq!(
        u,
        [
            "import",
            "application",
            "dropin",
            "stub",
            "weakstub",
            "unknown"
        ]
    );
    let l: Vec<_> = (0..4).map(|v| Location::from_byte(v).name()).collect();
    assert_eq!(l, ["memory", "data-fork", "resource", "unknown"]);
}

#[test]
fn bad_cfrg_resources_are_refused() {
    assert_eq!(Cfrg::parse(&[]), Err(Error::Empty));
    let mut r = synth::cfrg(&[(*b"pwpc", 1, 1, 0, 0, "A")]);
    r[11] = 2;
    assert!(matches!(Cfrg::parse(&r), Err(Error::Unsupported(_))));
    let mut r = synth::cfrg(&[(*b"pwpc", 1, 1, 0, 0, "Name")]);
    r.truncate(r.len() - 6);
    assert!(matches!(Cfrg::parse(&r), Err(Error::Truncated(_))));
    let mut r = synth::cfrg(&[(*b"pwpc", 1, 1, 0, 0, "Name")]);
    r[32 + 40..32 + 42].copy_from_slice(&10u16.to_be_bytes());
    assert!(matches!(Cfrg::parse(&r), Err(Error::Malformed(_))));
}

#[test]
fn a_bare_data_fork_is_one_container() {
    let fork = synth::pef(b"pwpc", &[Section::code(32)], None);
    let found = datafork::containers(&fork, None).expect("one container");
    assert_eq!(found.len(), 1);
    assert_eq!((found[0].offset, found[0].member), (0, None));
}

#[test]
fn a_fat_data_fork_is_split_by_cfrg() {
    let a = synth::pef(b"pwpc", &[Section::code(32)], None);
    let b = synth::pef(b"m68k", &[Section::code(48)], None);
    let mut fork = a.clone();
    fork.resize(fork.len().div_ceil(16) * 16, 0);
    let b_at = fork.len();
    fork.extend_from_slice(&b);
    let r = synth::cfrg(&[
        (*b"pwpc", 1, 1, 0, a.len() as u32, "Fat PPC"),
        (*b"m68k", 1, 1, b_at as u32, GOES_TO_EOF, "Fat 68K"),
        (*b"pwpc", 0, 2, 0, 1, "Elsewhere"),
    ]);
    let c = Cfrg::parse(&r).unwrap();
    let found = datafork::containers(&fork, Some(&c)).expect("two containers");
    assert_eq!(found.len(), 2);
    assert_eq!(found[0].name.as_deref(), Some("Fat PPC"));
    assert_eq!(
        found[0].container.header.architecture,
        Architecture::PowerPc
    );
    assert_eq!((found[1].offset, found[1].len), (b_at, b.len()));
    assert_eq!(found[1].container.header.architecture, Architecture::M68k);
}

#[test]
fn a_cfrg_member_that_misses_its_container_is_refused() {
    let fork = synth::pef(b"pwpc", &[Section::code(32)], None);
    let r = synth::cfrg(&[(*b"pwpc", 1, 1, 4, 16, "Off")]);
    let c = Cfrg::parse(&r).unwrap();
    assert!(matches!(
        datafork::containers(&fork, Some(&c)),
        Err(Error::Malformed(_))
    ));
    let r = synth::cfrg(&[(*b"pwpc", 1, 1, 0, 1 << 20, "Long")]);
    let c = Cfrg::parse(&r).unwrap();
    assert!(matches!(
        datafork::containers(&fork, Some(&c)),
        Err(Error::Truncated(_))
    ));
}
