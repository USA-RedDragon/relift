use relift_gpu_amdgpu::lower::Options;
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::collections::HashMap;
use std::path::PathBuf;

const BASE: u32 = 0x1000;
const RAW: u32 = 0x3001_4fac;
const IDX: u32 = 0xe030_2000;
const OFF: u32 = 0xe030_1000;
const FMT: u32 = 0xe000_2000;
const POLICY: u32 = 1 << 20;
const SELECTOR: u32 = 1 << 21;
const WRAP: u32 = 1 << 22;
const DENIED: u32 = 1 << 23;
const HIGH: u64 = 1 << 63;
const DATA: [u32; 8] = [11, 13, 17, 19, 23, 29, 31, 37];

struct Case {
    op: u32,
    quad: [u32; 4],
    mask: u64,
    addr: [u32; 64],
    grant: u32,
    skip: bool,
    data: [u32; 8],
}

fn case(op: u32, stride: u32, count: u32, policy: u32) -> Case {
    Case {
        op,
        quad: [BASE, (stride << 16) | 1, count, policy],
        mask: HIGH,
        addr: [0; 64],
        grant: 7,
        skip: false,
        data: DATA,
    }
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

impl Case {
    fn check(&self, name: &str, fault: u32, results: &[(usize, &[u32])]) {
        let code = Options::fast_buffer_audit([self.op, 0x8002_0a05]).unwrap();
        let mut input = [0; 410];
        input[34..38].copy_from_slice(&[BASE, 1, 32, self.grant]);
        input[42..48].copy_from_slice(&[1, 410, 1, 11, 0xc0, 5]);
        let wave = &mut input[48..];
        wave[..10].copy_from_slice(&[
            127,
            0,
            0,
            self.mask as u32,
            (self.mask >> 32) as u32,
            u32::from(self.skip),
            0,
            0,
            2047,
            2047,
        ]);
        wave[10..21].copy_from_slice(&[4, 5, 6, 7, 0, 1, 2, 8, 9, 10, 11]);
        wave[28..32].fill(u32::MAX);
        wave[21..25].copy_from_slice(&self.quad);
        let mut want = vec![0; 7696];
        want[0] = fault;
        want[2] = u32::from(fault == 0);
        for (r, row) in wave[32..].as_chunks_mut::<66>().0.iter_mut().enumerate() {
            row[..2].fill(u32::MAX);
            if r == 0 {
                row[2..].copy_from_slice(&self.addr);
            } else {
                for (lane, word) in row[2..].iter_mut().enumerate() {
                    *word = 0xa000_0000 + (r * 64 + lane) as u32;
                    want[16 + (r - 1) * 64 + lane] = *word;
                }
            }
        }
        for &(lane, values) in results {
            for (c, value) in values.iter().enumerate() {
                want[16 + c * 64 + lane] = *value;
            }
        }
        let env = Env {
            denorm: Denorm::Preserve,
            canonical_nan: false,
            mul_zero_positive: false,
            uniforms: HashMap::from([((0, 0), 0x10000), ((0, 1), 0x20000), ((0, 3), 0x30000)]),
            arrays: HashMap::new(),
            io: HashMap::new(),
            images: HashMap::new(),
            log_stores: true,
            local_id: [0; 3],
            group_id: [0; 3],
            local_index: 0,
            subgroup_size: 1,
            fold_identity: false,
        };
        let memory = Memory {
            regions: vec![
                (0x10000, bytes(&input)),
                (0x20000, bytes(&self.data)),
                (0x30000, vec![0; want.len() * 4]),
            ],
        };
        let done = run_workgroup(
            &code,
            &env,
            &Memory {
                regions: Vec::new(),
            },
            memory,
            [1; 3],
            1,
            1_000_000,
        )
        .unwrap();
        assert!(done.notes.is_empty(), "{name}: {:?}", done.notes);
        assert!(done.stores.iter().all(|s| s.addr >= 0x30000));
        for (k, chunk) in done.mem.regions[2].1.as_chunks::<4>().0.iter().enumerate() {
            let got = u32::from_le_bytes(*chunk);
            assert_eq!(got, want[k], "{name} scratch word {k}");
        }
        if let Some(root) = std::env::var_os("RELIFT_BUFFER_FIXTURES") {
            let path = PathBuf::from(root).join(name);
            for (ext, words) in [
                ("spv", code.as_slice()),
                ("abi", &input),
                ("mem", &self.data),
                ("want", &want),
            ] {
                relift_cache::write_if_changed(&path.with_extension(ext), &bytes(words)).unwrap();
            }
        }
    }
}

#[test]
fn displaced_high_lane() {
    let mut c = case(OFF | 4, 0, 32, RAW);
    c.addr[63] = 24;
    c.check("last", 0, &[(63, &[37])]);
    c.addr[63] = 28;
    c.grant = 0;
    c.check("past", 0, &[(63, &[0])]);
}

#[test]
fn raw_component_spans() {
    for (name, op, expected) in [
        ("pair", 0xe034_1004, &[29, 31][..]),
        ("triple", 0xe03c_1004, &[29, 31, 0][..]),
    ] {
        let mut c = case(op, 0, 28, RAW);
        c.addr[63] = 16;
        c.check(name, 0, &[(63, expected)]);
    }
    let mut c = case(IDX, 16, 2, 0x1001_4fac);
    c.addr[63] = 1;
    c.check("single", 0, &[(63, &[23])]);
    c.op = 0xe038_2000;
    c.check("four", 0, &[(63, &[23, 29, 31, 37])]);
    c.op |= 4;
    c.quad[3] = 0x0001_4fac;
    c.check("stride", 0, &[(63, &[29, 31, 37, 0])]);
    c.op = IDX;
    c.quad[3] = 0x2001_4fac;
    c.check("nonempty", 0, &[(63, &[23])]);
    c.quad[2] = 0;
    c.grant = 0;
    c.check("no_records", 0, &[(63, &[0])]);
}

#[test]
fn descriptor_format_and_selectors() {
    for n in 1..=4 {
        let mut c = case(
            FMT | ((n as u32 - 1) << 18),
            16,
            2,
            (75 << 12) | 6 | (4 << 3) | (1 << 6) | (5 << 9),
        );
        c.mask |= 1;
        c.addr[0] = 2;
        c.addr[63] = 1;
        c.check(
            &format!("format{n}"),
            0,
            &[(0, &[0, 0, 1, 0][..n]), (63, &[31, 23, 1, 29][..n])],
        );
    }
    let mut c = case(0xe00c_2000, 4, 8, (56 << 12) | 0xfac);
    c.data[1] = 0xff00_ff00;
    c.addr[63] = 1;
    c.check("unorm", 0, &[(63, &[0, 0x3f80_0000, 0, 0x3f80_0000])]);
    c.quad[1] = 0x10001;
    c.quad[3] = (6 << 12) | 0xfac;
    c.addr[63] = 5;
    c.check("byte", 0, &[(63, &[u32::MAX, 0, 0, 1])]);
}

#[test]
fn atomic_refusal() {
    let mut c = case(OFF, 0, 64, RAW);
    c.mask |= 1;
    c.addr[63] = 32;
    c.check("denied_lane", DENIED, &[]);
    c.mask = 1;
    c.check("inactive", 0, &[(0, &[11])]);
    c.grant = 6;
    c.check("permission", DENIED, &[]);
    c.quad[1] |= 1 << 31;
    c.check("swizzle", POLICY, &[]);
    c.quad[1] = 1;
    c.quad[3] |= 1 << 23;
    c.check("policy", POLICY, &[]);
    c.mask = 0;
    c.check("empty", 0, &[]);
    c.mask = HIGH;
    c.skip = true;
    c.check("skipped", 0, &[]);
    let mut f = case(FMT, 16, 3, (75 << 12) | 4);
    f.quad[0] = BASE + 20;
    f.check("last_word", DENIED, &[]);
    f.quad[0] = BASE;
    f.addr[63] = 2;
    f.check("short", DENIED, &[]);
    f.addr[63] = 0;
    f.quad[3] |= 3 << 9;
    f.check("selector", SELECTOR, &[]);
    f.quad[3] = 127 << 12;
    f.check("unknown", POLICY, &[]);
    f.quad[3] = RAW;
    f.check("mode", POLICY, &[]);
    let mut w = case(OFF | 4, 0, 32, RAW);
    w.addr[63] = u32::MAX - 3;
    w.check("offset_wrap", WRAP, &[]);
    w.quad = [0xffff_fffc, 0xffff, 8, RAW];
    w.addr[63] = 0;
    w.check("extent_wrap", WRAP, &[]);
}

#[test]
fn plain_offset_and_disabled_index() {
    let mut c = case(0xe000_1004, 0, 32, RAW);
    c.addr[63] = 24;
    c.check("formatted_offset", 0, &[(63, &[37])]);
    c.op = 0xe030_0004;
    c.addr[63] = u32::MAX;
    c.check("no_vector", 0, &[(63, &[13])]);
    c.op = IDX | 4;
    c.check("zero_stride", 0, &[(63, &[13])]);
    c.quad[3] &= !(3 << 28);
    c.check("zero_structured", POLICY, &[]);
}

#[test]
fn unsigned_halfword_grants() {
    let mut c = case(0xe028_1000, 0, 32, RAW);
    c.mask |= 1;
    c.addr[63] = 2;
    c.data[0] = 0xf123_8123;
    c.check("short_both", 0, &[(0, &[0x8123]), (63, &[0xf123])]);
    c.addr[63] = 32;
    c.check("short_oob", 0, &[(0, &[0x8123]), (63, &[0])]);
    c.addr[63] = 1;
    c.check("short_odd", POLICY, &[]);
    c.addr[63] = 4;
    c.quad[2] = 6;
    c.check("short_partial", POLICY, &[]);
    c.grant = 0;
    c.addr[63] = 2;
    c.check("short_denied", DENIED, &[]);
}

#[test]
fn reject_controls() {
    for (pair, reason) in [
        ([OFF, 0x7002_0a05], "FAST MUBUF scalar offset"),
        ([FMT | 0x1000, 0x8002_0a05], "FAST MUBUF fixture registers"),
        ([FMT | 0x1000, 0x8002_0aff], "FAST MUBUF address range"),
        ([OFF, 0x8042_0a05], "FAST MUBUF controls"),
    ] {
        let err = Options::fast_buffer_audit(pair).unwrap_err();
        assert!(err.to_string().contains(reason), "{err}");
    }
    for pair in [
        [OFF | 0x4000, 0x8002_0a05],
        [0xe038_2000, 0x8002_fe05],
        [OFF, 0x801a_0a05],
        [0xe070_1000, 0x8002_0a05],
    ] {
        assert!(Options::fast_buffer_audit(pair).is_err(), "{pair:x?}");
    }
}
