//! The resolver helpers of a `__resolver_help` section become discovery
//! roots, each found after the previous helper's indirect branch.

use relift_macos::image::{relative_tables_x86, resolver_helpers, resolver_helpers_x86, stubs_x86};

fn words(ws: &[u32]) -> Vec<u8> {
    ws.iter().flat_map(|w| w.to_le_bytes()).collect()
}

#[test]
fn each_helper_starts_after_the_last_ones_branch() {
    let pacibsp = 0xd503_237f;
    let bl = 0x9400_0000;
    let str_x0 = 0xf900_0200;
    let braaz = 0xd61f_0a1f;
    let br = 0xd61f_0200;
    let b = words(&[
        pacibsp, bl, str_x0, braaz, pacibsp, bl, braaz, bl, str_x0, br,
    ]);
    assert_eq!(
        resolver_helpers(0x1000, &b),
        vec![0x1000, 0x1000 + 16, 0x1000 + 28]
    );
}

#[test]
fn an_empty_section_has_no_helpers() {
    assert!(resolver_helpers(0x1000, &[]).is_empty());
}

/// Two helpers as libsystem_platform's x86_64 `__resolver_help` holds them
/// (Mac's x86_64 cache, 0x7ff802e53026): push the argument registers, call
/// the resolver, store rax through `mov [rip + d], rax`, pop, `jmp [rip + d]`.
/// The call's displacement holds `ff 25` bytes, which must not end a helper.
#[test]
fn x86_helpers_start_after_each_store_and_jump() {
    let helper = |call: [u8; 4]| -> Vec<u8> {
        let mut h = vec![0x50, 0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51, 0xe8];
        h.extend(call);
        h.extend([0x48, 0x89, 0x05, 0xd5, 0x39, 0x89, 0x40]);
        h.extend([0x41, 0x59, 0x41, 0x58, 0x59, 0x5a, 0x5e, 0x5f, 0x58]);
        h.extend([0xff, 0x25, 0xc6, 0x39, 0x89, 0x40]);
        h
    };
    let mut b = helper([0x44, 0xb2, 0xff, 0xff]);
    let one = b.len() as u64;
    assert_eq!(one, 0x24);
    b.extend(helper([0xff, 0x25, 0xff, 0xff]));
    assert_eq!(
        resolver_helpers_x86(0x7ff8_02e5_3026, &b),
        vec![0x7ff8_02e5_3026, 0x7ff8_02e5_3026 + one]
    );
    assert!(resolver_helpers_x86(0x1000, &[]).is_empty());
}

/// libsystem_platform's x86_64 stubs (0x7ff802e52f60 on): every 6-byte
/// `jmp [rip + d]` is a root, since libsystem_malloc branches into them.
#[test]
fn every_x86_stub_is_a_root() {
    let b = [
        0xff, 0x25, 0x92, 0x3a, 0x89, 0x40, 0xff, 0x25, 0x94, 0x3a, 0x89, 0x40, 0xff, 0x25, 0x96,
        0x3a, 0x89, 0x40,
    ];
    assert_eq!(
        stubs_x86(0x7ff8_02e5_2f60, &b),
        vec![0x7ff8_02e5_2f60, 0x7ff8_02e5_2f66, 0x7ff8_02e5_2f6c]
    );
    assert!(stubs_x86(0x1000, &[0x90; 6]).is_empty());
}

/// libsystem_c's vfprintf dispatches its state through a relative table
/// whose index discovery cannot bound (0x7ff802ce028c on): `lea rcx, [rip +
/// d]`, `movsxd rax, [rcx + rax*4]`, `add rax, rcx`, then `jmp rax`
/// (libobjc stores the sum to a frame slot and jumps through it later). Each
/// entry that lands in code near the jump is a case; the first that does
/// not ends the table.
#[test]
fn relative_x86_tables_give_their_cases() {
    let base = 0x1000u64;
    let mut img = vec![0x90u8; 0x200];
    let code = [
        0x48, 0x8d, 0x0d, 0xf9, 0x00, 0x00, 0x00, // lea rcx, [rip + 0xf9] -> 0x1100
        0x48, 0x63, 0x04, 0x81, // movsxd rax, [rcx + rax*4]
        0x48, 0x01, 0xc8, // add rax, rcx
        0xff, 0xe0, // jmp rax
    ];
    img[..code.len()].copy_from_slice(&code);
    for (i, rel) in [-0xf0i32, -0xe0, -0xd0, 0x7fff_0000].iter().enumerate() {
        img[0x100 + 4 * i..0x104 + 4 * i].copy_from_slice(&rel.to_le_bytes());
    }
    let ranges = [(0x1000, 0x10c0)];
    let cases = relative_tables_x86(0x1000, &img[..0xc0], base, &img, &ranges);
    assert_eq!(cases, vec![0x1010, 0x1020, 0x1030]);
    // A lea with no entry added to it names no table.
    let mut lone = img.clone();
    lone[12] = 0x90;
    assert!(relative_tables_x86(0x1000, &lone[..0xc0], base, &lone, &ranges).is_empty());
}
