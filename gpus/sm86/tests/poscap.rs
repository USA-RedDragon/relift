//! Known answers for the position capture variant of a vertex program
//! (`Options::pos_capture`, gpus/nv `io::poscap`): run on the SPIR-V
//! interpreter, its record of each vertex holds the bits the normal
//! translation's `gl_Position` gets for the same inputs; no guest store
//! reaches memory; banks bound in the normal descriptors and global reads
//! through the remap table read the frame before's copies; a program whose
//! position could depend on a dropped write gets no variant.

mod common;

use std::collections::HashMap;

use relift_gpu_nv::program::Program;
use relift_gpu_nv::translate::{
    Options, POOL_ENTRY_WORDS, POOL_INDEX_WORDS, POOL_PAGE_DIR_MISS, POOL_SET, POOL_TABLE_BINDING,
    POOL_TABLE_FIRST, POOL_TOP_BITS, POSCAP_CAPACITY, POSCAP_RECORDS, POSCAP_REMAP_TABLE,
    POSCAP_REMAPS, POSCAP_SINK, translate_with as raw_translate_with,
};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run, io_key};

const RZ: u64 = 255;

fn w(op: u32, fields: &[(u32, u32, u64)]) -> [u8; 16] {
    let mut x: u128 = u128::from(op) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    for &(lo, len, v) in fields {
        let m = ((1u128 << len) - 1) << lo;
        x = (x & !m) | ((u128::from(v) << lo) & m);
    }
    x.to_le_bytes()
}

fn size(n: u64) -> u64 {
    n - 1
}

/// `ALD R<d>, a[off]` of `n` words.
fn ald(d: u64, off: u64, n: u64) -> [u8; 16] {
    w(
        0x321,
        &[
            (16, 8, d),
            (24, 8, RZ),
            (32, 8, RZ),
            (40, 11, off),
            (74, 2, size(n)),
        ],
    )
}

/// `AST a[off], R<s>` of `n` words.
fn ast(off: u64, s: u64, n: u64) -> [u8; 16] {
    w(
        0x322,
        &[
            (24, 8, RZ),
            (32, 8, s),
            (40, 11, off),
            (64, 8, RZ),
            (74, 2, size(n)),
        ],
    )
}

/// `FMUL R<d>, R<a>, c[bank][off]`.
fn fmul_c(d: u64, a: u64, bank: u64, off: u64) -> [u8; 16] {
    w(
        0x020 | (5 << 9),
        &[
            (16, 8, d),
            (24, 8, a),
            (32, 27, (bank << 22) | (off << 6)),
            (84, 3, 4),
        ],
    )
}

/// `LDG.E.128 R<d>, [R<a>]` (a 32-bit address register).
fn ldg128(d: u64, a: u64) -> [u8; 16] {
    w(
        0x181 | (1 << 9),
        &[(16, 8, d), (24, 8, a), (72, 1, 1), (73, 3, 6), (81, 3, 7)],
    )
}

/// `STG.E [R<a>], R<s>` (32 bits, a 32-bit address register).
fn stg(a: u64, s: u64) -> [u8; 16] {
    w(
        0x186 | (1 << 9),
        &[(24, 8, a), (32, 8, s), (72, 1, 1), (73, 3, 4)],
    )
}

fn hex_word(h: &str) -> [u8; 16] {
    let mut b = [0u8; 16];
    for (k, x) in b.iter_mut().enumerate() {
        *x = u8::from_str_radix(&h[2 * k..2 * k + 2], 16).unwrap();
    }
    b
}

/// `@P0 ATOMG.E.ADD.STRONG.GPU PT, R44, [R38], R11`.
const ATOMG_R44_R38: &str = "a8032c260b00000000e11e0000a80e00";

fn program(code: &[[u8; 16]]) -> Program {
    let mut s = [0u32; 32];
    s[0] = 1 | (4 << 5) | (1 << 10);
    // inputs: generic 0 and 1 (all components); outputs: generic 0
    s[5] |= 0xff;
    s[13] |= 0x0f;
    let mut b: Vec<u8> = s.iter().flat_map(|x| x.to_le_bytes()).collect();
    for c in code {
        b.extend(c);
    }
    b.extend(w(0x94d, &[(87, 3, 7)]));
    b.extend(w(0x947, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]));
    relift_gpu_sm86::program::parse(&b)
}

