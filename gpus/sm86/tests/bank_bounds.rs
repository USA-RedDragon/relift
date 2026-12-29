//! An indexed `LDC` of a user constant bank past the size the guest bound
//! gives 0, as on the hardware (the host binds the guest's size, and a read
//! beyond a bound uniform buffer is undefined there).

mod common;
#[path = "kat/file.rs"]
mod file;

use common::translate_with;
use relift_gpu_nv::program::Program;
use relift_gpu_nv::translate::{
    BANK_SIZES_BINDING, COMPUTE_BASE_BYTES, COMPUTE_BASE_TABLE_BINDING, DRIVER_CBUF_SET,
    FIRST_USER_CBUF, Options, USER_CBUF_SET, cbuf_binding, compute_base_binding,
};
use relift_gpu_spvi::group::run_workgroup;
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

const CBUF: u64 = 0x1_0000_0000;
const IN: u64 = 0x2_0000_0000;
const OUT: u64 = 0x3_0000_0000;
const BASE_TABLE: u64 = 0x4_0000_0000;
const BANK: u64 = 0x5_0000_0000;
const SIZES: u64 = 0x6_0000_0000;

/// The user bank the program reads.
const READ_BANK: u32 = 4;
const RESULT: u64 = 12;

fn put(w: u128, lo: u32, len: u32, v: u64) -> u128 {
    let m = ((1u128 << len) - 1) << lo;
    (w & !m) | ((u128::from(v) << lo) & m)
}

/// `LDC Rd, c[bank][Ra + 0]`.
fn ldc(d: u64, a: u64, bank: u64) -> [u8; 16] {
    let mut w = 0x182u128 | (5u128 << 9) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    w = put(w, 16, 8, d);
    w = put(w, 24, 8, a);
    w = put(w, 38, 16, 0);
    w = put(w, 54, 5, bank);
    w = put(w, 73, 3, 4);
    w.to_le_bytes()
}

/// The kat prefix (loads R4..R7 from the input row, R8 the output address)
/// and tail (output stores, `EXIT`, `BRA`) of `tests/kat/int.kat`.
fn frame(label: &str) -> (Vec<u8>, Vec<u8>) {
    let name = file::names()
        .into_iter()
        .find(|name| name == "int")
        .expect("integer KAT family");
    let f = file::load(&name);
    assert!(f.nin > 0 && !f.rows.is_empty(), "the family has its rows");
    let v = f
        .variants
        .iter()
        .find(|v| v.label == label)
        .expect("integer variant");
    let n = v.code.len();
    let tail = (v.outs + 2) * 16;
    (v.code[..192].to_vec(), v.code[n - tail..].to_vec())
}

fn program(body: &[[u8; 16]]) -> Program {
    let (pre, tail) = frame("IMAD");
    let mut b = pre;
    for w in body {
        b.extend(w);
    }
    b.extend(tail);
    relift_gpu_sm86::program::parse(&b)
}

fn ldc_program() -> Program {
    program(&[ldc(RESULT, 4, u64::from(READ_BANK))])
}

