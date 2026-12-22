mod common;

use common::translate;
use relift_gpu_nv::program::Program;

fn word(op: u32, form: u32, fields: &[(u32, u32, u64)]) -> [u8; 16] {
    let mut w: u128 =
        u128::from(op) | (u128::from(form) << 9) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    for &(lo, len, v) in fields {
        let m = ((1u128 << len) - 1) << lo;
        w = (w & !m) | ((u128::from(v) << lo) & m);
    }
    w.to_le_bytes()
}

fn finish(code: &mut Vec<u8>) {
    code.extend(word(0x14d, 4, &[(87, 3, 7)]));
    code.extend(word(0x147, 4, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]));
}

fn spirv_ops(words: &[u32]) -> Vec<u32> {
    let mut ops = Vec::new();
    let mut k = 5;
    while k < words.len() {
        ops.push(words[k] & 0xffff);
        k += ((words[k] >> 16) as usize).max(1);
    }
    ops
}

fn text(p: &Program) -> Vec<String> {
    p.code
        .clone()
        .into_iter()
        .map(|d| d.map(|i| i.to_string()).unwrap_or_default())
        .collect()
}

fn run(words: &[[u8; 16]], expect: &[&str]) -> relift_gpu_nv::translate::Shader {
    let mut b: Vec<u8> = words.iter().flatten().copied().collect();
    finish(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    let t = text(&p);
    for (n, e) in expect.iter().enumerate() {
        assert!(t[n].contains(e), "{} lacks {e}", t[n]);
    }
    translate(&p).unwrap_or_else(|e| panic!("{e}"))
}

const SIZE_U8: u64 = 0;
const SIZE_S16: u64 = 3;

fn ldg(size: u64, d: u64, a: u64, off: u64) -> [u8; 16] {
    word(
        0x181,
        1,
        &[
            (16, 8, d),
            (24, 8, a),
            (40, 24, off),
            (72, 1, 1),
            (73, 3, size),
            (81, 3, 7),
        ],
    )
}

fn stg(size: u64, a: u64, off: u64, s: u64) -> [u8; 16] {
    word(
        0x186,
        1,
        &[
            (24, 8, a),
            (32, 8, s),
            (40, 24, off),
            (72, 1, 1),
            (73, 3, size),
        ],
    )
}

#[test]
fn only_global_stores_mark_the_program_as_writing() {
    let loads = run(&[ldg(SIZE_S16, 2, 4, 2)], &["S16"]);
    assert!(loads.interface.global_memory);
    assert!(!loads.interface.global_store);
    let stores = run(&[stg(SIZE_U8, 4, 1, 2)], &["STG.E.EF.U8"]);
    assert!(stores.interface.global_store);
}

/// On a host whose guest memory is mirrored, a global store also sets its
/// page's bit in the written-page bitmap (an `OpAtomicOr` through the
/// address in the push constants); elsewhere the program is as it was.
#[test]
fn global_stores_mark_their_pages_where_memory_is_mirrored() {
    use relift_gpu_nv::translate::{HostProfile, Options};
    let mut b: Vec<u8> = [stg(SIZE_U8, 4, 1, 2)].iter().flatten().copied().collect();
    finish(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    for h in HostProfile::presets() {
        let o = Options {
            host: h.clone(),
            ..Options::default()
        };
        let s = common::translate_with(&p, &o).unwrap_or_else(|e| panic!("{}: {e}", h.name));
        assert!(s.interface.global_store, "{}", h.name);
        let marks = h.mirror_writes && h.bda;
        assert_eq!(s.interface.marks_written_pages, marks, "{}", h.name);
        let ops = spirv_ops(&s.spirv);
        assert_eq!(ops.contains(&241), marks, "{}", h.name);
        assert!(
            !ops.contains(&242),
            "{}: a mark toggles its bit (OpAtomicXor)",
            h.name
        );
    }
    assert!(
        HostProfile::presets()
            .iter()
            .any(|h| h.mirror_writes && h.bda)
    );
}

#[test]
fn sub_word_global_access() {
    let s = run(
        &[ldg(SIZE_S16, 2, 4, 2), stg(SIZE_U8, 4, 1, 2)],
        &["S16", "STG.E.EF.U8"],
    );
    assert!(s.interface.global_memory);
    let ops = spirv_ops(&s.spirv);
    assert!(ops.contains(&202), "no signed bit-field extract");
    assert!(
        ops.contains(&230) && ops.contains(&246),
        "no compare-and-swap loop"
    );
    assert!(!ops.contains(&240) && !ops.contains(&241), "atomic and/or");
}

#[test]
fn shared_memory_sizes_come_from_offsets() {
    let lds = word(
        0x184,
        4,
        &[(16, 8, 4), (24, 8, 3), (40, 24, 0x40), (73, 3, 6)],
    );
    let sts = word(
        0x188,
        1,
        &[(24, 8, 3), (32, 8, 2), (40, 24, 0x10), (73, 3, SIZE_U8)],
    );
    let s = run(&[lds, sts], &["LDS.128", "STS.U8"]);
    assert_eq!(s.interface.shared_bytes, 0x50);
    assert!(!s.interface.global_memory);
    assert_eq!(s.interface.shared_declared, None);
    assert_eq!(s.interface.shared_beyond_declared, 0);
}

#[test]
fn constant_shared_accesses_are_checked_against_the_declared_size() {
    let lds = word(
        0x184,
        4,
        &[(16, 8, 4), (24, 8, 3), (40, 24, 0x40), (73, 3, 6)],
    );
    let mut b: Vec<u8> = lds.to_vec();
    finish(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    let with = |declared: u32| {
        let o = relift_gpu_nv::translate::Options {
            shared_declared: Some(declared),
            ..Default::default()
        };
        relift_gpu_nv::translate::translate_with(&p, &o)
            .unwrap_or_else(|e| panic!("{e}"))
            .interface
    };
    let fits = with(0x50);
    assert_eq!(fits.shared_declared, Some(0x50));
    assert_eq!(fits.shared_beyond_declared, 0);
    let short = with(0x48);
    assert_eq!(short.shared_bytes, 0x50, "the extent is the same");
    assert_eq!(
        short.shared_beyond_declared, 8,
        "LDS.128 at 0x40 reaches 0x50"
    );
}

#[test]
fn local_memory_sizes_come_from_offsets() {
    let ldl = word(
        0x183,
        4,
        &[(16, 8, 4), (24, 8, 255), (40, 24, 0x60), (73, 3, 5)],
    );
    let stl = word(
        0x187,
        1,
        &[(24, 8, 255), (32, 8, 4), (40, 24, 0x20), (73, 3, 5)],
    );
    let s = run(&[stl, ldl], &["STL.EF.64", "LDL.EF.64"]);
    assert_eq!(s.interface.local_bytes, 0x68);
}

#[test]
fn global_atomics_use_the_device_scope() {
    let red = word(
        0x18e,
        1,
        &[
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (87, 3, 0),
            (90, 1, 1),
        ],
    );
    let atom = word(
        0x1a8,
        1,
        &[
            (16, 8, 6),
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (81, 3, 7),
            (87, 4, 2),
        ],
    );
    let s = run(&[red, atom], &["RED.E.ADD", "ATOMG.E.MAX"]);
    let ops = spirv_ops(&s.spirv);
    assert!(ops.contains(&234), "no atomic add");
    assert!(ops.contains(&239), "no atomic unsigned max");
}

#[test]
fn counting_atomics_loop_on_compare_exchange() {
    let atom = word(
        0x1a8,
        1,
        &[
            (16, 8, 6),
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (81, 3, 7),
            (87, 4, 3),
        ],
    );
    let s = run(&[atom], &["ATOMG.E.INC"]);
    let ops = spirv_ops(&s.spirv);
    assert!(ops.contains(&230), "no compare-exchange");
    assert!(ops.contains(&246), "no loop");
}

#[test]
fn warp_shuffle_vote_and_barrier() {
    let shfl = word(
        0x189,
        1,
        &[
            (16, 8, 2),
            (24, 8, 3),
            (32, 8, 4),
            (58, 2, 3),
            (64, 8, 5),
            (81, 3, 7),
        ],
    );
    let vote = word(0x006, 1, &[(16, 8, 6), (72, 2, 1), (81, 3, 7), (87, 3, 7)]);
    let bar = word(0x11d, 5, &[(77, 3, 0), (54, 4, 0)]);
    let s = run(&[shfl, vote, bar], &["SHFL.BFLY", "VOTE.ANY", "BAR.SYNC"]);
    let ops = spirv_ops(&s.spirv);
    assert!(ops.contains(&345), "no shuffle");
    assert!(ops.contains(&335), "no any");
    assert!(ops.contains(&339), "no ballot");
    assert!(ops.contains(&224), "no control barrier");
}

#[test]
fn lane_masks_read_the_subgroup_invocation() {
    let s2r = word(0x119, 1, &[(16, 8, 2), (72, 8, 57)]);
    let s = run(&[s2r], &["SR_LTMASK"]);
    assert!(!spirv_ops(&s.spirv).is_empty());
}

#[test]
fn match_any_compares_every_lane() {
    let m = word(0x1a1, 1, &[(16, 8, 4), (24, 8, 2), (79, 1, 1)]);
    let s = run(&[m], &["MATCH.ANY"]);
    let shuffles = spirv_ops(&s.spirv).iter().filter(|&&o| o == 345).count();
    assert_eq!(shuffles, 64);
}

#[test]
fn ldsm_gathers_rows_across_lanes() {
    let ldsm = |shape: u64, count: u64| {
        word(
            0x83b,
            4,
            &[
                (16, 8, 8),
                (24, 8, 4),
                (40, 24, 0x40),
                (72, 2, count),
                (78, 2, shape),
            ],
        )
    };
    for (shape, count, name, shuffles) in [
        (0, 2, "LDSM.16.M88.4 R8", 4),
        (1, 2, "LDSM.16.MT88.4 R8", 8),
        (0, 1, "LDSM.16.M88.2 R8", 2),
        (1, 0, "LDSM.16.MT88 R8", 2),
    ] {
        let s = run(&[ldsm(shape, count)], &[name]);
        let ops = spirv_ops(&s.spirv);
        assert_eq!(
            ops.iter().filter(|o| **o == 345).count(),
            shuffles,
            "{name}"
        );
        assert!(s.interface.shared_bytes >= 0x50, "{name}");
    }
}

/// Ids of the `u32` zero constants in a module.
fn u32_zeros(words: &[u32]) -> Vec<u32> {
    let mut u32s = Vec::new();
    let mut zeros = Vec::new();
    let mut k = 5;
    while k < words.len() {
        let len = ((words[k] >> 16) as usize).max(1);
        let w = &words[k..k + len];
        match w[0] & 0xffff {
            21 if w[2] == 32 && w[3] == 0 => u32s.push(w[1]),
            43 if u32s.contains(&w[1]) && w[3] == 0 => zeros.push(w[2]),
            _ => {}
        }
        k += len;
    }
    zeros
}

#[test]
fn wide_atomics_read_both_words_of_rz_as_zero() {
    let cas = word(
        0x1a9,
        1,
        &[
            (16, 8, 4),
            (24, 8, 6),
            (32, 8, 255),
            (64, 8, 8),
            (72, 1, 1),
            (73, 4, 2),
            (81, 3, 7),
        ],
    );
    let s = run(&[cas], &[".64 PT, R4, [R6], RZ, R8"]);
    let zeros = u32_zeros(&s.spirv);
    let mut k = 5;
    let mut rz_pair = false;
    while k < s.spirv.len() {
        let len = ((s.spirv[k] >> 16) as usize).max(1);
        let w = &s.spirv[k..k + len];
        if w[0] & 0xffff == 80 && len == 5 && zeros.contains(&w[3]) && zeros.contains(&w[4]) {
            rz_pair = true;
        }
        k += len;
    }
    assert!(rz_pair, "the RZ pair is not zero in both words");
}

#[test]
fn tuples_past_rz_are_rejected() {
    for (d, ok) in [(252, true), (253, false)] {
        let mut b: Vec<u8> = ldg(6, d, 4, 0).to_vec();
        finish(&mut b);
        let p = relift_gpu_sm86::program::parse(&b);
        assert!(text(&p)[0].ends_with(&format!(".128 R{d}, [R4]")));
        assert_eq!(translate(&p).is_ok(), ok, "R{d}");
    }
}

use common::translate_with;
use relift_gpu_nv::translate::{Atomic64Path, HostProfile, Options};

const ORDER_STRONG_SM: u64 = 5;
const ORDER_STRONG_GPU: u64 = 7;
const ORDER_STRONG_SYS: u64 = 10;
const SIZE_32: u64 = 4;
const SIZE_64: u64 = 5;
const SIZE_128: u64 = 6;

const OP_LOAD: u32 = 61;
const OP_ATOMIC_LOAD: u32 = 227;
const OP_ATOMIC_STORE: u32 = 228;
const OP_ATOMIC_COMPARE_EXCHANGE: u32 = 230;
const OP_MEMORY_BARRIER: u32 = 225;
const OP_CONSTANT: u32 = 43;

fn ordered(w: [u8; 16], order: u64) -> [u8; 16] {
    let mut v = u128::from_le_bytes(w);
    v = (v & !(0xf << 77)) | (u128::from(order) << 77);
    v.to_le_bytes()
}

fn membar(scope: u64, kind: u64) -> [u8; 16] {
    word(0x192, 4, &[(76, 3, scope), (79, 2, kind)])
}

fn bar() -> [u8; 16] {
    word(0x11d, 5, &[(77, 3, 0), (54, 4, 0)])
}

fn on(words: &[[u8; 16]], host: HostProfile) -> relift_gpu_nv::translate::Shader {
    let mut b: Vec<u8> = words.iter().flatten().copied().collect();
    finish(&mut b);
    let o = Options {
        host,
        ..Options::default()
    };
    translate_with(&relift_gpu_sm86::program::parse(&b), &o).unwrap_or_else(|e| panic!("{e}"))
}

fn instructions(words: &[u32]) -> impl Iterator<Item = &[u32]> {
    let mut tail = &words[5..];
    std::iter::from_fn(move || {
        let n = (*tail.first()? >> 16) as usize;
        let (inst, rest) = tail.split_at(n.max(1));
        tail = rest;
        Some(inst)
    })
}

/// The instructions with `opcode`, as whole words.
fn insts(words: &[u32], opcode: u32) -> Vec<Vec<u32>> {
    instructions(words)
        .filter(|i| i[0] & 0xffff == opcode)
        .map(<[u32]>::to_vec)
        .collect()
}

/// The value of the 32-bit OpConstant `id`.
fn constant(words: &[u32], id: u32) -> Option<u32> {
    insts(words, OP_CONSTANT)
        .into_iter()
        .find(|i| i[2] == id)
        .map(|i| i[3])
}

/// The scopes of the atomic loads and stores (as constant values).
fn atomic_scopes(words: &[u32]) -> Vec<u32> {
    let mut s: Vec<u32> = insts(words, OP_ATOMIC_LOAD)
        .iter()
        .map(|i| i[4])
        .chain(insts(words, OP_ATOMIC_STORE).iter().map(|i| i[2]))
        .filter_map(|id| constant(words, id))
        .collect();
    s.sort();
    s.dedup();
    s
}

const SCOPE_DEVICE: u32 = 1;
const SCOPE_WORKGROUP: u32 = 2;

/// A CTA-strong load meets only writes of its own workgroup, so it is
/// plain in a program that writes no global memory and a workgroup
/// atomic in one that does.
#[test]
fn cta_strong_loads_are_atomic_only_beside_global_writes() {
    let ld = ordered(ldg(SIZE_32, 2, 4, 0), ORDER_STRONG_SM);
    let s = on(&[ld], HostProfile::nvidia());
    assert!(insts(&s.spirv, OP_ATOMIC_LOAD).is_empty());
    let aligned = |i: &Vec<u32>| i.len() > 4 && i[4] == 2;
    assert_eq!(
        insts(&s.spirv, OP_LOAD)
            .iter()
            .filter(|i| aligned(i))
            .count(),
        2
    );
    let st = ordered(stg(SIZE_32, 4, 8, 2), ORDER_STRONG_SM);
    let s = on(&[ld, st], HostProfile::nvidia());
    assert_eq!(insts(&s.spirv, OP_ATOMIC_LOAD).len(), 2);
    assert_eq!(insts(&s.spirv, OP_ATOMIC_STORE).len(), 2);
    assert_eq!(atomic_scopes(&s.spirv), [SCOPE_WORKGROUP]);
    assert!(s.interface.host.inexact.is_empty());
}

/// GPU-strong accesses are device atomics. Each 64-bit element of a strong
/// 64- or 128-bit one is single-copy atomic: one 64-bit atomic where the
/// host has them, and a read or write of both words under the lock of the
/// 64-bit atomics elsewhere.
#[test]
fn gpu_strong_accesses_are_device_atomics() {
    let ld = ordered(ldg(SIZE_32, 2, 4, 0), ORDER_STRONG_GPU);
    let s = on(&[ld], HostProfile::nvidia());
    assert_eq!(insts(&s.spirv, OP_ATOMIC_LOAD).len(), 2);
    assert_eq!(atomic_scopes(&s.spirv), [SCOPE_DEVICE]);
    let ld64 = ordered(ldg(SIZE_64, 2, 4, 0), ORDER_STRONG_GPU);
    let s = on(&[ld64], HostProfile::nvidia());
    assert_eq!(insts(&s.spirv, OP_ATOMIC_LOAD).len(), 1);
    assert!(s.interface.host.inexact.is_empty());
    let ld128 = ordered(ldg(SIZE_128, 4, 8, 0), ORDER_STRONG_GPU);
    let s = on(&[ld128], HostProfile::nvidia());
    assert_eq!(insts(&s.spirv, OP_ATOMIC_LOAD).len(), 2);
    assert!(s.interface.host.inexact.is_empty());
    let s = on(&[ld64], HostProfile::minimal());
    assert_eq!(s.interface.host.atomics64, Atomic64Path::Locked);
    assert_eq!(insts(&s.spirv, OP_ATOMIC_COMPARE_EXCHANGE).len(), 1);
    assert!(
        insts(&s.spirv, OP_ATOMIC_STORE).len() == 1,
        "a locked load writes only the lock"
    );
    assert!(s.interface.host.inexact.is_empty());
    let st128 = ordered(stg(SIZE_128, 4, 8, 0), ORDER_STRONG_GPU);
    let s = on(&[st128], HostProfile::minimal());
    assert_eq!(insts(&s.spirv, OP_ATOMIC_COMPARE_EXCHANGE).len(), 2);
    assert_eq!(insts(&s.spirv, OP_ATOMIC_STORE).len(), 6);
    assert!(s.interface.host.inexact.is_empty());
    let sys = ordered(ldg(SIZE_32, 2, 4, 0), ORDER_STRONG_SYS);
    let s = on(&[sys], HostProfile::nvidia());
    assert!(s.interface.host.inexact.iter().any(|l| l.contains("SYS")));
}

/// Weak accesses take part in synchronization through fences: with a
/// device fence they are device atomics, with a barrier and global writes
/// workgroup atomics, and plain otherwise.
#[test]
fn weak_accesses_are_coherent_where_a_fence_orders_them() {
    let ld = ldg(SIZE_32, 2, 4, 0);
    let st = stg(SIZE_32, 4, 8, 2);
    let s = on(&[ld, st], HostProfile::nvidia());
    assert!(insts(&s.spirv, OP_ATOMIC_LOAD).is_empty());
    let s = on(&[ld, bar(), st], HostProfile::nvidia());
    assert_eq!(atomic_scopes(&s.spirv), [SCOPE_WORKGROUP]);
    let s = on(&[ld, bar()], HostProfile::nvidia());
    assert!(insts(&s.spirv, OP_ATOMIC_LOAD).is_empty());
    let s = on(&[ld, membar(2, 2), st], HostProfile::nvidia());
    assert_eq!(atomic_scopes(&s.spirv), [SCOPE_DEVICE]);
    assert!(s.interface.host.inexact.is_empty());
}

/// MEMBAR orders image memory too; SC and SYS fences are listed inexact.
#[test]
fn fences_report_what_vulkan_cannot_order() {
    let s = on(&[membar(2, 2)], HostProfile::nvidia());
    let b = insts(&s.spirv, OP_MEMORY_BARRIER);
    assert_eq!(b.len(), 1);
    assert_eq!(constant(&s.spirv, b[0][1]), Some(SCOPE_DEVICE));
    let sem = constant(&s.spirv, b[0][2]).unwrap_or(0);
    assert_eq!(sem & 0x848, 0x848, "semantics {sem:#x}");
    assert!(s.interface.host.inexact.is_empty());
    let s = on(&[membar(2, 0)], HostProfile::nvidia());
    assert!(
        s.interface
            .host
            .inexact
            .iter()
            .any(|l| l.contains("MEMBAR.SC"))
    );
    let s = on(&[membar(3, 2)], HostProfile::nvidia());
    assert!(
        s.interface
            .host
            .inexact
            .iter()
            .any(|l| l.contains("MEMBAR.SYS"))
    );
}

/// NVIDIA's compiler gives GLSL's groupMemoryBarrier `MEMBAR.SC.VC`: a
/// workgroup fence in a compute program that keeps weak accesses at
/// workgroup scope, a device fence elsewhere.
#[test]
fn vc_fences_are_workgroup_fences() {
    let ld = ldg(SIZE_32, 2, 4, 0);
    let st = stg(SIZE_32, 4, 8, 2);
    let s = on(&[ld, membar(5, 2), st], HostProfile::nvidia());
    let b = insts(&s.spirv, OP_MEMORY_BARRIER);
    assert_eq!(b.len(), 1);
    assert_eq!(constant(&s.spirv, b[0][1]), Some(SCOPE_WORKGROUP));
    assert_eq!(atomic_scopes(&s.spirv), [SCOPE_WORKGROUP]);
    assert!(s.interface.host.inexact.is_empty());
}

/// Generic accesses are global ones, which misses the shared and local
/// windows: listed inexact.
#[test]
fn generic_accesses_are_listed_inexact() {
    let ld = word(0x180, 1, &[(16, 8, 2), (24, 8, 4), (72, 1, 1), (73, 3, 4)]);
    let s = run(&[ld], &["LD.E"]);
    assert!(
        s.interface
            .host
            .inexact
            .iter()
            .any(|l| l.contains("generic"))
    );
}

/// Without buffer device addresses, the segment index stops at the bound
/// segment count, where the runtime puts a trap segment.
#[test]
fn segment_index_is_bounded() {
    let s = on(&[ldg(SIZE_32, 2, 4, 0)], HostProfile::minimal());
    let spec = insts(&s.spirv, 50);
    let count = spec.iter().find(|i| {
        insts(&s.spirv, 71)
            .iter()
            .any(|d| d[1] == i[2] && d[2] == 1 && d[3] == 6)
    });
    assert!(count.is_some(), "no segment count constant");
    assert!(!insts(&s.spirv, 169).is_empty(), "no select");
}

const ACCESS_CHAIN: u32 = 65;
const CONVERT_U_TO_PTR: u32 = 120;
const DECORATE: u32 = 71;
const DECO_BINDING: u32 = 33;

/// A vertex program: `ULDC.64 UR4, c[0x0][slot base]` then
/// `LDG.E.128 R4, [R5.U32+UR4+0x20]`.
fn vertex_slot_load(base: u64) -> relift_gpu_nv::translate::Shader {
    let mut w = [0u32; 32];
    w[0] = 1 | (4 << 5) | (1 << 10);
    let mut b: Vec<u8> = w.iter().flat_map(|x| x.to_le_bytes()).collect();
    b.extend(word(
        0x0b9,
        5,
        &[(16, 3, 4), (38, 9, base), (54, 1, 0), (73, 3, 5)],
    ));
    b.extend(word(
        0x181,
        4,
        &[
            (16, 3, 4),
            (24, 3, 5),
            (32, 3, 4),
            (40, 6, 0x20),
            (72, 1, 1),
            (73, 3, 6),
            (81, 3, 7),
            (91, 1, 1),
        ],
    ));
    finish(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    let t = text(&p);
    assert!(t[0].contains("ULDC.64 UR4, c[0x0]"), "{}", t[0]);
    assert!(t[1].contains("LDG.E.EF.128"), "{}", t[1]);
    translate(&p).unwrap_or_else(|e| panic!("{e}"))
}

fn decorated_binding(words: &[u32], binding: u32) -> bool {
    let mut k = 5;
    while k < words.len() {
        let n = ((words[k] >> 16) as usize).max(1);
        if words[k] & 0xffff == DECORATE && words[k + 2] == DECO_BINDING && words[k + 3] == binding
        {
            return true;
        }
        k += n;
    }
    false
}

#[test]
fn a_vertex_load_from_a_storage_slot_base_reads_the_slot_descriptor() {
    let s = vertex_slot_load(0x130);
    assert_eq!(
        s.interface
            .storage_slots
            .iter()
            .copied()
            .collect::<Vec<_>>(),
        vec![2]
    );
    let ops = spirv_ops(&s.spirv);
    assert!(
        !ops.contains(&CONVERT_U_TO_PTR),
        "the load keeps a buffer device address"
    );
    assert!(ops.contains(&ACCESS_CHAIN));
    assert!(decorated_binding(&s.spirv, 64));
    let other = vertex_slot_load(0x100);
    assert!(searches(&other), "the pool search, not a slot scan");
    assert!(spirv_ops(&other.spirv).contains(&CONVERT_U_TO_PTR));
}

const SPH_VERTEX: u32 = 1 | (4 << 5) | (1 << 10);
const SPH_FRAGMENT: u32 = 2 | (4 << 5) | (5 << 10);

/// The program of `sph0` (the first header word) with `body` and an exit.
fn staged(sph0: u32, body: &[[u8; 16]], expect: &[&str]) -> relift_gpu_nv::translate::Shader {
    let mut w = [0u32; 32];
    w[0] = sph0;
    let mut b: Vec<u8> = w.iter().flat_map(|x| x.to_le_bytes()).collect();
    b.extend(body.iter().flatten());
    finish(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    let t = text(&p);
    for (n, e) in expect.iter().enumerate() {
        assert!(t[n].contains(e), "{} lacks {e}", t[n]);
    }
    translate(&p).unwrap_or_else(|e| panic!("{e}"))
}

/// `ULDC.64 URu, c[0x0][off]`.
fn uldc64(u: u64, off: u64) -> [u8; 16] {
    word(
        0x0b9,
        5,
        &[(16, 6, u), (38, 16, off), (54, 5, 0), (73, 3, 5)],
    )
}

/// An instruction word written out as the 16 bytes NVIDIA's compiler
/// emits (little endian), for forms the field helpers do not build.
fn hex_word(h: &str) -> [u8; 16] {
    let mut b = [0u8; 16];
    for (k, o) in b.iter_mut().enumerate() {
        *o = u8::from_str_radix(&h[2 * k..2 * k + 2], 16).unwrap();
    }
    b
}

/// `LEA R16, P0, R49, c[0x0][0x560], 0x2`.
const LEA_R16_P0_C0_560: &str = "117a103100580100ff10800700c80f00";
/// `IADD3.X R17, RZ, c[0x0][0x564], RZ, P0, !PT`.
const IADD3X_R17_P0_C0_564: &str = "107a11ff00590100ffe47f0000ca0f00";
/// `LDG.E.CONSTANT R13, [R16]`.
const LDG_R13_R16: &str = "81730d100000000000891e0000a20200";
/// `STG.E.STRONG.SM [R13.U32+UR6], R14`.
const STG_R13_UR6_R14: &str = "8679000d0e00000006a9100800e20f00";

fn has_psb(s: &relift_gpu_nv::translate::Shader) -> bool {
    spirv_ops(&s.spirv).contains(&CONVERT_U_TO_PTR)
}

/// Whether the program looks an access no route takes up in the pool
/// index at run time and not in its stage's slots: the pool search (see
/// [`searches_pools`]) and no access through the slot array (binding 64).
fn searches(s: &relift_gpu_nv::translate::Shader) -> bool {
    s.interface.storage_slots.len() < 16 && !decorated_binding(&s.spirv, 64) && searches_pools(s)
}

fn slots_of(s: &relift_gpu_nv::translate::Shader) -> Vec<u32> {
    s.interface.storage_slots.iter().copied().collect()
}

/// A fragment program's load from the slot base in a uniform register
/// pair reads fragment slot `k` (c[0] row 0x51 plus `k`) through a
/// descriptor; a word outside the fragment rows keeps the address.
#[test]
fn a_fragment_load_from_a_storage_slot_base_reads_the_slot_descriptor() {
    let load = word(
        0x181,
        4,
        &[
            (16, 8, 4),
            (24, 8, 5),
            (32, 6, 4),
            (40, 24, 0x20),
            (72, 1, 1),
            (73, 3, 6),
            (81, 3, 7),
            (91, 1, 1),
        ],
    );
    let s = staged(
        SPH_FRAGMENT,
        &[uldc64(4, 0x530), load],
        &["ULDC.64 UR4, c[0x0][0x530]", "LDG"],
    );
    assert_eq!(slots_of(&s), vec![2]);
    assert!(!has_psb(&s), "the load keeps a buffer device address");
    assert!(decorated_binding(&s.spirv, 64));
    let vertex_row = staged(SPH_FRAGMENT, &[uldc64(4, 0x130), load], &[]);
    assert!(searches(&vertex_row));
}

/// A store through a slot base goes through the slot's descriptor, and
/// does not make the program a global writer (the runtime marks the
/// slot's span written from the stores to the storage buffer).
#[test]
fn a_fragment_store_through_a_storage_slot_base_writes_the_slot_descriptor() {
    let s = staged(
        SPH_FRAGMENT,
        &[uldc64(6, 0x550), hex_word(STG_R13_UR6_R14)],
        &[
            "ULDC.64 UR6, c[0x0][0x550]",
            "STG.E.STRONG.SM [R13.U32+UR6], R14",
        ],
    );
    assert_eq!(slots_of(&s), vec![4]);
    assert!(!has_psb(&s));
    assert!(s.interface.bound_stores);
    assert!(!s.interface.global_store);

    let stores = insts(&s.spirv, OP_ATOMIC_STORE);
    assert_eq!(stores.len(), 1, "expected one descriptor atomic store");
    assert_eq!(constant(&s.spirv, stores[0][2]), Some(SCOPE_DEVICE));
    let chains = insts(&s.spirv, 65);
    let slot = chains
        .iter()
        .find(|chain| chain[2] == stores[0][1])
        .expect("store must target a descriptor access chain");
    let decos = insts(&s.spirv, DECORATE);
    assert!(decos.iter().any(|d| d[1..] == [slot[3], DECO_BINDING, 64]));
    assert!(decos.iter().any(|d| d[1..] == [slot[3], 34, 1]));
    assert_eq!(constant(&s.spirv, slot[4]), Some(4));
}

/// A register pair made from slot 5's base words with LEA and IADD3.X
/// (its carry) is the slot's base plus a 32-bit offset: the load reads the
/// slot's descriptor at the low word less the base's.
#[test]
fn a_load_through_a_register_pair_made_from_a_slot_base_reads_the_slot() {
    let s = staged(
        SPH_FRAGMENT,
        &[
            hex_word(LEA_R16_P0_C0_560),
            hex_word(IADD3X_R17_P0_C0_564),
            hex_word(LDG_R13_R16),
        ],
        &[
            "LEA R16, P0, R49, c[0x0][0x560], 0x2",
            "IADD3.X R17, RZ, c[0x0][0x564], RZ, P0, !PT",
            "LDG.E.CONSTANT R13, [R16]",
        ],
    );
    assert_eq!(slots_of(&s), vec![5]);
    assert!(!has_psb(&s));
    assert!(
        spirv_ops(&s.spirv).contains(&130),
        "no subtraction of the base"
    );
}

/// The same pair in a vertex program is not a vertex slot (0x560 is past
/// the vertex rows), nor is a pair whose high word is not made from the
/// next word: those accesses search the slots at run time.
#[test]
fn a_register_pair_from_another_stages_rows_searches_the_slots() {
    let s = staged(
        SPH_VERTEX,
        &[
            hex_word(LEA_R16_P0_C0_560),
            hex_word(IADD3X_R17_P0_C0_564),
            hex_word(LDG_R13_R16),
        ],
        &[],
    );
    assert!(searches(&s));
    let s = staged(
        SPH_FRAGMENT,
        &[hex_word(LEA_R16_P0_C0_560), hex_word(LDG_R13_R16)],
        &[],
    );
    assert!(searches(&s));
}

/// An atomic through a slot base pair is a storage buffer atomic.
#[test]
fn an_atomic_through_a_slot_base_pair_uses_the_slot_descriptor() {
    let red = word(
        0x18e,
        1,
        &[
            (24, 8, 16),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (87, 3, 0),
            (90, 1, 1),
        ],
    );
    let s = staged(
        SPH_FRAGMENT,
        &[
            hex_word(LEA_R16_P0_C0_560),
            hex_word(IADD3X_R17_P0_C0_564),
            red,
        ],
        &["LEA", "IADD3.X", "RED.E.ADD"],
    );
    assert_eq!(slots_of(&s), vec![5]);
    assert!(!has_psb(&s));
    assert!(spirv_ops(&s.spirv).contains(&234), "no atomic add");
}

/// `ULDC.64 UR4, c[0x0][0x80]`.
const ULDC64_UR4_C0_80: &str = "b97a040000200000000a000000e40f00";
/// `LDG.E.STRONG.SM R0, [UR4+0x24]`.
const LDG_R0_UR4_24: &str = "817900ff0424000000a91e0c00a20e00";
/// `UIADD3 UR4, UP0, UR4, 0x24, URZ`.
const UIADD3_UR4_UP0_24: &str = "90780404240000003fe0f10f00e20f00";
/// `UIADD3.X UR5, URZ, UR5, URZ, UP0, !UPT`.
const UIADD3X_UR5_UP0: &str = "9072053f050000003fe47f0800e20f00";
/// `LDG.E.STRONG.SM R23, [UR4+-0x4]`.
const LDG_R23_UR4_M4: &str = "817917ff04fcffff00a91e0c00a40e00";
/// `IMAD.WIDE.U32 R10, R0, R11, c[0x0][0x270]`.
const IMAD_WIDE_R10_C0_270: &str = "25760a00009c00000b008e0700ca0f00";
/// `LDG.E.U16 R9, [R10.64+0x6]`.
const LDG_U16_R9_R10_6: &str = "8179090a0406000000151e0c00a80e00";

#[test]
fn a_negative_displacement_is_combined_with_the_uniform_slot_base_constant() {
    let words = |imm, displacement| {
        let mut add = hex_word(UIADD3_UR4_UP0_24);
        add[4] = imm;
        let mut load = hex_word(LDG_R23_UR4_M4);
        load[5..8].copy_from_slice(&i32::to_le_bytes(displacement)[..3]);
        [uldc64(4, 0x110), add, hex_word(UIADD3X_UR5_UP0), load]
    };
    let in_slot = staged(
        SPH_VERTEX,
        &words(0x28, -0x24),
        &[
            "ULDC.64",
            "UIADD3 UR4, UP0, UR4, 0x28",
            "UIADD3.X",
            "[UR4+-0x24]",
        ],
    );
    assert_eq!(slots_of(&in_slot), vec![0]);
    assert!(!searches(&in_slot));
    assert!(!has_psb(&in_slot));

    let below = staged(
        SPH_VERTEX,
        &words(0x24, -0x28),
        &[
            "ULDC.64",
            "UIADD3 UR4, UP0, UR4, 0x24",
            "UIADD3.X",
            "[UR4+-0x28]",
        ],
    );
    assert!(searches(&below));
    assert!(slots_of(&below).is_empty());
}

#[test]
fn a_negative_displacement_with_an_unbounded_index_falls_back() {
    let mut add = hex_word(UIADD3_UR4_UP0_24);
    add[4] = 0x28;
    let load = word(
        0x181,
        4,
        &[
            (16, 8, 4),
            (24, 8, 5),
            (32, 6, 4),
            (40, 24, 0xff_ffdc),
            (72, 1, 1),
            (73, 3, 6),
            (81, 3, 7),
            (91, 1, 1),
        ],
    );
    let shader = staged(
        SPH_VERTEX,
        &[uldc64(4, 0x110), add, hex_word(UIADD3X_UR5_UP0), load],
        &[
            "ULDC.64",
            "UIADD3 UR4, UP0, UR4, 0x28",
            "UIADD3.X",
            "[R5.U32+UR4+-0x24]",
        ],
    );
    assert!(searches(&shader));
    assert!(slots_of(&shader).is_empty());
}

fn compute_bases(s: &relift_gpu_nv::translate::Shader) -> Vec<u32> {
    s.interface.compute_bases.iter().copied().collect()
}

/// A compute program's loads from a base in its c[0] go through the
/// base's descriptor (binding 128 plus the offset in doublewords), counted
/// from the start the base table gives, so an offset below the base, or a
/// constant added to the base pair with its carry, reaches the same bytes.
#[test]
fn compute_loads_from_a_c0_base_use_the_base_descriptor() {
    let s = run(
        &[
            hex_word(ULDC64_UR4_C0_80),
            hex_word(LDG_R0_UR4_24),
            hex_word(UIADD3_UR4_UP0_24),
            hex_word(UIADD3X_UR5_UP0),
            hex_word(LDG_R23_UR4_M4),
        ],
        &[
            "ULDC.64 UR4, c[0x0][0x80]",
            "LDG.E.STRONG.SM R0, [UR4+0x24]",
            "UIADD3 UR4, UP0",
            "UIADD3.X UR5",
            "[UR4+-0x4]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x80]);
    assert!(s.interface.storage_slots.is_empty());
    assert!(!has_psb(&s), "a load keeps a buffer device address");
    assert!(decorated_binding(&s.spirv, 128 + 0x80 / 8));
    assert!(decorated_binding(&s.spirv, 80), "no base table");
}

/// A pair made by `IMAD.WIDE.U32` from a c[0] base is that base plus an
/// offset.
#[test]
fn compute_loads_through_a_wide_product_plus_a_base_use_the_base_descriptor() {
    let s = run(
        &[hex_word(IMAD_WIDE_R10_C0_270), hex_word(LDG_U16_R9_R10_6)],
        &[
            "IMAD.WIDE.U32 R10, R0, R11, c[0x0][0x270]",
            "LDG.E.U16 R9, [R10.64+0x6]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x270]);
    assert!(!has_psb(&s));
}

/// A compute base pair whose high word is not the next c[0] word keeps
/// the buffer device address.
#[test]
fn compute_loads_through_other_pairs_keep_the_address() {
    let s = run(&[hex_word(UIADD3_UR4_UP0_24), hex_word(LDG_R0_UR4_24)], &[]);
    assert!(compute_bases(&s).is_empty());
    assert!(has_psb(&s));
}

/// `ULDC.64 UR6, c[0x0][0x90]`.
const ULDC64_UR6_C0_90: &str = "b97a060000240000000a000000e40f00";
/// `UIADD3 UR6, UP0, UR6, 0xc, URZ`.
const UIADD3_UR6_UP0_C: &str = "907806060c0000003fe0f10f00e40f00";
/// `UIADD3.X UR7, URZ, UR7, URZ, UP0, !UPT`.
const UIADD3X_UR7_UP0: &str = "9072073f070000003fe47f0800e20f00";
/// `MOV R39, UR7`.
const MOV_R39_UR7: &str = "027c270007000000000f000800c62f00";
/// `MOV R38, UR6`.
const MOV_R38_UR6: &str = "027c260006000000000f000800c60f00";
/// `MOV R38, UR4`.
const MOV_R38_UR4: &str = "027c260004000000000f000800c60f00";
/// `@P0 ATOMG.E.ADD.STRONG.GPU PT, R44, [R38], R11`.
const ATOMG_R44_R38: &str = "a8032c260b00000000e11e0000a80e00";
/// `@P0 RED.E.MAX.STRONG.GPU [R38+-0xc], R15`.
const RED_R38_M_C: &str = "8e0900260ff4ffff00e1100100e20100";

/// Atomics through a register pair copied (`MOV`) from a uniform pair
/// that holds a compute base plus a constant go through the base's
/// descriptor, as an access through the uniform pair does: the program
/// writes only the bound base, not memory anywhere.
#[test]
fn compute_atomics_through_a_copied_base_pair_use_the_base_descriptor() {
    let s = run(
        &[
            hex_word(ULDC64_UR6_C0_90),
            hex_word(UIADD3_UR6_UP0_C),
            hex_word(UIADD3X_UR7_UP0),
            hex_word(MOV_R39_UR7),
            hex_word(MOV_R38_UR6),
            hex_word(ATOMG_R44_R38),
            hex_word(RED_R38_M_C),
        ],
        &[
            "ULDC.64 UR6, c[0x0][0x90]",
            "UIADD3 UR6, UP0",
            "UIADD3.X UR7",
            "MOV R39, UR7",
            "MOV R38, UR6",
            "ATOMG.E.ADD",
            "RED.E.MAX",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x90]);
    assert!(s.interface.bound_stores);
    assert!(!s.interface.global_store, "a store through a built address");
}

/// `UMOV UR6, 0xc`.
const UMOV_UR6_C: &str = "827806000c0000000000000000e40f00";
/// `ULDC.64 UR4, c[0x0][0x60]`.
const ULDC64_UR4_C0_60: &str = "b97a040000180000000a000000e40f00";
/// `UIADD3 UR4, UP0, UR6, UR4, URZ`.
const UIADD3_UR4_UP0_UR6_UR4: &str = "90720406040000003fe0f10f00e40f00";
/// `ULDC.64 UR8, c[0x0][0x70]`.
const ULDC64_UR8_C0_70: &str = "b97a0800001c0000000a000000e20f00";
/// `UIADD3.X UR5, URZ, UR5, URZ, UP0, !UPT`.
const UIADD3X_UR5_UP0_B: &str = "9072053f050000003fe47f0800c40f00";
/// `UIADD3 UR6, UP1, UR6, UR8, URZ`.
const UIADD3_UR6_UP1_UR6_UR8: &str = "90720606080000003fe0f30f00c80f00";
/// `UIADD3.X UR7, URZ, UR9, URZ, UP1, !UPT`.
const UIADD3X_UR7_UR9_UP1: &str = "9072073f090000003fe4ff0800c60f00";
/// `ATOMG.E.ADD.STRONG.GPU PT, R21, [UR4], R12`.
const ATOMG_R21_UR4: &str = "a87915ff0c00000044e11e0800ac1e00";
/// `ATOMG.E.ADD.STRONG.GPU PT, R22, [UR6], R20`.
const ATOMG_R22_UR6: &str = "a87916ff1400000046e11e0800e22e00";

/// A compute base plus a constant the compiler put in a uniform register
/// (`UMOV`), on either side of the `UIADD3`, is a base route as an
/// immediate constant is.
#[test]
fn compute_atomics_through_a_base_plus_a_register_constant_use_the_base_descriptor() {
    let s = run(
        &[
            hex_word(UMOV_UR6_C),
            hex_word(ULDC64_UR4_C0_60),
            hex_word(UIADD3_UR4_UP0_UR6_UR4),
            hex_word(ULDC64_UR8_C0_70),
            hex_word(UIADD3X_UR5_UP0_B),
            hex_word(UIADD3_UR6_UP1_UR6_UR8),
            hex_word(UIADD3X_UR7_UR9_UP1),
            hex_word(ATOMG_R21_UR4),
            hex_word(ATOMG_R22_UR6),
        ],
        &[
            "UMOV UR6, 0xc",
            "ULDC.64 UR4, c[0x0][0x60]",
            "UIADD3 UR4, UP0, UR6, UR4",
            "ULDC.64 UR8, c[0x0][0x70]",
            "UIADD3.X UR5",
            "UIADD3 UR6, UP1, UR6, UR8",
            "UIADD3.X UR7, URZ, UR9",
            "[UR4]",
            "[UR6]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x60, 0x70]);
    assert!(s.interface.bound_stores);
    assert!(!s.interface.global_store, "a store through a built address");
}

/// `LOP3.LUT P4, RZ, R8, 0x8, RZ, 0xc0, !PT`.
const LOP3_P4_R8_8: &str = "1278ff0808000000ffc0880700c40f00";
/// `@P4 LEA R2, P5, R5, c[0x0][0x110], 0x2`.
const LEA_P4_R2_P5_C0_110: &str = "114a020500440000ff108a0700e20f00";
/// `@P4 IMAD.X R3, RZ, RZ, c[0x0][0x114], P5`.
const IMADX_P4_R3_C0_114: &str = "244603ff00450000ff068e0200e20f00";
/// `@P4 STG.E.STRONG.SM [R2], R9`.
const STG_P4_R2_R9: &str = "864300020900000000a9100000e80100";
/// `@!P4 STG.E.STRONG.SM [R2], R9`.
const STG_NP4_R2_R9: &str = "86c300020900000000a9100000e80100";

/// A base pair built under a guard, stored through under the same guard
/// with the guard predicate unchanged, is the base plus an offset: the
/// store goes through the base's descriptor. Under another guard the pair
/// may hold an older value, so the store keeps the address.
#[test]
fn compute_stores_through_a_base_pair_built_under_their_guard_use_the_base_descriptor() {
    let prog = |store: &str| {
        run(
            &[
                hex_word(LOP3_P4_R8_8),
                hex_word(LEA_P4_R2_P5_C0_110),
                hex_word(IMADX_P4_R3_C0_114),
                hex_word(store),
            ],
            &["LOP3.LUT P4", "@P4 LEA R2, P5", "@P4 IMAD.X R3", "STG.E"],
        )
    };
    let s = prog(STG_P4_R2_R9);
    assert_eq!(compute_bases(&s), vec![0x110]);
    assert!(s.interface.bound_stores);
    assert!(!s.interface.global_store, "a store through a built address");
    let s = prog(STG_NP4_R2_R9);
    assert!(compute_bases(&s).is_empty());
    assert!(s.interface.global_store);
}

/// A register pair whose words copy two different uniform pairs is no
/// base: its atomics keep the buffer device address.
#[test]
fn compute_atomics_through_a_mixed_copied_pair_keep_the_address() {
    let s = run(
        &[
            hex_word(ULDC64_UR6_C0_90),
            hex_word(MOV_R39_UR7),
            hex_word(MOV_R38_UR4),
            hex_word(ATOMG_R44_R38),
        ],
        &["ULDC.64 UR6", "MOV R39, UR7", "MOV R38, UR4", "ATOMG.E.ADD"],
    );
    assert!(compute_bases(&s).is_empty());
    assert!(s.interface.global_store);
}

/// `ULDC.64 UR14, c[0x0][0x10]`.
const ULDC64_UR14_C0_10: &str = "b97a0e0000040000000a000000c40f00";
/// `UIADD3 UR20, UP0, UR11, UR14, URZ`.
const UIADD3_UR20_UP0_UR11_UR14: &str = "9072140b0e0000003fe0f10f00e40f00";
/// `@UP2 UIADD3 UR20, UP0, UR11, UR14, URZ`.
const UIADD3_UP2_UR20_UP0_UR11_UR14: &str = "9022140b0e0000003fe0f10f00e40f00";
/// `UIADD3 UR14, UP0, UR11, UR14, URZ`.
const UIADD3_UR14_UP0_UR11_UR14: &str = "90720e0b0e0000003fe0f10f00e40f00";
/// `UIADD3 UR8, UR11, 0x10, URZ`.
const UIADD3_UR8_UR11_10: &str = "9078080b100000003fe0ff0f00e40f00";
/// `UIADD3 UR8, UP1, UR8, UR14, URZ`.
const UIADD3_UR8_UP1_UR8_UR14: &str = "907208080e0000003fe0f30f00c80f00";
/// `UIADD3.X UR21, URZ, UR15, URZ, UP0, !UPT`.
const UIADD3X_UR21_UR15_UP0: &str = "9072153f0f0000003fe47f0800e40f00";
/// `UIADD3.X UR21, URZ, UR15, URZ, UP1, !UPT`.
const UIADD3X_UR21_UR15_UP1: &str = "9072153f0f0000003fe4ff0800e20f00";
/// `UIADD3.X UR9, URZ, UR15, URZ, UP1, !UPT`.
const UIADD3X_UR9_UR15_UP1: &str = "9072093f0f0000003fe4ff0800e20f00";
/// `UIADD3.X UR9, URZ, UR15, URZ, UP0, !UPT`.
const UIADD3X_UR9_UR15_UP0: &str = "9072093f0f0000003fe47f0800e40f00";
/// `UIADD3 UR4, UR7, UR4, URZ`.
const UIADD3_UR4_UR7_UR4: &str = "90720407040000003fe0ff0f00e20f00";
/// `ULEA UR8, UP0, UR4, UR14, 0x1`.
const ULEA_UR8_UP0_UR4_UR14: &str = "917208040e0000003f08800f00c60f00";
/// `UMOV UR16, UR14`.
const UMOV_UR16_UR14: &str = "827c10000e0000000000000800e40f00";
/// `UMOV UR17, UR15`.
const UMOV_UR17_UR15: &str = "827c11000f0000000000000800e40f00";
/// `UIADD3 UR20, UP0, UR11, UR16, URZ`.
const UIADD3_UR20_UP0_UR11_UR16: &str = "9072140b100000003fe0f10f00e40f00";
/// `UIADD3.X UR21, URZ, UR17, URZ, UP0, !UPT`.
const UIADD3X_UR21_UR17_UP0: &str = "9072153f110000003fe47f0800e40f00";
/// `STG.E.STRONG.SM [R68.U32+UR20], R1`.
const STG_R68_UR20: &str = "867900440100000014a9100800e20100";
/// `STG.E.STRONG.SM [R68.U32+UR8], R49`.
const STG_R68_UR8: &str = "867900443100000008a9100800e80100";
/// `STG.E.STRONG.SM [R68.U32+UR14], R1`.
const STG_R68_UR14: &str = "86790044010000000ea9100800e20100";

/// Stores at a compute base plus a 32-bit uniform value that is no
/// constant, added with its carry into the high word (`UIADD3` of any
/// uniform register, also one the program computed, or `ULEA`), plus a
/// thread's 32-bit register, go through the base's descriptor: the
/// address is the base plus two offsets below 4 GiB each, in the base's
/// pool as a store past one offset is.
#[test]
fn compute_stores_at_a_base_plus_a_uniform_value_use_the_base_descriptor() {
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UIADD3_UR20_UP0_UR11_UR14),
            hex_word(UIADD3_UR8_UR11_10),
            hex_word(UIADD3X_UR21_UR15_UP0),
            hex_word(UIADD3_UR8_UP1_UR8_UR14),
            hex_word(UIADD3X_UR9_UR15_UP1),
            hex_word(STG_R68_UR20),
            hex_word(STG_R68_UR8),
        ],
        &[
            "ULDC.64 UR14, c[0x0][0x10]",
            "UIADD3 UR20, UP0, UR11, UR14",
            "UIADD3 UR8, UR11, 0x10",
            "UIADD3.X UR21, URZ, UR15, URZ, UP0",
            "UIADD3 UR8, UP1, UR8, UR14",
            "UIADD3.X UR9, URZ, UR15, URZ, UP1",
            "[R68.U32+UR20]",
            "[R68.U32+UR8]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x10]);
    assert!(s.interface.bound_stores);
    assert!(!s.interface.global_store, "a store through a built address");
    assert!(!s.interface.unranged_stores);
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UIADD3_UR4_UR7_UR4),
            hex_word(ULEA_UR8_UP0_UR4_UR14),
            hex_word(UIADD3X_UR9_UR15_UP0),
            hex_word(STG_R68_UR8),
        ],
        &[
            "ULDC.64 UR14",
            "UIADD3 UR4, UR7, UR4",
            "ULEA UR8, UP0, UR4, UR14, 0x1",
            "UIADD3.X UR9, URZ, UR15, URZ, UP0",
            "[R68.U32+UR8]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x10]);
    assert!(!s.interface.global_store, "a store through a built address");
}

/// `UIADD3 UR12, UP0, UR11, UR14, URZ`.
const UIADD3_UR12_UP0_UR11_UR14: &str = "90720c0b0e0000003fe0f10f00e40f00";
/// `UIADD3.X UR13, URZ, UR15, URZ, UP0, !UPT`.
const UIADD3X_UR13_UR15_UP0: &str = "90720d3f0f0000003fe47f0800e40f00";
/// `UIMAD.WIDE.U32 UR10, UR16, -0x55555555, URZ`.
const UIMAD_WIDE_UR10: &str = "a5780a10abaaaaaa3f008e0f00e20f00";
/// `STG.E.STRONG.SM [R68.U32+UR12], R1`.
const STG_R68_UR12: &str = "86790044010000000ca9100800e20100";

/// A `UIMAD.WIDE` writes its pair only: a base pair in the two uniform
/// registers after it still reaches a store past it.
#[test]
fn a_uniform_wide_multiply_leaves_the_next_pair_a_base() {
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UIADD3_UR12_UP0_UR11_UR14),
            hex_word(UIADD3X_UR13_UR15_UP0),
            hex_word(UIMAD_WIDE_UR10),
            hex_word(STG_R68_UR12),
        ],
        &[
            "ULDC.64 UR14",
            "UIADD3 UR12, UP0, UR11, UR14",
            "UIADD3.X UR13, URZ, UR15",
            "UIMAD.WIDE.U32 UR10",
            "[R68.U32+UR12]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x10]);
    assert!(!s.interface.global_store, "a store through a built address");
}

/// A base pair copied by `UMOV` before the add is the base as the loaded
/// pair is.
#[test]
fn compute_stores_at_a_copied_base_plus_a_uniform_value_use_the_base_descriptor() {
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UMOV_UR16_UR14),
            hex_word(UMOV_UR17_UR15),
            hex_word(UIADD3_UR20_UP0_UR11_UR16),
            hex_word(UIADD3X_UR21_UR17_UP0),
            hex_word(STG_R68_UR20),
        ],
        &[
            "ULDC.64 UR14",
            "UMOV UR16, UR14",
            "UMOV UR17, UR15",
            "UIADD3 UR20, UP0, UR11, UR16",
            "UIADD3.X UR21, URZ, UR17",
            "[R68.U32+UR20]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x10]);
    assert!(!s.interface.global_store, "a store through a built address");
}

/// A uniform value added to the base's low word without its carry into
/// the high word, a high word that takes the carry of another add, and
/// an add under a guard are no base plus offset: the stores keep the
/// address.
#[test]
fn compute_stores_at_a_base_plus_a_uniform_value_without_its_carry_keep_the_address() {
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UIADD3_UR14_UP0_UR11_UR14),
            hex_word(STG_R68_UR14),
        ],
        &[
            "ULDC.64 UR14",
            "UIADD3 UR14, UP0, UR11, UR14",
            "[R68.U32+UR14]",
        ],
    );
    assert!(compute_bases(&s).is_empty());
    assert!(s.interface.global_store);
    assert!(s.interface.unranged_stores);
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UIADD3_UR20_UP0_UR11_UR14),
            hex_word(UIADD3_UR8_UP1_UR8_UR14),
            hex_word(UIADD3X_UR21_UR15_UP1),
            hex_word(STG_R68_UR20),
        ],
        &[
            "ULDC.64 UR14",
            "UIADD3 UR20, UP0",
            "UIADD3 UR8, UP1",
            "UIADD3.X UR21, URZ, UR15, URZ, UP1",
            "[R68.U32+UR20]",
        ],
    );
    assert!(compute_bases(&s).is_empty());
    assert!(s.interface.global_store);
    let s = run(
        &[
            hex_word(ULDC64_UR14_C0_10),
            hex_word(UIADD3_UP2_UR20_UP0_UR11_UR14),
            hex_word(UIADD3X_UR21_UR15_UP0),
            hex_word(STG_R68_UR20),
        ],
        &[
            "ULDC.64 UR14",
            "@UP2 UIADD3 UR20, UP0",
            "UIADD3.X UR21",
            "[R68.U32+UR20]",
        ],
    );
    assert!(compute_bases(&s).is_empty());
    assert!(s.interface.global_store);
}

/// Plain loads and stores, sub-word stores and atomics through addresses no
/// route takes, in a graphics stage, all look the address up in the pool
/// index and none scans the slots.
#[test]
fn graphics_accesses_off_the_slot_routes_search_the_pools_not_the_slots() {
    let s = staged(SPH_FRAGMENT, &[ldg(SIZE_S16, 2, 4, 2)], &["S16"]);
    assert!(searches(&s), "sub-word load");
    let s = staged(SPH_FRAGMENT, &[stg(SIZE_U8, 4, 1, 2)], &["STG.E.EF.U8"]);
    assert!(searches(&s), "sub-word store");
    let red = word(
        0x18e,
        1,
        &[
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (87, 3, 0),
            (90, 1, 1),
        ],
    );
    let s = staged(SPH_FRAGMENT, &[red], &["RED.E.ADD"]);
    assert!(searches(&s), "atomic");
    assert!(spirv_ops(&s.spirv).contains(&234));
}

#[test]
fn compute_accesses_off_the_routes_search_the_pools() {
    let s = run(&[ldg(SIZE_S16, 2, 4, 2)], &["S16"]);
    assert!(s.interface.storage_slots.is_empty());
    assert!(s.interface.pools);
    assert!(searches_pools(&s));
}

/// Whether the program searches the pool table: the table and the array
/// at set 4, a NonUniform access chain, and the buffer device address
/// only on the miss.
fn searches_pools(s: &relift_gpu_nv::translate::Shader) -> bool {
    let set4: Vec<u32> = insts(&s.spirv, DECORATE)
        .iter()
        .filter(|d| d[2] == 34 && d[3] == 4)
        .map(|d| d[1])
        .collect();
    let bound = |b: u32| {
        insts(&s.spirv, DECORATE)
            .iter()
            .any(|d| d[2] == DECO_BINDING && d[3] == b && set4.contains(&d[1]))
    };
    bound(0) && bound(1) && insts(&s.spirv, DECORATE).iter().any(|d| d[2] == 5300) && has_psb(s)
}

/// The access chains into the pool pieces' descriptor array (set 4
/// binding 0).
fn pool_piece_chains(s: &relift_gpu_nv::translate::Shader) -> usize {
    let decos = insts(&s.spirv, DECORATE);
    let set4: Vec<u32> = decos
        .iter()
        .filter(|d| d[2] == 34 && d[3] == 4)
        .map(|d| d[1])
        .collect();
    let arrays: Vec<u32> = decos
        .iter()
        .filter(|d| d[2] == DECO_BINDING && d[3] == 0 && set4.contains(&d[1]))
        .map(|d| d[1])
        .collect();
    insts(&s.spirv, 65)
        .iter()
        .filter(|a| arrays.contains(&a[3]))
        .count()
}

/// RADV needs no NVIDIA pool-descriptor workaround for indirect vertex and fragment
/// reads. Stores still need the pool route and its write tracking.
#[test]
fn radv_indirect_graphics_reads_use_the_device_address() {
    for stage in [SPH_FRAGMENT, SPH_VERTEX] {
        let shader = |host, op: [u8; 16]| {
            let mut b = vec![0; 128];
            b[..4].copy_from_slice(&stage.to_le_bytes());
            b.extend(op);
            finish(&mut b);
            let o = Options {
                host,
                ..Options::default()
            };
            translate_with(&relift_gpu_sm86::program::parse(&b), &o).unwrap()
        };
        let load = ldg(SIZE_32, 2, 4, 0);
        let caps = relift_gpu_nv::translate::DeviceCaps::from_json(include_str!("caps/radv.json"))
            .unwrap();
        let s = shader(HostProfile::from_device("device", &caps), load);
        assert!(s.interface.global_memory && !s.interface.pools);
        assert!(has_psb(&s) && s.interface.unranged_loads);
        assert_eq!(pool_piece_chains(&s), 0);
        assert!(searches_pools(&shader(HostProfile::nvidia(), load)));
        assert!(searches_pools(&shader(
            HostProfile::radv(),
            stg(SIZE_32, 4, 0, 2)
        )));
    }
}

/// The fast page walk and its sparse overflow search share a single descriptor access.
#[test]
fn graphics_accesses_have_a_sparse_page_fallback() {
    let s = staged(SPH_FRAGMENT, &[ldg(SIZE_S16, 2, 4, 2)], &["S16"]);
    assert!(searches_pools(&s));
    assert_eq!(pool_piece_chains(&s), 1);
    assert_eq!(
        insts(&s.spirv, 246).len(),
        2,
        "entry walk and sparse lookup"
    );
    let index_words = relift_gpu_nv::translate::POOL_INDEX_WORDS;
    let k = insts(&s.spirv, 43)
        .iter()
        .find(|c| c.len() == 4 && c[3] == index_words)
        .map(|c| c[2]);
    let k = k.expect("the index size constant");
    assert!(insts(&s.spirv, 128).iter().any(|a| a[3] == k || a[4] == k));
}

#[test]
fn a_graphics_page_miss_uses_an_inline_sparse_search() {
    for stage in [SPH_FRAGMENT, SPH_VERTEX] {
        let s = staged(stage, &[ldg(SIZE_32, 2, 4, 0)], &[""]);
        let calls = insts(&s.spirv, 57);
        assert_eq!(calls.len(), 1);
        let functions = insts(&s.spirv, 54);
        let sparse_search = functions.iter().find(|f| f[2] == calls[0][3]).unwrap();
        assert_eq!(sparse_search[3] & 3, 1, "sparse page search must inline");
    }
}

#[test]
fn graphics_accesses_share_one_page_cache() {
    let one = staged(SPH_FRAGMENT, &[ldg(SIZE_32, 2, 4, 0)], &[""]);
    let two = staged(
        SPH_FRAGMENT,
        &[ldg(SIZE_32, 2, 4, 0), ldg(SIZE_32, 2, 4, 0x10)],
        &["", ""],
    );
    assert_eq!(insts(&one.spirv, 246).len(), 2);
    assert_eq!(insts(&two.spirv, 246).len(), 3, "one shared sparse search");
    assert_eq!(pool_piece_chains(&two), 2);

    let code: Vec<_> = instructions(&two.spirv).collect();
    let opcode = |i: &[u32]| i[0] & 0xffff;
    let def = |op, id| code.iter().copied().find(|i| opcode(i) == op && i[2] == id);
    let block = |label| {
        let at = code
            .iter()
            .position(|i| opcode(i) == 248 && i[1] == label)
            .unwrap();
        code[at + 1..]
            .iter()
            .copied()
            .take_while(move |i| !matches!(opcode(i), 248 | 56))
    };
    let checks: Vec<_> = code
        .windows(2)
        .filter_map(|pair| {
            let [merge, branch] = [pair[0], pair[1]];
            if opcode(merge) != 247 || opcode(branch) != 250 {
                return None;
            }
            let both = def(167, branch[1])?;
            let high = def(170, both[3])?;
            let within = def(176, both[4])?;
            let low = def(130, within[3])?;
            Some((merge[1], branch[2], [high[4], low[4], within[4]]))
        })
        .collect();
    let [
        (first_merge, first_hit, first_tag),
        (_, second_hit, second_tag),
    ] = checks.as_slice()
    else {
        panic!("expected one page cache check per load");
    };
    assert_eq!(constant(&two.spirv, first_tag[2]), Some(0));

    let offset = block(*second_hit).find(|i| opcode(i) == 128).unwrap();
    let slot = block(*second_hit).find(|i| opcode(i) == 62).unwrap();
    let [high, low, len] = *second_tag;
    let shared = [high, low, len, slot[2], offset[4]];
    let first_walk_cache: std::collections::BTreeSet<_> = block(*first_merge)
        .take_while(|i| opcode(i) == 245)
        .filter(|phi| {
            phi[3..].as_chunks::<2>().0.iter().any(|in_edge| {
                in_edge[1] == *first_hit && constant(&two.spirv, in_edge[0]) == Some(0)
            }) && phi[3..]
                .as_chunks::<2>()
                .0
                .iter()
                .any(|in_edge| in_edge[1] != *first_hit && def(169, in_edge[0]).is_some())
        })
        .map(|i| i[2])
        .collect();
    assert_eq!(first_walk_cache.len(), 5);
    assert_eq!(
        shared
            .into_iter()
            .collect::<std::collections::BTreeSet<_>>(),
        first_walk_cache,
        "second load must reuse the first load's cached tag, slot and offset"
    );
}

/// Graphics accesses no route takes search the pools in every kind of
/// access: a load, a sub-word store and an atomic.
#[test]
fn graphics_slot_misses_search_the_pools() {
    let s = staged(SPH_FRAGMENT, &[ldg(SIZE_S16, 2, 4, 2)], &["S16"]);
    assert!(searches(&s) && searches_pools(&s));
    let s = staged(SPH_FRAGMENT, &[stg(SIZE_U8, 4, 1, 2)], &["STG.E.EF.U8"]);
    assert!(searches(&s) && searches_pools(&s));
    let red = word(
        0x18e,
        1,
        &[
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (87, 3, 0),
            (90, 1, 1),
        ],
    );
    let s = staged(SPH_FRAGMENT, &[red], &["RED.E.ADD"]);
    assert!(searches_pools(&s));
}

/// Where guest memory is mirrored, a graphics store marks its pages on
/// every path, so one that goes through a slot or pool descriptor is
/// copied back too: two marks (first and last byte) on each of the two
/// paths (the page table's piece and its no-piece address).
#[test]
fn stores_through_slots_and_pools_mark_their_pages() {
    use relift_gpu_nv::translate::{HostProfile, Options};
    let h = HostProfile::presets()
        .into_iter()
        .find(|h| h.mirror_writes && h.bda)
        .expect("a mirroring preset");
    let mut b: Vec<u8> = [0u32; 32]
        .iter()
        .enumerate()
        .flat_map(|(k, _)| if k == 0 { SPH_FRAGMENT } else { 0 }.to_le_bytes())
        .collect();
    b.extend(stg(SIZE_32, 4, 8, 2));
    finish(&mut b);
    let p = relift_gpu_sm86::program::parse(&b);
    let o = Options {
        host: h,
        ..Options::default()
    };
    let s = common::translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    assert!(s.interface.marks_written_pages);
    let marks = spirv_ops(&s.spirv).iter().filter(|&&o| o == 241).count();
    assert_eq!(marks, 4, "page marks");
}

/// A store and an atomic through a built address: where guest memory is
/// mirrored each marks the pages of its first and last byte and the program
/// records no unmarked path; elsewhere nothing marks and the program names
/// the paths whose writes do not (the address path in compute; pools and
/// the address in a graphics stage).
#[test]
fn stores_and_atomics_through_built_addresses_mark_where_memory_is_mirrored() {
    use relift_gpu_nv::translate::{HostProfile, Options, UNMARKED_ADDRESS, UNMARKED_POOL};
    let atom = word(
        0x1a8,
        1,
        &[
            (16, 8, 6),
            (24, 8, 4),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (81, 3, 7),
            (87, 4, 2),
        ],
    );
    let compute: Vec<u8> = [stg(SIZE_32, 4, 0x30, 2), atom]
        .iter()
        .flatten()
        .copied()
        .collect();
    let mut fragment: Vec<u8> = [0u32; 32]
        .iter()
        .enumerate()
        .flat_map(|(k, _)| if k == 0 { SPH_FRAGMENT } else { 0 }.to_le_bytes())
        .collect();
    fragment.extend(&compute);
    let mut seen = [false; 2];
    for code in [compute, fragment] {
        let mut b = code;
        finish(&mut b);
        let p = relift_gpu_sm86::program::parse(&b);
        for h in HostProfile::presets().into_iter().filter(|h| h.bda) {
            let mirrored = h.mirror_writes;
            seen[usize::from(mirrored)] = true;
            let name = h.name.clone();
            let o = Options {
                host: h,
                ..Options::default()
            };
            let s = common::translate_with(&p, &o).unwrap_or_else(|e| panic!("{name}: {e}"));
            let i = &s.interface;
            assert!(i.global_store, "{name}");
            let marks = spirv_ops(&s.spirv).iter().filter(|&&o| o == 241).count();
            if mirrored {
                assert!(i.marks_written_pages, "{name}");
                assert_eq!(i.unmarked_stores, 0, "{name}");
                assert_eq!(marks, 8, "{name} page marks");
            } else {
                assert!(!i.marks_written_pages, "{name}");
                let paths = UNMARKED_ADDRESS | UNMARKED_POOL;
                assert_eq!(i.unmarked_stores, paths, "{name}");
                assert_eq!(marks, 0, "{name} page marks");
            }
        }
    }
    assert_eq!(seen, [true, true], "mirroring and importing presets");
}

/// A store through a compute base and an atomic through a graphics storage
/// slot go through their descriptors: where guest memory is mirrored each
/// marks the pages of its first and last byte and records its writes as
/// marked, so the runtime reads back the marked pages of the binding, not
/// all of it; elsewhere nothing marks and the record says so. Neither
/// counts as a store through a built address.
#[test]
fn stores_and_atomics_through_slots_and_bases_mark_where_memory_is_mirrored() {
    use relift_gpu_nv::translate::{HostProfile, Options};
    let red = word(
        0x18e,
        1,
        &[
            (24, 8, 16),
            (32, 8, 2),
            (40, 24, 8),
            (72, 1, 1),
            (87, 3, 0),
            (90, 1, 1),
        ],
    );
    let compute: Vec<u8> = [uldc64(6, 0x80), hex_word(STG_R13_UR6_R14)]
        .iter()
        .flatten()
        .copied()
        .collect();
    let mut fragment: Vec<u8> = [0u32; 32]
        .iter()
        .enumerate()
        .flat_map(|(k, _)| if k == 0 { SPH_FRAGMENT } else { 0 }.to_le_bytes())
        .collect();
    for w in [
        hex_word(LEA_R16_P0_C0_560),
        hex_word(IADD3X_R17_P0_C0_564),
        red,
    ] {
        fragment.extend(w);
    }
    let mut seen = [false; 2];
    for (code, graphics) in [(compute, false), (fragment, true)] {
        let mut b = code;
        finish(&mut b);
        let p = relift_gpu_sm86::program::parse(&b);
        for h in HostProfile::presets().into_iter().filter(|h| h.bda) {
            let mirrored = h.mirror_writes;
            seen[usize::from(mirrored)] = true;
            let name = h.name.clone();
            let o = Options {
                host: h,
                ..Options::default()
            };
            let s = common::translate_with(&p, &o).unwrap_or_else(|e| panic!("{name}: {e}"));
            let i = &s.interface;
            if graphics {
                assert_eq!(slots_of(&s), vec![5], "{name}");
            } else {
                assert_eq!(compute_bases(&s), vec![0x80], "{name}");
            }
            assert!(
                !has_psb(&s) || mirrored,
                "{name}: only the marks use addresses"
            );
            assert!(i.bound_stores, "{name}");
            assert!(!i.global_store, "{name}");
            assert_eq!(i.bound_stores_marked, mirrored, "{name}");
            assert_eq!(i.word_mask, mirrored && !graphics, "{name}");
            let marks = spirv_ops(&s.spirv).iter().filter(|&&o| o == 241).count();
            let expect = match (mirrored, graphics) {
                (false, _) => 0,
                (true, true) => 2,
                (true, false) => 3,
            };
            assert_eq!(marks, expect, "{name} page and word marks");
        }
    }
    assert_eq!(seen, [true, true], "mirroring and importing presets");
}

const ORDER_CONSTANT: u64 = 4;
const OP_VARIABLE: u32 = 59;
const OP_TYPE_POINTER: u32 = 32;
const OP_MEMBER_DECORATE: u32 = 72;
const DECO_RESTRICT: u32 = 19;
const DECO_ALIASED: u32 = 20;
const DECO_NON_WRITABLE: u32 = 24;

/// How the storage buffer at `binding` is decorated: its blocks' member
/// `NonWritable`, and its variables `Restrict` in place of `Aliased`.
#[derive(Debug, PartialEq, Eq, Clone, Copy)]
enum Ro {
    /// Writable and `Aliased`.
    No,
    /// `NonWritable`, still `Aliased` (a program that writes guest memory).
    NonWritable,
    /// `NonWritable` and `Restrict` (a program that writes no guest memory).
    Restrict,
}

/// The decoration of the storage buffer at `binding`. Panics on a binding
/// with no variable, one partly decorated, or variables that disagree.
fn ro_state(words: &[u32], binding: u32) -> Ro {
    let decos = insts(words, DECORATE);
    let vars: Vec<u32> = decos
        .iter()
        .filter(|d| d[2] == DECO_BINDING && d[3] == binding)
        .map(|d| d[1])
        .collect();
    assert!(!vars.is_empty(), "no binding {binding}");
    let has = |v: u32, k: u32| decos.iter().any(|d| d[1] == v && d[2] == k);
    let ptrs = insts(words, OP_TYPE_POINTER);
    let members = insts(words, OP_MEMBER_DECORATE);
    let states: Vec<Ro> = vars
        .iter()
        .map(|&v| {
            let var = insts(words, OP_VARIABLE)
                .into_iter()
                .find(|i| i[2] == v)
                .expect("the variable");
            let ty = ptrs.iter().find(|p| p[1] == var[1]).expect("its type")[3];
            let block = insts(words, 28)
                .into_iter()
                .chain(insts(words, 29))
                .find(|a| a[1] == ty)
                .map_or(ty, |a| a[2]);
            let nw = members
                .iter()
                .any(|m| m[1] == block && m[2] == 0 && m[3] == DECO_NON_WRITABLE);
            let restrict = has(v, DECO_RESTRICT);
            assert_eq!(
                restrict,
                !has(v, DECO_ALIASED),
                "binding {binding}: Restrict and Aliased together or neither"
            );
            assert!(
                nw || !restrict,
                "binding {binding}: Restrict without NonWritable"
            );
            match (nw, restrict) {
                (false, _) => Ro::No,
                (true, false) => Ro::NonWritable,
                (true, true) => Ro::Restrict,
            }
        })
        .collect();
    assert!(
        states.iter().all(|&s| s == states[0]),
        "binding {binding} mixed"
    );
    states[0]
}

/// Whether the storage buffer at `binding` is read-only (`NonWritable`).
fn read_only(words: &[u32], binding: u32) -> bool {
    ro_state(words, binding) != Ro::No
}

/// The compute base binding of c[0] byte `off`.
fn base(off: u32) -> u32 {
    128 + off / 8
}

/// In a program that writes no guest memory, every base it reads is
/// read-only (NonWritable, Restrict for Aliased), its loads of any order.
#[test]
fn a_binding_a_program_only_reads_is_non_writable() {
    let s = run(
        &[hex_word(ULDC64_UR4_C0_80), hex_word(LDG_R0_UR4_24)],
        &[
            "ULDC.64 UR4, c[0x0][0x80]",
            "LDG.E.STRONG.SM R0, [UR4+0x24]",
        ],
    );
    assert!(!s.interface.global_store);
    assert_eq!(ro_state(&s.spirv, base(0x80)), Ro::Restrict);
    let gpu = ordered(hex_word(LDG_R0_UR4_24), ORDER_STRONG_GPU);
    let s = run(
        &[hex_word(ULDC64_UR4_C0_80), gpu],
        &["ULDC.64", "STRONG.GPU"],
    );
    assert!(!insts(&s.spirv, OP_ATOMIC_LOAD).is_empty());
    assert!(read_only(&s.spirv, base(0x80)), "an atomic load reads");
}

/// A binding the program stores through stays writable and Aliased, and
/// so does a binding a plain load reads in a program that writes another.
#[test]
fn a_binding_with_a_store_stays_writable() {
    let s = run(
        &[
            uldc64(6, 0x80),
            hex_word(STG_R13_UR6_R14),
            uldc64(4, 0x88),
            hex_word(LDG_R0_UR4_24),
        ],
        &[
            "ULDC.64 UR6, c[0x0][0x80]",
            "STG.E.STRONG.SM [R13.U32+UR6], R14",
            "ULDC.64 UR4, c[0x0][0x88]",
            "LDG.E.STRONG.SM R0, [UR4+0x24]",
        ],
    );
    assert_eq!(compute_bases(&s), vec![0x80, 0x88]);
    assert!(!read_only(&s.spirv, base(0x80)), "the stored binding");
    assert!(
        !read_only(&s.spirv, base(0x88)),
        "a plain load beside a store"
    );
}

/// `LDG.E.CONSTANT` is the guest compiler's promise that nothing writes
/// the bytes while the program runs: a binding only such loads read is
/// read-only even in a program that stores through another binding, but
/// not one the program also stores through.
#[test]
fn a_binding_only_constant_loads_read_is_non_writable_beside_stores() {
    let ld = ordered(hex_word(LDG_R0_UR4_24), ORDER_CONSTANT);
    let s = run(
        &[
            uldc64(6, 0x80),
            hex_word(STG_R13_UR6_R14),
            uldc64(4, 0x88),
            ld,
        ],
        &["ULDC.64", "STG", "ULDC.64", "LDG.E.CONSTANT R0, [UR4+0x24]"],
    );
    assert!(!read_only(&s.spirv, base(0x80)));
    // the program writes guest memory: NonWritable only, never Restrict,
    // since the stored binding's runtime range may overlap this one's
    assert_eq!(ro_state(&s.spirv, base(0x88)), Ro::NonWritable);
    let s = run(
        &[
            uldc64(6, 0x80),
            hex_word(STG_R13_UR6_R14),
            uldc64(4, 0x80),
            ld,
        ],
        &["ULDC.64", "STG", "ULDC.64", "LDG.E.CONSTANT"],
    );
    assert_eq!(compute_bases(&s), vec![0x80]);
    assert!(
        !read_only(&s.spirv, base(0x80)),
        "stored and constant-loaded"
    );
}

/// In a graphics program the slot array is one binding: a constant load
/// through one slot beside a store through another keeps it writable,
/// and a constant load alone makes it read-only.
#[test]
fn the_slot_array_is_read_only_only_as_a_whole() {
    let s = staged(
        SPH_FRAGMENT,
        &[
            hex_word(LEA_R16_P0_C0_560),
            hex_word(IADD3X_R17_P0_C0_564),
            hex_word(LDG_R13_R16),
        ],
        &["LEA", "IADD3.X", "LDG.E.CONSTANT R13, [R16]"],
    );
    assert!(read_only(&s.spirv, 64));
    let s = staged(
        SPH_FRAGMENT,
        &[
            hex_word(LEA_R16_P0_C0_560),
            hex_word(IADD3X_R17_P0_C0_564),
            hex_word(LDG_R13_R16),
            uldc64(6, 0x550),
            hex_word(STG_R13_UR6_R14),
        ],
        &["LEA", "IADD3.X", "LDG.E.CONSTANT", "ULDC.64", "STG"],
    );
    assert_eq!(slots_of(&s), vec![4, 5]);
    assert!(!read_only(&s.spirv, 64));
}

/// `UMOV UR6, 0x1`.
const UMOV_UR6_1: &str = "82780600010000000000000000e20f00";
/// `ULDC.64 UR4, c[0x1][0x0]`.
const ULDC64_UR4_C1_0: &str = "b97a040000004000000a000000e40f00";
/// `ULDC.64 UR4, c[0x3][0x0]`.
const ULDC64_UR4_C3_0: &str = "b97a04000000c000000a000000e40f00";
/// `S2UR UR4, SR_CTAID.X`.
const S2UR_UR4_CTAID: &str = "c3790400000000000025000000240e00";
/// `ULDC.64 UR8, c[0x0][0x90]`.
const ULDC64_UR8_C0_90: &str = "b97a080000240000000a000000c40f00";
/// `UIMAD.WIDE.U32 UR4, UR6, UR8, UR4`.
const UIMAD_WIDE_UR4: &str = "a57204060800000004008e0f00e40f00";
/// `UIMAD UR6, UR6, UR9, URZ`.
const UIMAD_UR6_UR9: &str = "a4720606090000003f028e0f00c60f00";
/// `UIADD3 UR6, UR5, UR6, URZ`.
const UIADD3_UR6_UR5_UR6: &str = "90720605060000003fe0ff0f00e20f00";
/// `MOV R7, UR6`.
const MOV_R7_UR6: &str = "027c070006000000000f000800d00f00";
/// `MOV R6, UR4`.
const MOV_R6_UR4: &str = "027c060004000000000f000800c41f00";
/// `@P0 MOV R6, UR4`.
const P0_MOV_R6_UR4: &str = "020c060004000000000f000800c41f00";
/// `ATOMG.E.ADD.STRONG.GPU PT, R84, [R6], R83`.
const ATOMG_R84_R6: &str = "a87354065300000000e11e0000a20e00";
/// `RED.E.MAX.STRONG.GPU [R6+-0xc], R11`.
const RED_R6_M_C: &str = "8e7900060bf4ffff00e1100100e20100";

/// The append-counter atomics of a compute program at a c[0] base plus a
/// doubleword of bank `addend` (a `ULDC.64` of it, or another first
/// instruction), copied to R6, R7 by `MOV`s (`mov_lo`).
fn bank_sum_program(addend: &str, mov_lo: &str) -> relift_gpu_nv::translate::Shader {
    run(
        &[
            hex_word(UMOV_UR6_1),
            hex_word(addend),
            hex_word(ULDC64_UR8_C0_90),
            hex_word(UIMAD_WIDE_UR4),
            hex_word(UIMAD_UR6_UR9),
            hex_word(UIADD3_UR6_UR5_UR6),
            hex_word(MOV_R7_UR6),
            hex_word(mov_lo),
            hex_word(ATOMG_R84_R6),
            hex_word(RED_R6_M_C),
        ],
        &[
            "UMOV UR6, 0x1",
            "UR4",
            "ULDC.64 UR8, c[0x0][0x90]",
            "UIMAD.WIDE.U32 UR4, UR6, UR8, UR4",
            "UIMAD UR6, UR6, UR9, URZ",
            "UIADD3 UR6, UR5, UR6, URZ",
            "MOV R7, UR6",
            "MOV R6, UR4",
            "ATOMG.E.ADD",
            "RED.E.MAX",
        ],
    )
}

/// Atomics at a c[0] base plus a doubleword of bank 1, the same address
/// for every thread, still go through the buffer device address, and the
/// interface records the bytes they reach past that sum: from the lowest
/// constant offset (less the sub-word slack) to the highest plus 16.
#[test]
fn compute_atomics_at_a_base_plus_a_bank_word_record_their_range() {
    let s = bank_sum_program(ULDC64_UR4_C1_0, MOV_R6_UR4);
    let i = &s.interface;
    assert!(i.global_store);
    assert!(!i.unranged_stores, "{:?}", i.store_ranges);
    let r: Vec<_> = i
        .store_ranges
        .iter()
        .map(|(s, &r)| (s.c0, s.bank, s.offset, r))
        .collect();
    assert_eq!(r, vec![(0x90, 1, 0, (-0xc - 3, 15))]);
    let s = bank_sum_program(ULDC64_UR4_C3_0, MOV_R6_UR4);
    let r: Vec<_> = s.interface.store_ranges.keys().map(|s| s.bank).collect();
    assert_eq!(r, vec![3], "any bank's doubleword");
    assert!(!s.interface.unranged_stores);
}

/// A sum whose addend is not a constant bank doubleword (a block id), or
/// whose copy into the address pair runs only on some threads, has no
/// range: the program may write anywhere.
#[test]
fn compute_atomics_at_other_sums_have_no_range() {
    for (what, addend, mov) in [
        ("a per-block addend", S2UR_UR4_CTAID, MOV_R6_UR4),
        ("a guarded copy", ULDC64_UR4_C1_0, P0_MOV_R6_UR4),
    ] {
        let s = bank_sum_program(addend, mov);
        assert!(s.interface.global_store, "{what}");
        assert!(s.interface.unranged_stores, "{what}");
        assert!(s.interface.store_ranges.is_empty(), "{what}");
    }
}

/// The low word of the address pair copied once more from a register
/// (`MOV R28, R30` of `MOV R30, UR8`) is the same sum, so the atomic has
/// a range too; a second bank doubleword (c[0x1][0x8]) is its own sum.
#[test]
fn compute_atomics_at_a_bank_sum_copied_through_a_register_record_their_range() {
    let s = run(
        &[
            hex_word("82780700010000000000000000e20f00"),
            hex_word("b97a080000004000000a000000e40f00"),
            hex_word("b97a0c0000280000000a000000e40f00"),
            hex_word("a57208070c00000008008e0f00e40f00"),
            hex_word("a47207070d0000003f028e0f00c80f00"),
            hex_word("90720709070000003fe0ff0f00e20f00"),
            hex_word("027c1e0008000000000f000800e40f00"),
            hex_word("027c1d0007000000000f000800e40f00"),
            hex_word("02721c001e000000000f000000e40f00"),
            hex_word("a8731e1c1900000000e11e0000a21e00"),
        ],
        &[
            "UMOV UR7, 0x1",
            "ULDC.64 UR8, c[0x1][0x0]",
            "ULDC.64 UR12, c[0x0][0xa0]",
            "UIMAD.WIDE.U32 UR8, UR7, UR12, UR8",
            "UIMAD UR7, UR7, UR13, URZ",
            "UIADD3 UR7, UR9, UR7, URZ",
            "MOV R30, UR8",
            "MOV R29, UR7",
            "MOV R28, R30",
            "ATOMG.E.ADD",
        ],
    );
    let i = &s.interface;
    assert!(!i.unranged_stores);
    let r: Vec<_> = i
        .store_ranges
        .iter()
        .map(|(s, &r)| (s.c0, s.bank, s.offset, r))
        .collect();
    assert_eq!(r, vec![(0xa0, 1, 0, (-3, 15))]);
}

/// `UIADD3 UR4, UP0, UR4, -0x10, URZ`.
const UIADD3_UR4_UP0_M10: &str = "90780404f0ffffff3fe0f10f00e20f00";

/// `LDG.E.STRONG.SM R4, [UR4+off]` (the fragment slot load above).
fn ldg_ur4(off: u64) -> [u8; 16] {
    word(
        0x181,
        4,
        &[
            (16, 8, 4),
            (24, 8, 5),
            (32, 6, 4),
            (40, 24, off),
            (72, 1, 1),
            (73, 3, 6),
            (81, 3, 7),
            (91, 1, 1),
        ],
    )
}

/// `UIADD3` adds its 32-bit operands modulo 2^32 with the carry of their
/// unsigned sum, so `-0x10` (the word 0xfffffff0) with its carry into
/// the high word adds 0xfffffff0 to the base, not -16: an access right
/// at that pair is 0xfffffff0 bytes into fragment slot 2, and one 0x20
/// past it lies beyond the slot's first 4 GiB and keeps the address.
#[test]
fn a_base_plus_an_immediate_with_bit_31_and_its_carry_adds_the_unsigned_word() {
    let at = |off| {
        staged(
            SPH_FRAGMENT,
            &[
                uldc64(4, 0x530),
                hex_word(UIADD3_UR4_UP0_M10),
                hex_word(UIADD3X_UR5_UP0),
                ldg_ur4(off),
            ],
            &[
                "ULDC.64 UR4, c[0x0][0x530]",
                "UIADD3 UR4, UP0, UR4, -0x10, URZ",
                "UIADD3.X UR5, URZ, UR5, URZ, UP0, !UPT",
                "LDG",
            ],
        )
    };
    let s = at(0);
    assert_eq!(slots_of(&s), vec![2]);
    assert!(!has_psb(&s), "the load keeps a buffer device address");
    assert!(searches(&at(0x20)));
}

/// In compute, where an access below the base still routes, the same
/// pair read 4 bytes below is 0xffffffec bytes into the base and routes,
/// and read 0x24 past is 0x1_0000_0014 bytes in and keeps the address.
#[test]
fn a_compute_base_plus_an_immediate_with_bit_31_and_its_carry_adds_the_unsigned_word() {
    let at = |load: &str| {
        run(
            &[
                hex_word(ULDC64_UR4_C0_80),
                hex_word(UIADD3_UR4_UP0_M10),
                hex_word(UIADD3X_UR5_UP0),
                hex_word(load),
            ],
            &[
                "ULDC.64 UR4, c[0x0][0x80]",
                "UIADD3 UR4, UP0, UR4, -0x10, URZ",
            ],
        )
    };
    let s = at(LDG_R23_UR4_M4);
    assert_eq!(compute_bases(&s), vec![0x80]);
    assert!(!has_psb(&s));
    assert!(has_psb(&at(LDG_R0_UR4_24)));
}

/// `ULDC.64 UR4, c[0x0][0x120]`.
const ULDC64_UR4_C0_120: &str = "b97a040000480000000a000000e44f00";
/// `ATOMG.E.ADD.STRONG.GPU PT, R1, [UR4], R10`.
const ATOMG_R1_UR4_R10: &str = "a87901ff0a00000044e11e0800a20e00";
/// `RED.E.MAX.STRONG.GPU [UR4+0x4], R5`.
const RED_UR4_4_R5: &str = "8e7900ff0504000004e1100d00e40100";

fn base_range(s: &relift_gpu_nv::translate::Shader, at: u32) -> Option<(i64, i64)> {
    s.interface.base_ranges.get(&at).copied()
}

/// Atomics at fixed offsets from a base loaded straight from c[0] give
/// the base a range: the bytes of every element they reach, from the
/// lowest to the highest (an element starts at most its size less one
/// byte below the access's offset).
#[test]
fn compute_atomics_at_fixed_offsets_give_their_base_a_range() {
    let s = run(
        &[
            hex_word(ULDC64_UR4_C0_120),
            hex_word(ATOMG_R1_UR4_R10),
            hex_word(RED_UR4_4_R5),
        ],
        &["ULDC.64 UR4, c[0x0][0x120]", "ATOMG.E.ADD", "RED.E.MAX"],
    );
    assert_eq!(compute_bases(&s), vec![0x120]);
    assert_eq!(base_range(&s, 0x120), Some((-3, 7)));
    assert!(s.interface.unranged_bases.is_empty());
}

/// A load at a fixed offset gives its base a range as a write does; a
/// load through the base plus a constant added in a uniform register, or
/// a store at a register offset, leaves the base with no range.
#[test]
fn compute_accesses_at_unknown_offsets_leave_their_base_unranged() {
    let s = run(
        &[hex_word(ULDC64_UR4_C0_80), hex_word(LDG_R0_UR4_24)],
        &["ULDC.64 UR4, c[0x0][0x80]", "[UR4+0x24]"],
    );
    assert_eq!(base_range(&s, 0x80), Some((0x21, 0x27)));
    let s = run(
        &[
            hex_word(ULDC64_UR4_C0_80),
            hex_word(LDG_R0_UR4_24),
            hex_word(UIADD3_UR4_UP0_24),
            hex_word(UIADD3X_UR5_UP0),
            hex_word(LDG_R23_UR4_M4),
        ],
        &[
            "ULDC.64",
            "[UR4+0x24]",
            "UIADD3 UR4, UP0",
            "UIADD3.X UR5",
            "[UR4+-0x4]",
        ],
    );
    assert_eq!(base_range(&s, 0x80), None);
    assert!(s.interface.unranged_bases.contains(&0x80));
    let s = run(
        &[
            hex_word(LOP3_P4_R8_8),
            hex_word(LEA_P4_R2_P5_C0_110),
            hex_word(IMADX_P4_R3_C0_114),
            hex_word(STG_P4_R2_R9),
        ],
        &["LOP3.LUT P4", "@P4 LEA R2, P5", "@P4 IMAD.X R3", "STG.E"],
    );
    assert_eq!(compute_bases(&s), vec![0x110]);
    assert_eq!(base_range(&s, 0x110), None);
    assert!(s.interface.unranged_bases.contains(&0x110));
}

/// Where guest memory is mirrored, a compute program's word stores through
/// a compute base (65585678's `LEA`, `IMAD.X`, `STG.E`) set their words'
/// bits in the written-word mask: one more atomic OR per store, after the
/// two page marks, inside a check against the window from the push
/// constants. The program records the mask; elsewhere it neither marks nor
/// records it.
#[test]
fn compute_word_stores_through_a_base_set_the_written_word_mask() {
    use relift_gpu_nv::translate::HostProfile;
    let words = [
        hex_word(LOP3_P4_R8_8),
        hex_word(LEA_P4_R2_P5_C0_110),
        hex_word(IMADX_P4_R3_C0_114),
        hex_word(STG_P4_R2_R9),
    ];
    let h = HostProfile::presets()
        .into_iter()
        .find(|h| h.mirror_writes && h.bda)
        .expect("a mirroring preset");
    let s = on(&words, h);
    assert!(s.interface.word_mask);
    assert!(!s.interface.word_mask_partial);
    let ors = spirv_ops(&s.spirv).iter().filter(|&&o| o == 241).count();
    assert_eq!(ors, 3, "two page marks and one word mark");
    let decos = insts(&s.spirv, 72);
    for at in [
        32,
        40,
        48,
        56,
        relift_gpu_nv::translate::PUSH_WORD_MASK,
        relift_gpu_nv::translate::PUSH_WORD_WINDOW,
    ] {
        assert!(
            decos
                .iter()
                .any(|d| d.len() >= 5 && d[3] == 35 && d[4] == at),
            "push member at {at}"
        );
    }
    let s = on(&words, HostProfile::nvidia());
    assert!(!s.interface.word_mask);
    assert_eq!(spirv_ops(&s.spirv).iter().filter(|&&o| o == 241).count(), 0);
}

#[test]
fn mesh_atomics_at_a_base_plus_a_bank_word_record_their_range() {
    let mut header = [0u32; 32];
    header[0] = 0x000d_0c81;
    header[1] = 0x10;
    header[4] = 0xff00_0000;
    header[12] = 0x7701_f000;
    header[13] = 0x0000_f000;
    let mut code: Vec<u8> = header.iter().flat_map(|w| w.to_le_bytes()).collect();
    for word in [
        UMOV_UR6_1,
        ULDC64_UR4_C1_0,
        "b97a080000e80100000a000000c40f00",
        UIMAD_WIDE_UR4,
        UIMAD_UR6_UR9,
        UIADD3_UR6_UR5_UR6,
        MOV_R7_UR6,
        MOV_R6_UR4,
        ATOMG_R84_R6,
        RED_R6_M_C,
    ] {
        code.extend(hex_word(word));
    }
    finish(&mut code);
    let program = relift_gpu_sm86::program::parse(&code);
    assert_eq!(program.stage(), relift_gpu_nv::program::Stage::Mesh);
    assert!(text(&program)[2].contains("c[0x0][0x7a0]"));
    let shader = translate(&program).unwrap();
    assert!(shader.interface.global_store);
    assert!(!shader.interface.unranged_stores);
    let ranges: Vec<_> = shader
        .interface
        .store_ranges
        .iter()
        .map(|(source, &range)| (source.c0, source.bank, source.offset, range))
        .collect();
    assert_eq!(ranges, vec![(0x7a0, 1, 0, (-15, 15))]);
}