fn text(p: &Program) -> Vec<String> {
    p.code
        .iter()
        .map(|d| d.as_ref().map(|i| i.to_string()).unwrap_or_default())
        .collect()
}

fn both(p: &Program) -> (Vec<u32>, Vec<u32>) {
    let normal = common::translate_with(p, &Options::default()).unwrap_or_else(|e| panic!("{e}"));
    let o = Options {
        pos_capture: true,
        ..Options::default()
    };
    let cap = common::translate_with(p, &o).unwrap_or_else(|e| panic!("{e}"));
    assert!(cap.interface.pos_capture);
    assert!(!cap.interface.global_store, "the variant records no store");
    assert!(!cap.interface.marks_written_pages);
    (normal.spirv, cap.spirv)
}

// Memory map of a run: the scratch buffer at 0 (the push constants are
// zero in the interpreter, so its address is 0), the rest above it.
const SCRATCH_RECORDS: u64 = 8;
const IN0: u64 = 0x10_0000;
const IN1: u64 = 0x10_1000;
const OUT_POS: u64 = 0x10_2000;
const VID: u64 = 0x10_3000;
const IID: u64 = 0x10_3100;
const BIID: u64 = 0x10_3200;
const BANK: u64 = 0x20_0000;
const DRIVER: u64 = 0x30_0000;
const POOLS: u64 = 0x100_0000;

/// The pool table the runtime writes with no pool imported
/// (nvn_pool_table_words): no pieces, an index that counts none, and a
/// page directory whose every unit misses, then the all-zero entry that
/// answers no piece. A graphics access reads the directory, so the table
/// must hold all of it, over a MiB, so [`POOLS`] lies above every other
/// region.
fn empty_pool_table() -> Vec<u8> {
    let top = 1u32 << POOL_TOP_BITS;
    let dir = POOL_TABLE_FIRST + POOL_INDEX_WORDS;
    let mut w = vec![0u32; (dir + top + POOL_ENTRY_WORDS) as usize];
    w[1] = top;
    w[2] = POOL_TABLE_FIRST;
    w[dir as usize..(dir + top) as usize].fill(POOL_PAGE_DIR_MISS);
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}
const DATA: u64 = 0x50_0000;

struct Inputs {
    vertex: u32,
    attr0: [u32; 4],
    attr1: [u32; 4],
    bank: Vec<u8>,
    /// (address, bytes) of guest memory.
    data: Vec<(u64, Vec<u8>)>,
    /// (source, size, destination) remap entries.
    remaps: Vec<(u64, u64, u64)>,
}

fn words(v: &[u32]) -> Vec<u8> {
    v.iter().flat_map(|x| x.to_le_bytes()).collect()
}

/// Runs `spv` for one vertex: its `gl_Position` bits, its record's bits,
/// and the memory after.
fn run(spv: &[u32], i: &Inputs) -> ([u32; 4], [u32; 4], Memory) {
    let m = Module::parse(spv);
    let mut scratch = vec![0u8; (u64::from(POSCAP_RECORDS) + 16 * SCRATCH_RECORDS) as usize];
    let put = |s: &mut Vec<u8>, at: u32, v: u32| {
        s[at as usize..at as usize + 4].copy_from_slice(&v.to_le_bytes());
    };
    put(&mut scratch, POSCAP_CAPACITY, SCRATCH_RECORDS as u32);
    put(&mut scratch, POSCAP_REMAPS, i.remaps.len() as u32);
    for (k, &(src, n, dst)) in i.remaps.iter().enumerate() {
        let at = POSCAP_REMAP_TABLE + 32 * k as u32;
        for (j, v) in [src, n, dst].into_iter().enumerate() {
            put(&mut scratch, at + 8 * j as u32, v as u32);
            put(&mut scratch, at + 8 * j as u32 + 4, (v >> 32) as u32);
        }
    }
    let mut regions = vec![
        (0, scratch),
        (IN0, words(&i.attr0)),
        (IN1, words(&i.attr1)),
        (OUT_POS, vec![0; 16]),
        (VID, words(&[i.vertex])),
        (IID, words(&[0])),
        (BIID, words(&[0])),
        (BANK, i.bank.clone()),
        (DRIVER, vec![0; 0x1_0000]),
        (POOLS, empty_pool_table()),
    ];
    regions.extend(i.data.iter().cloned());
    let mut io = HashMap::new();
    io.insert(io_key(1, 0, false), IN0);
    io.insert(io_key(1, 1, false), IN1);
    io.insert(io_key(3, 0, true), OUT_POS);
    io.insert(io_key(1, 42, true), VID);
    io.insert(io_key(1, 43, true), IID);
    io.insert(io_key(1, 4425, true), BIID);
    let mut uniforms = HashMap::new();
    uniforms.insert((0, 0), BANK);
    uniforms.insert((1, 0), DRIVER);
    uniforms.insert((POOL_SET, POOL_TABLE_BINDING), POOLS);
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms,
        arrays: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: false,
        io,
    };
    let mut r = Run::new(&m, &env, Memory { regions });
    r.main();
    let pos = std::array::from_fn(|k| r.mem.read(OUT_POS + 4 * k as u64, 4) as u32);
    let at = u64::from(POSCAP_RECORDS) + 16 * u64::from(i.vertex);
    let rec = if u64::from(i.vertex) < SCRATCH_RECORDS {
        std::array::from_fn(|k| r.mem.read(at + 4 * k as u64, 4) as u32)
    } else {
        [0; 4]
    };
    (pos, rec, r.mem)
}