fn fixture(offsets: &[u32], bound: u32) -> (Env, Memory) {
    let mut cb = vec![0u8; 0x10000];
    for k in 0..3 {
        cb[4 * k..4 * k + 4].copy_from_slice(&1u32.to_le_bytes());
    }
    cb[0x160..0x168].copy_from_slice(&IN.to_le_bytes());
    cb[0x168..0x170].copy_from_slice(&OUT.to_le_bytes());
    let input: Vec<u8> = offsets
        .iter()
        .flat_map(|&addr| [addr, 0, 0, 0])
        .flat_map(u32::to_le_bytes)
        .collect();
    let mut uniforms = HashMap::from([
        ((DRIVER_CBUF_SET, 0), CBUF),
        ((DRIVER_CBUF_SET, COMPUTE_BASE_TABLE_BINDING), BASE_TABLE),
        (cbuf_binding(READ_BANK), BANK),
        ((DRIVER_CBUF_SET, BANK_SIZES_BINDING), SIZES),
    ]);
    let mut table = vec![0u8; 0x10000];
    for off in (0x10..COMPUTE_BASE_BYTES).step_by(8) {
        let o = off as usize;
        let a = u64::from_le_bytes(cb[o..o + 8].try_into().unwrap());
        if a != 0 {
            uniforms.insert((DRIVER_CBUF_SET, compute_base_binding(off)), a);
            let w = o / 8 * 4;
            table[w..w + 4].copy_from_slice(&(a as u32).to_le_bytes());
        }
    }
    // Every word of the bank holds a nonzero value of its own.
    let bank: Vec<u8> = (0..0x4000u32)
        .flat_map(|k| (0xb000_0000 + k).to_le_bytes())
        .collect();
    let mut sizes = vec![0u8; 16 * 6];
    let at = 4 * (READ_BANK - FIRST_USER_CBUF) as usize;
    sizes[at..at + 4].copy_from_slice(&bound.to_le_bytes());
    let mem = Memory {
        regions: vec![
            (CBUF, cb),
            (IN, input),
            (OUT, vec![0xff; 64 * offsets.len()]),
            (BASE_TABLE, table),
            (BANK, bank),
            (SIZES, sizes),
        ],
    };
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms,
        arrays: HashMap::new(),
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: true,
        io: Default::default(),
        images: HashMap::new(),
        log_stores: false,
    };
    (env, mem)
}

fn read_at(m: &Module, addr: u32, bound: u32) -> u32 {
    let (env, mem) = fixture(&[addr], bound);
    let mut r = Run::new(m, &env, mem);
    r.main();
    r.mem.read(OUT, 4) as u32
}

#[test]
fn an_indexed_ldc_past_the_bound_size_reads_zero() {
    assert_eq!(cbuf_binding(READ_BANK).0, USER_CBUF_SET);
    let s = translate_with(&ldc_program(), &Options::default()).unwrap_or_else(|e| panic!("{e}"));
    let m = Module::parse(&s.spirv);
    let word = |addr: u32| 0xb000_0000 + addr / 4;
    // Inside the bound size the word is the bank's.
    assert_eq!(read_at(&m, 0, 18560), word(0));
    assert_eq!(read_at(&m, 18556, 18560), word(18556));
    // At and past it, and below 64 KiB, it is 0 (the case GPU-AV found: 18560 bound, read at 45931).
    assert_eq!(read_at(&m, 18560, 18560), 0);
    assert_eq!(read_at(&m, 45931, 18560), 0);
    assert_eq!(read_at(&m, 65532, 18560), 0);
    // A word that reaches past the bound size is not read either.
    assert_eq!(read_at(&m, 18558, 18559), 0);
    // Nothing bound reads zeros.
    assert_eq!(read_at(&m, 0, 0), 0);
    // A bank bound to its whole 64 KiB is read as before.
    assert_eq!(read_at(&m, 65532, 65536), word(65532));
}

#[test]
fn the_bank_sizes_are_one_driver_binding() {
    let s = translate_with(&ldc_program(), &Options::default()).unwrap_or_else(|e| panic!("{e}"));
    let w = &s.spirv;
    let bound = |set: u32, binding: u32| {
        let var: Vec<u32> = (5..w.len())
            .filter(|&k| w[k] & 0xffff == 71 && w[k + 2] == 34 && w[k + 3] == set)
            .map(|k| w[k + 1])
            .collect();
        (5..w.len()).any(|k| {
            w[k] & 0xffff == 71 && w[k + 2] == 33 && w[k + 3] == binding && var.contains(&w[k + 1])
        })
    };
    assert!(bound(DRIVER_CBUF_SET, BANK_SIZES_BINDING));
    assert!(bound(USER_CBUF_SET, READ_BANK - FIRST_USER_CBUF));
    assert_eq!(BANK_SIZES_BINDING, 3, "the free slot of the driver set");
}

