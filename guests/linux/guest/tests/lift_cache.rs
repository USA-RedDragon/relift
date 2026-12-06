//! The Linux guest keeps what discovery and the emitter made between builds
//! (`relift-liftcache`): a build with nothing changed outlines and emits
//! nothing again, and a build with one function changed emits again only
//! that function, so only its shard's file changes.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_linux::cpu::{Arch, GuestCpu};
use relift_linux::lift::{Emit, Lifted, lift_program};
use relift_linux::program::{Input, Role, place};

/// Where the code loads.
const BASE: u64 = 0x40_0000;
/// The file offset and address of the code.
const CODE_OFF: usize = 0x1000;
const CODE_AT: u64 = BASE + CODE_OFF as u64;
/// The guest bytes of one shard window ([`Emit::window`]).
const WINDOW: usize = 0x100;
/// The functions called from the entry, one per window.
const CALLEES: usize = 6;

/// A static x86-64 executable: the entry at the first window calls one
/// function in each of the next [`CALLEES`] windows, then exits; callee
/// `changed` clears `edx` instead of `eax`.
fn program(changed: Option<usize>) -> Vec<u8> {
    let mut code = vec![0xccu8; WINDOW * (CALLEES + 1)];
    let mut at = 0;
    for k in 1..=CALLEES {
        let target = (WINDOW * k) as i64;
        let rel = i32::try_from(target - (at as i64 + 5)).expect("near call");
        code[at] = 0xe8;
        code[at + 1..at + 5].copy_from_slice(&rel.to_le_bytes());
        at += 5;
    }
    // mov eax, 60; xor edi, edi; syscall
    let exit = [0xb8, 60, 0, 0, 0, 0x31, 0xff, 0x0f, 0x05];
    code[at..at + exit.len()].copy_from_slice(&exit);
    for k in 1..=CALLEES {
        let f = WINDOW * k;
        // xor eax, eax (or xor edx, edx); add eax, k; ret
        let reg = if changed == Some(k) { 0xd2 } else { 0xc0 };
        code[f..f + 6].copy_from_slice(&[0x31, reg, 0x83, 0xc0, k as u8, 0xc3]);
    }
    let mut elf = vec![0u8; CODE_OFF];
    elf[..4].copy_from_slice(b"\x7fELF");
    elf[4] = 2; // 64-bit
    elf[5] = 1; // little-endian
    elf[6] = 1;
    elf[16..18].copy_from_slice(&2u16.to_le_bytes()); // ET_EXEC
    elf[18..20].copy_from_slice(&62u16.to_le_bytes()); // EM_X86_64
    elf[20..24].copy_from_slice(&1u32.to_le_bytes());
    elf[24..32].copy_from_slice(&CODE_AT.to_le_bytes());
    elf[32..40].copy_from_slice(&64u64.to_le_bytes()); // e_phoff
    elf[52..54].copy_from_slice(&64u16.to_le_bytes()); // e_ehsize
    elf[54..56].copy_from_slice(&56u16.to_le_bytes()); // e_phentsize
    elf[56..58].copy_from_slice(&1u16.to_le_bytes()); // e_phnum
    elf[58..60].copy_from_slice(&64u16.to_le_bytes()); // e_shentsize
    let ph = &mut elf[64..120];
    ph[0..4].copy_from_slice(&1u32.to_le_bytes()); // PT_LOAD
    ph[4..8].copy_from_slice(&5u32.to_le_bytes()); // R+X
    ph[8..16].copy_from_slice(&(CODE_OFF as u64).to_le_bytes());
    ph[16..24].copy_from_slice(&CODE_AT.to_le_bytes());
    ph[24..32].copy_from_slice(&CODE_AT.to_le_bytes());
    ph[32..40].copy_from_slice(&(code.len() as u64).to_le_bytes());
    ph[40..48].copy_from_slice(&(code.len() as u64).to_le_bytes());
    ph[48..56].copy_from_slice(&0x1000u64.to_le_bytes());
    elf.extend_from_slice(&code);
    elf
}

/// One build of `program(changed)` with the cache in `dir`: what it lifted
/// of the program's own module and the text of every file it emitted for it.
fn build(dir: &Path, changed: Option<usize>) -> (Lifted, BTreeMap<String, String>) {
    let p = place(
        vec![Input {
            name: "prog".into(),
            role: Role::Main,
            paths: vec!["/prog".into()],
            bytes: program(changed),
        }],
        Vec::new(),
    )
    .expect("the program places");
    let files = Mutex::new(BTreeMap::new());
    let emit = Emit {
        shard_bytes: WINDOW * 64,
        cache: Some(relift_liftcache::Dir {
            path: dir.to_path_buf(),
            tool: [7; 32],
        }),
        ..Emit::default()
    };
    let mut lifted = lift_program(
        &p.modules,
        (Arch::X64, GuestCpu::CortexA57),
        [0; 32],
        &emit,
        &|i, f| {
            if i == 0 {
                files.lock().unwrap().insert(f.name, f.text);
            }
        },
    )
    .expect("the program lifts");
    assert_eq!(p.modules[0].name, "prog");
    (lifted.remove(0), files.into_inner().unwrap())
}

fn fresh(name: &str) -> PathBuf {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&dir);
    dir
}

fn changed_files(a: &BTreeMap<String, String>, b: &BTreeMap<String, String>) -> Vec<String> {
    let mut names: Vec<&String> = a.keys().chain(b.keys()).collect();
    names.sort();
    names.dedup();
    names
        .into_iter()
        .filter(|n| a.get(*n) != b.get(*n))
        .cloned()
        .collect()
}

#[test]
fn a_second_build_with_nothing_changed_emits_nothing_again() {
    let dir = fresh("lift-cache-unchanged");
    let (first, before) = build(&dir, None);
    assert!(!first.cached, "the first build outlines");
    assert_eq!(
        first.reuse.reused, 0,
        "the first build emits every function"
    );
    assert_eq!(first.reuse.total, CALLEES + 1, "{:?}", first.reuse);
    assert!(
        before.keys().filter(|n| n.starts_with("shard")).count() > 1,
        "the functions are in several shards: {:?}",
        before.keys()
    );
    let (second, after) = build(&dir, None);
    assert!(second.cached, "the second build reads its outlines");
    assert_eq!(
        (second.reuse.reused, second.reuse.total),
        (CALLEES + 1, CALLEES + 1),
        "every function's C comes from the store"
    );
    assert_eq!(before, after, "the files are the same");
    std::fs::remove_dir_all(&dir).unwrap();
}

#[test]
fn one_changed_function_emits_again_only_its_shard() {
    let dir = fresh("lift-cache-one-changed");
    let (_, before) = build(&dir, None);
    let (changed, after) = build(&dir, Some(3));
    assert!(!changed.cached, "the changed module is outlined again");
    assert_eq!(
        (changed.reuse.reused, changed.reuse.total),
        (CALLEES, CALLEES + 1),
        "only the changed function is emitted again"
    );
    let differ = changed_files(&before, &after);
    assert_eq!(differ.len(), 1, "only one shard changes: {differ:?}");
    assert!(differ[0].starts_with("shard"), "{differ:?}");
    let entry = relift_linux::program::host_name(CODE_AT + 3 * WINDOW as u64);
    assert!(
        after[&differ[0]].contains(&entry),
        "the changed shard holds {entry}"
    );
    std::fs::remove_dir_all(&dir).unwrap();
}