fn f(v: f32) -> u32 {
    v.to_bits()
}

fn bank(scale: [f32; 4]) -> Vec<u8> {
    let mut b = vec![0u8; 0x1_0000];
    for (k, s) in scale.iter().enumerate() {
        b[4 * k..4 * k + 4].copy_from_slice(&s.to_le_bytes());
    }
    b
}

/// `gl_Position = a[0x80] * c[3][0..16]`: the record of each vertex is the
/// normal program's position, bit for bit; the frame before's bank, bound
/// in the same descriptor, gives the frame before's position.
#[test]
fn records_are_the_normal_position_and_follow_the_bound_bank() {
    let mut code = vec![ald(0, 0x80, 4)];
    for k in 0..4 {
        code.push(fmul_c(k, k, 3, 4 * k));
    }
    code.push(ast(0x70, 0, 4));
    let p = program(&code);
    let t = text(&p);
    assert!(t[1].contains("c[0x3][0x0]"), "{}", t[1]);
    let (normal, cap) = both(&p);
    let attr0 = [f(1.5), f(-2.25), f(0.1), f(1.0)];
    for (vertex, scale) in [
        (0, [2.0, 3.0, 4.0, 1.0]),
        (3, [-0.5, 1e-3, 7.0, 0.25]),
        (7, [0.3, 0.7, 1.1, 1.3]),
    ] {
        let i = Inputs {
            vertex,
            attr0,
            attr1: [0; 4],
            bank: bank(scale),
            data: vec![],
            remaps: vec![],
        };
        let (want, _, _) = run(&normal, &i);
        let (_, rec, _) = run(&cap, &i);
        assert_eq!(rec, want, "vertex {vertex}");
        let expect: [u32; 4] = std::array::from_fn(|k| f(f32::from_bits(attr0[k]) * scale[k]));
        assert_eq!(rec, expect, "the bound bank's values");
    }
}

/// A vertex past the buffer's capacity stores no record; a program that
/// writes only x and y leaves z and w at 0 and 1, as its position.
#[test]
fn defaults_and_capacity() {
    let p = program(&[ald(0, 0x80, 2), ast(0x70, 0, 2)]);
    let (normal, cap) = both(&p);
    let i = Inputs {
        vertex: 2,
        attr0: [f(4.0), f(5.0), 0, 0],
        attr1: [0; 4],
        bank: bank([0.0; 4]),
        data: vec![],
        remaps: vec![],
    };
    let (want, _, _) = run(&normal, &i);
    let (_, rec, _) = run(&cap, &i);
    assert_eq!(rec, want);
    assert_eq!(rec, [f(4.0), f(5.0), 0, f(1.0)]);
    // the record past the capacity is outside the scratch region: a store
    // there would panic in the interpreter (unmapped memory)
    let i = Inputs {
        vertex: SCRATCH_RECORDS as u32,
        ..i
    };
    let (_, rec, _) = run(&cap, &i);
    assert_eq!(rec, [0; 4]);
}