fn pair_shader() -> Vec<u32> {
    let (mut code, tail) = frame("IMAD.WIDE.U32");
    let load = u128::from_le_bytes(ldc(RESULT, 4, u64::from(READ_BANK)));
    code.extend(put(load, 73, 3, 5).to_le_bytes());
    code.extend(tail);
    let p = relift_gpu_sm86::program::parse(&code);
    translate_with(&p, &Options::default()).unwrap().spirv
}

#[test]
fn indexed_ldc64_current_relift_behavior_at_the_bank_end() {
    let spv = pair_shader();
    let runner = std::env::var_os("RELIFT_BRX_KRUN");
    let inside = [0xb000_0002, 0xb000_0003];
    let split = [0xb000_0002, 0];
    for (bound, offsets, expected) in [
        (16, [8, 0], [inside, [0xb000_0000, 0xb000_0001]]),
        (12, [8, 0], [split, [0xb000_0000, 0xb000_0001]]),
        (8, [0, 8], [[0xb000_0000, 0xb000_0001], [0, 0]]),
    ] {
        let (env, mem) = fixture(&offsets, bound);
        let mut done = run_workgroup(&spv, &env, &Memory::default(), mem, [2, 1, 1], 32, 100_000)
            .unwrap_or_else(|f| panic!("invocation {}: {}", f.invocation, f.message));
        for (lane, want) in expected.iter().enumerate() {
            let base = OUT + lane as u64 * 64;
            let pair = [
                done.mem.read(base, 4) as u32,
                done.mem.read(base + 4, 4) as u32,
            ];
            assert_eq!(&pair, want, "{bound} bytes, lane {lane}");
        }
        if let Some(krun) = &runner {
            check_pair_vulkan(krun, &spv, bound, offsets, expected);
        }
    }
}

fn check_pair_vulkan(
    krun: &std::ffi::OsStr,
    spv: &[u32],
    bound: u32,
    offsets: [u32; 2],
    expected: [[u32; 2]; 2],
) {
    use relift_cache::write_if_changed;
    use std::fs;
    let device = std::env::var("RELIFT_BRX_DEVICE").unwrap_or_else(|_| "llvmpipe".into());
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("ldc64-{}-{bound}", std::process::id()));
    fs::create_dir_all(&dir).unwrap();
    let bytes: Vec<_> = spv.iter().flat_map(|w| w.to_le_bytes()).collect();
    write_if_changed(&dir.join("shader"), &bytes).unwrap();
    let (_, mem) = fixture(&offsets, bound);
    for (base, data) in mem.regions {
        let name = match base {
            IN => "input",
            BANK => "bank",
            OUT => "initial",
            _ => continue,
        };
        write_if_changed(&dir.join(name), &data).unwrap();
    }
    let spec = format!(
        "spv shader\nlocal 2 1 1\ngroups 1 1 1\nbuf input\noutf output 128 initial\n\
         put 0 0 u32 2\nput 0 4 u32 1\nput 0 8 u32 1\n\
         put 0 0x160 addr 0\nput 0 0x168 addr 1\nbank 4 bank\nbank_size 4 {bound}\n"
    );
    write_if_changed(&dir.join("spec"), spec.as_bytes()).unwrap();
    let child = relift_proc::command(krun)
        .current_dir(&dir)
        .arg("spec")
        .arg(&device)
        .output()
        .expect("run the Vulkan KAT");
    let log = String::from_utf8_lossy(&child.stderr);
    assert!(
        child.status.success()
            && log
                .lines()
                .any(|line| line.starts_with("device ") && line.contains(&device)),
        "{device}: {log}"
    );
    let out = fs::read(dir.join("output")).unwrap();
    fs::remove_dir_all(dir).unwrap();
    for (lane, want) in expected.into_iter().enumerate() {
        let word = |k| u32::from_le_bytes(out[k..k + 4].try_into().unwrap());
        let pair = [word(lane * 64), word(lane * 64 + 4)];
        eprintln!("{device}: {bound} bytes, lane {lane}: {pair:x?}");
        assert_eq!(pair, want, "{device}: {bound} bytes, lane {lane}");
    }
}