/// `gl_Position = *(vec4 *)a[0x90].xy`: without a remap entry the record is
/// the normal position; with one whose source holds the address, the
/// destination's bytes (the frame before's copy) are read instead.
#[test]
fn global_reads_follow_the_remap_table() {
    let p = program(&[ald(4, 0x90, 2), ldg128(0, 4), ast(0x70, 0, 4)]);
    let t = text(&p);
    assert!(
        t[1].starts_with("LDG.E") && t[1].contains(".128"),
        "{}",
        t[1]
    );
    let (normal, cap) = both(&p);
    let now = words(&[f(1.0), f(2.0), f(3.0), f(4.0)]);
    let before = words(&[f(-1.0), f(-2.0), f(-3.0), f(-4.0)]);
    let old = DATA + 0x1000;
    let addr = DATA + 0x40;
    let mut data = vec![0u8; 0x100];
    data[0x40..0x50].copy_from_slice(&now);
    let mut copy = vec![0u8; 0x100];
    copy[0x40..0x50].copy_from_slice(&before);
    let i = Inputs {
        vertex: 1,
        attr0: [0; 4],
        attr1: [addr as u32, (addr >> 32) as u32, 0, 0],
        bank: bank([0.0; 4]),
        data: vec![(DATA, data), (old, copy)],
        remaps: vec![],
    };
    let (want, _, _) = run(&normal, &i);
    assert_eq!(want, [f(1.0), f(2.0), f(3.0), f(4.0)]);
    let (_, rec, _) = run(&cap, &i);
    assert_eq!(rec, want, "no remap: this frame's memory");
    let miss = Inputs {
        remaps: vec![(DATA + 0x50, 0x10, old + 0x50)],
        ..i
    };
    let (_, rec, _) = run(&cap, &miss);
    assert_eq!(
        rec, want,
        "an entry not holding the address changes nothing"
    );
    let hit = Inputs {
        remaps: vec![(DATA + 0x50, 0x10, old + 0x50), (DATA, 0x100, old)],
        ..miss
    };
    let (_, rec, _) = run(&cap, &hit);
    assert_eq!(
        rec,
        [f(-1.0), f(-2.0), f(-3.0), f(-4.0)],
        "the copy's bytes"
    );
}

/// A program that stores to global memory writes nothing there in the
/// variant: the store goes to the sink; its position is still recorded.
#[test]
fn guest_stores_never_reach_memory() {
    let p = program(&[ald(4, 0x90, 2), ald(0, 0x80, 4), stg(4, 0), ast(0x70, 0, 4)]);
    let t = text(&p);
    assert!(t[2].starts_with("STG.E"), "{}", t[2]);
    let normal = common::translate_with(&p, &Options::default()).unwrap();
    assert!(normal.interface.global_store);
    let (normal, cap) = both(&p);
    let addr = DATA + 0x20;
    let i = Inputs {
        vertex: 0,
        attr0: [f(9.0), f(8.0), f(7.0), f(1.0)],
        attr1: [addr as u32, (addr >> 32) as u32, 0, 0],
        bank: bank([0.0; 4]),
        data: vec![(DATA, vec![0xee; 0x100])],
        remaps: vec![],
    };
    let (want, _, mut mem) = run(&normal, &i);
    assert_eq!(
        mem.read(addr, 4) as u32,
        f(9.0),
        "the normal program stores"
    );
    let (_, rec, mut mem) = run(&cap, &i);
    assert_eq!(rec, want);
    for k in 0..0x40 {
        assert_eq!(mem.read(DATA + 4 * k, 4), 0xeeee_eeee, "guest word {k}");
    }
    assert_eq!(
        mem.read(u64::from(POSCAP_SINK), 4) as u32,
        f(9.0),
        "the store landed in the sink"
    );
}

/// No variant for a program whose position could depend on a dropped
/// write: an atomic, or a global store together with a global load.
#[test]
fn programs_that_could_read_a_dropped_write_get_no_variant() {
    let o = Options {
        pos_capture: true,
        ..Options::default()
    };
    let atom = program(&[hex_word(ATOMG_R44_R38), ast(0x70, 44, 1)]);
    assert!(common::translate_with(&atom, &Options::default()).is_ok());
    let e = raw_translate_with(&atom, &o).err().expect("refused").0;
    assert!(e.contains("position capture") && e.contains("ATOMG"), "{e}");
    let rw = program(&[ald(4, 0x90, 2), stg(4, 0), ldg128(0, 4), ast(0x70, 0, 4)]);
    let e = raw_translate_with(&rw, &o).err().expect("refused").0;
    assert!(
        e.contains("global store") && e.contains("global load"),
        "{e}"
    );
    let ro = program(&[ald(4, 0x90, 2), ldg128(0, 4), ast(0x70, 0, 4)]);
    assert!(raw_translate_with(&ro, &o).is_ok());
}
