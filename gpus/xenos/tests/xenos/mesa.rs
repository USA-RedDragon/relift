//! Differential test against Mesa's a2xx decoder. The vendored
//! `disasm-a2xx.c` and a relift driver (`tests/mesa/driver.c`) are built
//! with the system C compiler into Cargo's test scratch directory. The
//! driver prints every bitfield of Mesa's `instr_cf_t`, `instr_alu_t` and
//! `instr_fetch_t` for each hand-encoded word, and runs `disasm_a2xx` on
//! whole programs; the test checks that relift's decode agrees with every
//! field, apart from the Xenos differences listed in [`EXEMPTIONS`], and
//! that relift rejects the encodings listed in [`REJECTS`].

use crate::common::*;
use relift_gpu_xenos::Stage;
use relift_gpu_xenos::decode::{
    Program, Slot, cf_pair, decode, decode_alu, decode_cf, decode_fetch,
};
use relift_gpu_xenos::isa::{
    Alu, Cf, DstSel, ExecCond, Fetch, FetchOp, Filter, ScalarOp, TextureFetch, VectorOp,
    VertexFetch,
};
use std::collections::{BTreeMap, BTreeSet};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::OnceLock;

/// Every field Xenos reads differently from Mesa's a2xx layout. The test
/// maps each through its Xenos meaning before comparing, and checks that
/// every one of them is exercised by a nonzero value.
const EXEMPTIONS: &[(&str, &str)] = &[
    (
        "exec-addr",
        "exec address is 12 bits: a2xx address (9) and reserved0 (3)",
    ),
    (
        "exec-clean",
        "bit 41 of EXEC*, COND_PRED_EXEC* is the predicate-clean bit: a2xx bool_addr bit 7",
    ),
    (
        "cf-addr",
        "loop, call and jump addresses are 13 bits: a2xx address (10) and reserved0 bits 0..3",
    ),
    (
        "loop-repeat",
        "LOOP_START bit 13 is the repeat bit: a2xx reserved0 bit 3",
    ),
    (
        "loop-break",
        "LOOP_END bits 21 and 42 are predicated break and its condition: a2xx reserved1",
    ),
    (
        "alu-abs-const",
        "ALU dword 0 bit 7 takes |x| of constant operands: a2xx low_precision_16b_fp",
    ),
    (
        "alu-maxa",
        "vector 29, scalar 23 and 24 are MAXAv, MAXAs, MAXASFs: a2xx MOVAv, MOVAs, MOVA_FLOORs",
    ),
    (
        "vfetch-prefetch",
        "vertex fetch dword 0 bits 27..30 are the prefetch count: a2xx reserved0",
    ),
    (
        "vfetch-round",
        "vertex fetch dword 1 bit 15 rounds the index: a2xx reserved1",
    ),
    (
        "vfetch-exp",
        "vertex fetch exp_adjust is signed 6 bits: a2xx unsigned",
    ),
    (
        "vfetch-mini",
        "vertex fetch dword 1 bit 30 is the mini fetch bit: a2xx reserved3",
    ),
    (
        "vfetch-offset",
        "vertex fetch offset is signed 23 bits: a2xx offset (22) and reserved4",
    ),
    (
        "tfetch-signed",
        "texture fetch lod_bias and offset_x/y/z are signed: a2xx unsigned",
    ),
];

/// Encodings Mesa's layout accepts that no Xenos source defines; relift's
/// decoder rejects each.
const REJECTS: &[&str] = &[
    "vector opcode 30, 31 (a2xx VECTOR_NONE = 31)",
    "scalar opcode 41, 51..63 (a2xx SCALAR_NONE = 63)",
    "fetch opcode outside 0, 1, 16..19, 24..26 (a2xx TEX_RESERVED_4 = 27)",
    "vertex fetch with must_be_one clear or const_index_sel 3",
    "vertex format outside Xenia's vertex formats",
    "fetch destination select 6",
    "texture mag, min, vol_mag or vol_min filter BASEMAP",
    "aniso or arbitrary filter 6",
    "exec count 7, or sequence bits past the count",
    "a set reserved bit of any CF, ALU or fetch layout",
    "ALLOC size bit 3 (Xenos sizes are 3 bits, a2xx 4)",
    "an export register the stage lacks, or a relative export",
];

fn driver() -> &'static Path {
    static D: OnceLock<PathBuf> = OnceLock::new();
    D.get_or_init(|| {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"));
        let out = Path::new(env!("CARGO_TARGET_TMPDIR")).join("xenos-mesa-driver");
        let cc = std::env::var("CC").unwrap_or_else(|_| "cc".into());
        let st = relift_proc::command(&cc)
            .args(["-std=gnu11", "-O1", "-w"])
            .arg("-I")
            .arg(root.join("vendor/mesa-a2xx"))
            .arg("-I")
            .arg(root.join("tests/mesa"))
            .arg(root.join("tests/mesa/driver.c"))
            .arg(root.join("vendor/mesa-a2xx/disasm-a2xx.c"))
            .arg("-o")
            .arg(&out)
            .status()
            .unwrap_or_else(|e| panic!("running {cc}: {e}"));
        assert!(st.success(), "{cc} failed to build the Mesa driver");
        out
    })
}

fn run(input: &str) -> String {
    let mut ch = relift_proc::command(driver())
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .expect("spawning the Mesa driver");
    let mut stdin = ch.stdin.take().unwrap();
    let bytes = input.as_bytes().to_vec();
    let writer = std::thread::spawn(move || stdin.write_all(&bytes));
    let out = ch.wait_with_output().unwrap();
    writer.join().unwrap().expect("writing to the Mesa driver");
    assert!(out.status.success(), "Mesa driver failed: {:?}", out.status);
    String::from_utf8(out.stdout).unwrap()
}

type Fields = BTreeMap<String, u64>;

fn parse(line: &str) -> (String, Fields) {
    let mut it = line.split_whitespace();
    let kind = it.next().unwrap_or_default().to_string();
    let f = it
        .map(|kv| {
            let (k, v) = kv.split_once('=').unwrap();
            (k.to_string(), v.parse().unwrap())
        })
        .collect();
    (kind, f)
}

struct Expect {
    f: Fields,
    hits: BTreeSet<&'static str>,
}

impl Expect {
    fn new() -> Expect {
        Expect {
            f: Fields::new(),
            hits: BTreeSet::new(),
        }
    }

    fn set(&mut self, k: &str, v: impl Into<u64>) {
        self.f.insert(k.into(), v.into());
    }

    fn hit(&mut self, id: &'static str, when: bool) {
        assert!(EXEMPTIONS.iter().any(|e| e.0 == id), "unlisted {id}");
        if when {
            self.hits.insert(id);
        }
    }
}

fn b(x: bool) -> u64 {
    u64::from(x)
}

fn cf_expect(c: &Cf) -> Expect {
    let mut e = Expect::new();
    e.set("opc", c.op().bits());
    match c {
        Cf::Nop | Cf::MarkVsFetchDone => {}
        Cf::Exec(x) => {
            e.set("address", x.addr & 0x1ff);
            e.set("reserved0", x.addr >> 9);
            e.hit("exec-addr", x.addr >> 9 != 0);
            e.set("count", x.count);
            e.set("yield", b(x.is_yield));
            e.set("serialize", x.sequence);
            e.set("vc", x.vc);
            let (ba, cond) = match x.cond {
                ExecCond::Bool { index, value } => (u64::from(index), b(value)),
                ExecCond::Pred { value } => (b(x.pred_clean) << 7, b(value)),
                ExecCond::Always => (b(x.pred_clean) << 7, 0),
            };
            if !matches!(x.cond, ExecCond::Bool { .. }) {
                e.hit("exec-clean", x.pred_clean);
            }
            e.set("bool_addr", ba);
            e.set("condition", cond);
            e.set("address_mode", b(x.abs_addr));
        }
        Cf::LoopStart {
            addr,
            loop_id,
            repeat,
            abs_addr,
        } => {
            e.set("address", addr & 0x3ff);
            e.set("reserved0", (addr >> 10) | (u32::from(*repeat) << 3));
            e.hit("cf-addr", addr >> 10 != 0);
            e.hit("loop-repeat", *repeat);
            e.set("loop_id", *loop_id);
            e.set("reserved1", 0u64);
            e.set("address_mode", b(*abs_addr));
        }
        Cf::LoopEnd {
            addr,
            loop_id,
            pred_break,
            value,
            abs_addr,
        } => {
            e.set("address", addr & 0x3ff);
            e.set("reserved0", addr >> 10);
            e.hit("cf-addr", addr >> 10 != 0);
            e.hit("loop-break", *pred_break || *value);
            e.set("loop_id", *loop_id);
            e.set("reserved1", b(*pred_break) | (b(*value) << 21));
            e.set("address_mode", b(*abs_addr));
        }
        Cf::CondCall {
            addr,
            branch,
            abs_addr,
        }
        | Cf::CondJmp {
            addr,
            branch,
            abs_addr,
            ..
        } => {
            let dir = matches!(
                c,
                Cf::CondJmp {
                    direction: true,
                    ..
                }
            );
            e.set("address", addr & 0x3ff);
            e.set("reserved0", addr >> 10);
            e.hit("cf-addr", addr >> 10 != 0);
            e.set("force_call", b(branch.unconditional));
            e.set("predicated_jmp", b(branch.predicated));
            e.set("reserved1", 0u64);
            e.set("direction", b(dir));
            e.set("bool_addr", branch.bool_index);
            e.set("condition", b(branch.value));
            e.set("address_mode", b(*abs_addr));
        }
        Cf::Return { abs_addr } => {
            for k in [
                "address",
                "reserved0",
                "force_call",
                "predicated_jmp",
                "reserved1",
                "direction",
                "bool_addr",
                "condition",
            ] {
                e.set(k, 0u64);
            }
            e.set("address_mode", b(*abs_addr));
        }
        Cf::Alloc {
            kind,
            size,
            no_serial,
            alloc_mode,
        } => {
            e.set("size", *size);
            e.set("reserved0", 0u64);
            e.set("no_serial", b(*no_serial));
            e.set("buffer_select", *kind as u32);
            e.set("alloc_mode", b(*alloc_mode));
        }
    }
    e
}

fn alu_expect(a: &Alu) -> Expect {
    let mut e = Expect::new();
    e.set("vector_dest", a.vector_dest);
    e.set("vector_dest_rel", b(a.vector_dest_rel));
    e.set("low_precision_16b_fp", b(a.abs_constants));
    e.hit("alu-abs-const", a.abs_constants);
    e.set("scalar_dest", a.scalar_dest);
    e.set("scalar_dest_rel", b(a.scalar_dest_rel));
    e.set("export_data", b(a.export));
    e.set("vector_write_mask", a.vector_mask);
    e.set("scalar_write_mask", a.scalar_mask);
    e.set("vector_clamp", b(a.vector_clamp));
    e.set("scalar_clamp", b(a.scalar_clamp));
    e.set("scalar_opc", a.scalar_op.bits());
    e.set("vector_opc", a.vector_op.bits());
    for (i, s) in a.src.iter().enumerate() {
        let n = i + 1;
        e.set(&format!("src{n}_swiz"), s.swizzle);
        e.set(&format!("src{n}_reg_negate"), b(s.negate));
        e.set(&format!("src{n}_reg_byte"), s.reg);
        e.set(&format!("src{n}_sel"), b(s.temp));
    }
    e.set("pred_select", b(a.pred_value) | (b(a.predicated) << 1));
    e.set("relative_addr", b(a.const_a0));
    e.set("const_1_rel_abs", b(a.const1_rel));
    e.set("const_0_rel_abs", b(a.const0_rel));
    e
}

fn dst_bits(d: &[DstSel; 4]) -> u64 {
    d.iter().enumerate().fold(0, |acc, (i, s)| {
        let v = match s {
            DstSel::X => 0,
            DstSel::Y => 1,
            DstSel::Z => 2,
            DstSel::W => 3,
            DstSel::Zero => 4,
            DstSel::One => 5,
            DstSel::Keep => 7,
        };
        acc | (v << (3 * i))
    })
}

fn filter_bits(f: Filter) -> u64 {
    match f {
        Filter::Point => 0,
        Filter::Linear => 1,
        Filter::BaseMap => 2,
        Filter::FromConst => 3,
    }
}

fn vtx_expect(v: &VertexFetch) -> Expect {
    let mut e = Expect::new();
    e.set("opc", 0u64);
    e.set("src_reg", v.src);
    e.set("src_reg_am", b(v.src_rel));
    e.set("dst_reg", v.dst);
    e.set("dst_reg_am", b(v.dst_rel));
    e.set("must_be_one", 1u64);
    e.set("const_index", v.constant / 3);
    e.set("const_index_sel", v.constant % 3);
    e.set("reserved0", v.prefetch);
    e.hit("vfetch-prefetch", v.prefetch != 0);
    e.set("src_swiz", v.src_comp);
    e.set("dst_swiz", dst_bits(&v.dst_sel));
    e.set("format_comp_all", b(v.signed));
    e.set("num_format_all", b(v.unnormalized));
    e.set("signed_rf_mode_all", b(v.signed_rf_no_zero));
    e.set("reserved1", b(v.index_rounded));
    e.hit("vfetch-round", v.index_rounded);
    e.set("format", v.format.bits());
    e.set("reserved2", 0u64);
    e.set("exp_adjust_all", (v.exp_adjust as u32) & 0x3f);
    e.hit("vfetch-exp", v.exp_adjust < 0);
    e.set("reserved3", b(v.mini));
    e.hit("vfetch-mini", v.mini);
    e.set("pred_select", b(v.predicated));
    e.set("stride", v.stride);
    e.set("offset", (v.offset as u32) & 0x3f_ffff);
    e.set("reserved4", ((v.offset as u32) >> 22) & 1);
    e.hit("vfetch-offset", v.offset < 0);
    e.set("pred_condition", b(v.pred_value));
    e
}

fn tex_expect(t: &TextureFetch) -> Expect {
    let mut e = Expect::new();
    e.set("opc", t.op.bits());
    e.set("src_reg", t.src);
    e.set("src_reg_am", b(t.src_rel));
    e.set("dst_reg", t.dst);
    e.set("dst_reg_am", b(t.dst_rel));
    e.set("fetch_valid_only", b(t.fetch_valid_only));
    e.set("const_idx", t.constant);
    e.set("tx_coord_denorm", b(t.unnormalized));
    e.set(
        "src_swiz",
        t.src_comp[0] | (t.src_comp[1] << 2) | (t.src_comp[2] << 4),
    );
    e.set("dst_swiz", dst_bits(&t.dst_sel));
    e.set("mag_filter", filter_bits(t.mag));
    e.set("min_filter", filter_bits(t.min));
    e.set("mip_filter", filter_bits(t.mip));
    e.set("aniso_filter", t.aniso);
    e.set("arbitrary_filter", t.arbitrary);
    e.set("vol_mag_filter", filter_bits(t.vol_mag));
    e.set("vol_min_filter", filter_bits(t.vol_min));
    e.set("use_comp_lod", b(t.use_comp_lod));
    e.set("use_reg_lod", b(t.use_reg_lod));
    e.set("pred_select", b(t.predicated));
    e.set("use_reg_gradients", b(t.use_reg_gradients));
    e.set("sample_location", b(t.center));
    e.set("lod_bias", (t.lod_bias as u32) & 0x7f);
    e.set("unused", 0u64);
    e.set("dimension", t.dim as u32);
    for (k, o) in ["offset_x", "offset_y", "offset_z"].iter().zip(t.offset) {
        e.set(k, (o as u32) & 0x1f);
    }
    e.hit(
        "tfetch-signed",
        t.lod_bias < 0 || t.offset.iter().any(|&o| o < 0),
    );
    e.set("pred_condition", b(t.pred_value));
    e
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }

    fn word(&mut self) -> u32 {
        self.next() as u32
    }
}

fn clear(v: u64, lo: u32, n: u32) -> u64 {
    put(v, lo, n, 0)
}

fn random_cf(r: &mut Rng) -> u64 {
    let op = r.below(16);
    let mut v = put(r.next() & ((1 << 44) - 1), 44, 4, op);
    match op {
        0 | 15 => v = clear(v, 0, 44),
        1..=6 | 13 | 14 => {
            let count = r.below(7);
            v = put(v, 12, 3, count);
            v = put(v, 16, 12, (r.next() & ((1 << (2 * count)) - 1)) & 0xfff);
            match op {
                1 | 2 => v = clear(clear(v, 34, 7), 42, 1),
                5 | 6 => v = clear(v, 34, 7),
                _ => {}
            }
        }
        7 => v = clear(clear(v, 14, 2), 21, 22),
        8 => v = clear(clear(v, 13, 3), 22, 20),
        9 => v = clear(v, 15, 19),
        11 => v = clear(v, 15, 18),
        10 => v = clear(v, 0, 43),
        _ => v = clear(v, 3, 37),
    }
    v
}

fn random_alu(r: &mut Rng, stage: Stage) -> [u32; 3] {
    let mut w = [r.word(), r.word(), r.word()];
    let vops = vector_ops();
    let sops = scalar_ops();
    w[2] = (w[2] & !(0x1f << 24)) | (vops[r.below(vops.len() as u64) as usize] << 24);
    w[0] = (w[0] & !(0x3f << 26)) | (sops[r.below(sops.len() as u64) as usize] << 26);
    if w[0] & (1 << 15) != 0 {
        let regs: &[u32] = match stage {
            Stage::Vertex => &[0, 5, 15, 32, 33, 37, 62, 63],
            Stage::Pixel => &[0, 1, 2, 3, 32, 34, 61],
        };
        let reg = regs[r.below(regs.len() as u64) as usize];
        w[0] = (w[0] & !0x7f) | reg;
    }
    w
}

fn random_fetch(r: &mut Rng) -> [u32; 3] {
    let op = FETCH_OPS[r.below(9) as usize];
    let mut w = [r.word(), r.word(), r.word()];
    w[0] = (w[0] & !0x1f) | op;
    let mut sel = w[1] & 0xfff;
    for i in 0..4 {
        if (sel >> (3 * i)) & 7 == 6 {
            sel |= 1 << (3 * i);
        }
    }
    w[1] = (w[1] & !0xfff) | sel;
    if op == 0 {
        w[0] |= 1 << 19;
        if (w[0] >> 25) & 3 == 3 {
            w[0] &= !(1 << 25);
        }
        let f = VERTEX_FORMATS[r.below(15) as usize];
        w[1] = (w[1] & !(0xff << 16)) | (f << 16);
    } else {
        for lo in [12, 14, 24, 26] {
            if (w[1] >> lo) & 3 == 2 {
                w[1] |= 1 << lo;
            }
        }
        for lo in [18, 21] {
            if (w[1] >> lo) & 7 == 6 {
                w[1] |= 1 << lo;
            }
        }
        w[1] &= !(1 << 30);
        w[2] &= !(0x1f << 9);
    }
    w
}

fn cf_cases(r: &mut Rng) -> Vec<[u32; 3]> {
    let mut v = Vec::new();
    for op in 0..16u64 {
        let a = match op {
            1..=6 | 13 | 14 => exec(op, 0xfff, 6, 0xfff),
            7 | 8 => looped(op, 0x1fff, 31),
            9 | 11 => branch(op, 0x1fff),
            12 => alloc(3, 7),
            _ => put(0, 44, 4, op),
        };
        let b = if op == 0 || op == 15 {
            a
        } else {
            put(a, 43, 1, 1)
        };
        v.push(pack(a, b));
    }
    v.push(pack(
        put(exec(1, 0x200, 1, 0), 41, 1, 1),
        put(put(exec(5, 3, 2, 0b1011), 41, 1, 1), 42, 1, 1),
    ));
    v.push(pack(
        put(looped(7, 0x400, 2), 13, 1, 1),
        put(put(looped(8, 3, 2), 21, 1, 1), 42, 1, 1),
    ));
    v.push(pack(
        put(put(branch(11, 0x40f), 33, 1, 1), 34, 8, 0xa5),
        put(put(branch(9, 5), 13, 1, 1), 14, 1, 1),
    ));
    v.push(pack(
        put(put(exec(3, 4, 3, 0b10_01_11), 34, 8, 0xff), 42, 1, 1),
        put(put(alloc(1, 0), 40, 1, 1), 43, 1, 1),
    ));
    for _ in 0..1500 {
        v.push(pack(random_cf(r), random_cf(r)));
    }
    v
}

fn alu_cases(r: &mut Rng, stage: Stage) -> Vec<[u32; 3]> {
    let mut v = Vec::new();
    let sops = scalar_ops();
    for (i, vop) in vector_ops().into_iter().enumerate() {
        v.push(AluW::op(vop, sops[i % sops.len()]).words());
    }
    for (i, &sop) in sops.iter().enumerate() {
        v.push(AluW::op(i as u32 % 30, sop).words());
    }
    v.push(
        AluW {
            abs_c: 1,
            vdst_rel: 1,
            sdst_rel: 1,
            vclamp: 1,
            sclamp: 1,
            swz: [0xff, 0x1b, 0xe4],
            neg: [1, 1, 1],
            pred_value: 1,
            predicated: 1,
            const_a0: 1,
            c0rel: 1,
            c1rel: 1,
            reg: [0xff, 0x80, 0x7f],
            temp: [0, 1, 0],
            ..AluW::op(11, 2)
        }
        .words(),
    );
    v.push(
        AluW {
            export: 1,
            vdst: if stage == Stage::Vertex { 62 } else { 0 },
            vmask: 0b0111,
            smask: 0b1000,
            ..AluW::op(0, 0)
        }
        .words(),
    );
    for _ in 0..1500 {
        v.push(random_alu(r, stage));
    }
    v
}

fn fetch_cases(r: &mut Rng) -> Vec<[u32; 3]> {
    let mut v = Vec::new();
    for f in VERTEX_FORMATS {
        v.push(
            VtxW {
                format: f,
                ..VtxW::default()
            }
            .words(),
        );
    }
    v.push(
        VtxW {
            src: 63,
            src_rel: 1,
            dst: 63,
            dst_rel: 1,
            cidx: 31,
            csel: 2,
            prefetch: 7,
            src_comp: 3,
            dst_sel: 0xf6c,
            signed: 1,
            unnorm: 1,
            rf: 1,
            round: 1,
            exp: 0x3f,
            mini: 1,
            predicated: 1,
            stride: 255,
            offset: 0x7f_ffff,
            pred_value: 1,
            ..VtxW::default()
        }
        .words(),
    );
    for op in FETCH_OPS.into_iter().skip(1) {
        v.push(
            TexW {
                op,
                ..TexW::default()
            }
            .words(),
        );
    }
    v.push(
        TexW {
            src: 63,
            src_rel: 1,
            dst: 63,
            dst_rel: 1,
            valid_only: 1,
            cidx: 31,
            unnorm: 1,
            src_swz: 0x3f,
            mag: 1,
            min: 0,
            mip: 2,
            aniso: 5,
            arb: 5,
            vmag: 1,
            vmin: 0,
            comp_lod: 0,
            reg_lod: 1,
            predicated: 1,
            reg_grad: 1,
            center: 0,
            lod_bias: 0x40,
            dim: 3,
            off: [0x10, 0x1f, 0x0f],
            pred_value: 1,
            ..TexW::default()
        }
        .words(),
    );
    for _ in 0..1500 {
        v.push(random_fetch(r));
    }
    v
}

fn input_line(kind: &str, w: &[u32; 3]) -> String {
    format!("{kind} {:x} {:x} {:x}\n", w[0], w[1], w[2])
}

fn compare(what: &str, w: &[u32; 3], want: &Expect, kind: &str, got: &(String, Fields)) {
    assert_eq!(got.0, kind, "{what} {w:08x?}: Mesa decoded a {}", got.0);
    let mesa = &got.1;
    for (k, v) in mesa {
        if k == "opc" && kind == "vtx" {
            continue;
        }
        let ours = want.f.get(k).unwrap_or_else(|| {
            panic!("{what} {w:08x?}: no relift value for Mesa field {k}");
        });
        assert_eq!(
            ours, v,
            "{what} {w:08x?}: field {k}: relift {ours}, Mesa {v}"
        );
    }
    for k in want.f.keys() {
        assert!(
            mesa.contains_key(k),
            "{what} {w:08x?}: Mesa does not print {k}"
        );
    }
}

#[test]
fn every_field_agrees_with_mesa() {
    let mut r = Rng(0x9e37_79b9_7f4a_7c15);
    let cfs = cf_cases(&mut r);
    let alus: Vec<_> = [Stage::Vertex, Stage::Pixel]
        .into_iter()
        .flat_map(|s| alu_cases(&mut r, s).into_iter().map(move |w| (s, w)))
        .collect();
    let fetches = fetch_cases(&mut r);
    let mut input = String::new();
    for w in &cfs {
        input += &input_line("cf", w);
    }
    for (_, w) in &alus {
        input += &input_line("alu", w);
    }
    for w in &fetches {
        input += &input_line("fetch", w);
    }
    let out = run(&input);
    let mut lines = out.lines().map(parse);
    let mut hits = BTreeSet::new();
    let mut n = 0;
    for w in &cfs {
        for v in cf_pair(*w) {
            let c = decode_cf(v).unwrap_or_else(|e| panic!("cf {v:012x}: {e}"));
            let want = cf_expect(&c);
            compare("cf", w, &want, "cf", &lines.next().unwrap());
            hits.extend(want.hits);
            n += 1;
        }
    }
    for (stage, w) in &alus {
        let a = decode_alu(*w, *stage).unwrap_or_else(|e| panic!("alu {w:08x?}: {e}"));
        let want = alu_expect(&a);
        compare("alu", w, &want, "alu", &lines.next().unwrap());
        hits.extend(want.hits);
        n += 1;
    }
    for w in &fetches {
        let f = decode_fetch(*w).unwrap_or_else(|e| panic!("fetch {w:08x?}: {e}"));
        let (want, kind) = match &f {
            Fetch::Vertex(v) => (vtx_expect(v), "vtx"),
            Fetch::Texture(t) => (tex_expect(t), "tex"),
        };
        compare("fetch", w, &want, kind, &lines.next().unwrap());
        hits.extend(want.hits);
        n += 1;
    }
    assert!(lines.next().is_none());
    assert!(n > 6000, "{n} instructions compared");
    for (id, why) in EXEMPTIONS {
        if *id == "alu-maxa" {
            continue;
        }
        assert!(hits.contains(id), "exemption {id} ({why}) never exercised");
    }
}

fn reject_cases() -> Vec<(&'static str, [u32; 3], Stage)> {
    let v = Stage::Vertex;
    let alu = |vop, sop| AluW::op(vop, sop).words();
    let mut c = vec![
        ("alu", alu(30, 0), v),
        ("alu", alu(31, 0), v),
        ("alu", alu(0, 41), v),
        ("alu", alu(0, 51), v),
        ("alu", alu(0, 63), v),
        (
            "alu",
            AluW {
                export: 1,
                vdst: 4,
                ..AluW::op(0, 0)
            }
            .words(),
            Stage::Pixel,
        ),
        (
            "alu",
            AluW {
                export: 1,
                vdst: 62,
                vdst_rel: 1,
                ..AluW::op(0, 0)
            }
            .words(),
            v,
        ),
        (
            "alu",
            AluW {
                export: 1,
                vdst: 16,
                ..AluW::op(0, 0)
            }
            .words(),
            v,
        ),
        (
            "fetch",
            VtxW {
                must1: 0,
                ..VtxW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            VtxW {
                csel: 3,
                ..VtxW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            VtxW {
                format: 0,
                ..VtxW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            VtxW {
                dst_sel: 6,
                ..VtxW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            VtxW {
                format: 38 | 0x40,
                ..VtxW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            TexW {
                mag: 2,
                ..TexW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            TexW {
                vmin: 2,
                ..TexW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            TexW {
                aniso: 6,
                ..TexW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            TexW {
                arb: 6,
                ..TexW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            TexW {
                reg_lod: 2,
                ..TexW::default()
            }
            .words(),
            v,
        ),
        (
            "fetch",
            {
                let mut w = TexW::default().words();
                w[2] |= 1 << 9;
                w
            },
            v,
        ),
    ];
    for op in [2, 15, 20, 27, 31] {
        c.push((
            "fetch",
            TexW {
                op,
                ..TexW::default()
            }
            .words(),
            v,
        ));
    }
    for cf in [
        exec(1, 9, 7, 0),
        exec(1, 9, 1, 0b100),
        put(exec(1, 9, 1, 0), 34, 1, 1),
        put(exec(2, 9, 1, 0), 42, 1, 1),
        put(exec(5, 9, 1, 0), 40, 1, 1),
        put(0, 0, 1, 1),
        put(put(0, 44, 4, 15), 20, 1, 1),
        put(looped(7, 1, 0), 14, 1, 1),
        put(looped(7, 1, 0), 42, 1, 1),
        put(looped(8, 1, 0), 13, 1, 1),
        put(looped(8, 1, 0), 30, 1, 1),
        put(branch(9, 1), 33, 1, 1),
        put(branch(11, 1), 20, 1, 1),
        put(put(0, 44, 4, 10), 5, 1, 1),
        alloc(1, 0) | 1 << 3,
        alloc(1, 0) | 1 << 39,
    ] {
        c.push(("cf", pack(cf, 0), v));
    }
    c
}

#[test]
fn rejects_what_no_xenos_source_defines() {
    assert_eq!(REJECTS.len(), 12);
    let cases = reject_cases();
    let mut input = String::new();
    for (kind, w, _) in &cases {
        input += &input_line(kind, w);
    }
    let out = run(&input);
    let want_lines: usize = cases.iter().map(|c| if c.0 == "cf" { 2 } else { 1 }).sum();
    assert_eq!(out.lines().count(), want_lines, "Mesa decodes every case");
    for (kind, w, stage) in &cases {
        let err = match *kind {
            "cf" => decode_cf(cf_pair(*w)[0]).err(),
            "alu" => decode_alu(*w, *stage).err(),
            _ => decode_fetch(*w).err(),
        };
        assert!(err.is_some(), "{kind} {w:08x?} decoded but should not");
    }
}

fn mesa_vector_name(v: VectorOp) -> &'static str {
    match v {
        VectorOp::MaxA => "MOVAv",
        _ => v.name(),
    }
}

fn mesa_scalar_name(s: ScalarOp) -> &'static str {
    match s {
        ScalarOp::MaxAs => "MOVAs",
        ScalarOp::MaxAsf => "MOVA_FLOORs",
        _ => s.name(),
    }
}

fn mesa_fetch_name(f: &Fetch) -> &'static str {
    match f.op() {
        FetchOp::Vertex => "VERTEX",
        FetchOp::Texture => "SAMPLE",
        FetchOp::SetTexLod => "SET_TEX_LOD",
        _ => "?",
    }
}

fn pred_suffix(predicated: bool, value: bool) -> &'static str {
    match (predicated, value) {
        (false, _) => "",
        (true, true) => "EQ",
        (true, false) => "NE",
    }
}

fn expected_listing(p: &Program) -> Vec<String> {
    let mut out = Vec::new();
    for c in &p.cf {
        out.push(format!("CF {}", c.op().name()));
        let Cf::Exec(e) = c else { continue };
        for k in 0..e.count {
            let ser = if e.is_serialized(k) { "(S)" } else { "" };
            match &p.slots[(e.addr + k) as usize] {
                Slot::Alu(a) => {
                    let sfx = pred_suffix(a.predicated, a.pred_value);
                    out.push(format!("ALU {ser}{}{sfx}", mesa_vector_name(a.vector_op)));
                    if a.scalar_mask != 0 || a.vector_mask == 0 {
                        out.push(format!("SCALAR {}", mesa_scalar_name(a.scalar_op)));
                    }
                }
                Slot::Fetch(f) => {
                    let (pr, pv) = match f {
                        Fetch::Vertex(v) => (v.predicated, v.pred_value),
                        Fetch::Texture(t) => (t.predicated, t.pred_value),
                    };
                    out.push(format!(
                        "FETCH {ser}{}{}",
                        mesa_fetch_name(f),
                        pred_suffix(pr, pv)
                    ));
                }
                _ => unreachable!(),
            }
        }
    }
    out
}

fn mesa_listing(text: &str) -> Vec<String> {
    let mut out = Vec::new();
    for l in text.lines() {
        if let Some(rest) = l.strip_prefix("\t\t    \t") {
            out.push(format!("SCALAR {}", rest.split('\t').next().unwrap()));
        } else if let Some(at) = l.find("ALU:\t") {
            let ser = if l[..at].contains("(S)") { "(S)" } else { "" };
            let name = l[at + 5..].split('\t').next().unwrap();
            out.push(format!("ALU {ser}{name}"));
        } else if let Some(at) = l.find("FETCH:\t") {
            let ser = if l[..at].contains("(S)") { "(S)" } else { "" };
            let name = l[at + 7..].split('\t').next().unwrap();
            out.push(format!("FETCH {ser}{name}"));
        } else if let Some(rest) = l.strip_prefix('\t') {
            out.push(format!("CF {}", rest.split(' ').next().unwrap()));
        } else {
            panic!("unexpected Mesa line {l:?}");
        }
    }
    out
}

fn programs(r: &mut Rng) -> Vec<(Stage, Vec<u32>)> {
    let mut v = Vec::new();
    let s = first_slot(3);
    v.push((
        Stage::Vertex,
        program(
            &[exec(1, s, 2, 0b01), exec(2, s + 2, 1, 0), alloc(1, 0)],
            &[
                VtxW::default().words(),
                AluW::op(29, 23).words(),
                AluW {
                    export: 1,
                    vdst: 62,
                    smask: 0,
                    ..AluW::op(0, 24)
                }
                .words(),
            ],
        ),
    ));
    let s = first_slot(6);
    v.push((
        Stage::Pixel,
        program(
            &[
                looped(7, 4, 0),
                exec(3, s, 2, 0b10_01),
                looped(8, 1, 0),
                branch(9, 5),
                exec(14, s + 2, 1, 0b10),
                put(0, 44, 4, 10),
            ],
            &[
                TexW {
                    predicated: 1,
                    pred_value: 1,
                    ..TexW::default()
                }
                .words(),
                AluW {
                    predicated: 1,
                    vmask: 0,
                    ..AluW::op(24, 35)
                }
                .words(),
                AluW {
                    export: 1,
                    ..AluW::op(1, 2)
                }
                .words(),
            ],
        ),
    ));
    for _ in 0..200 {
        let stage = if r.below(2) == 0 {
            Stage::Vertex
        } else {
            Stage::Pixel
        };
        let ncf = 1 + r.below(8) as usize;
        let first = first_slot(ncf);
        let mut slots = Vec::new();
        let mut cf = Vec::new();
        for i in 0..ncf {
            let op = [1u64, 3, 5, 13, 2, 4, 6, 14][r.below(8) as usize];
            let count = 1 + r.below(6);
            let mut seq = 0;
            let addr = first + slots.len() as u64;
            for k in 0..count {
                let f = r.below(2);
                let ser = r.below(2);
                seq |= (f | ser << 1) << (2 * k);
                slots.push(if f == 1 {
                    random_fetch(r)
                } else {
                    random_alu(r, stage)
                });
            }
            let mut e = exec(op, addr, count, seq);
            if i == 0 {
                e = put(e, 15, 1, r.below(2));
            }
            cf.push(e);
        }
        v.push((stage, program(&cf, &slots)));
    }
    v
}

#[test]
fn listing_agrees_with_mesa_disasm() {
    let mut r = Rng(0x2545_f491_4f6c_dd1d);
    let progs = programs(&mut r);
    let mut input = String::new();
    for (stage, w) in &progs {
        assert!(w.len() <= 3 * 64);
        input += &format!("prog {} {}", u32::from(*stage == Stage::Pixel), w.len());
        for x in w {
            input += &format!(" {x:x}");
        }
        input.push('\n');
    }
    let out = run(&input);
    let mut blocks = out.split("begin\n").skip(1);
    for (stage, w) in &progs {
        let block = blocks.next().expect("a Mesa listing per program");
        let text = block.strip_suffix("end\n").expect("listing end");
        let p = decode(w, *stage).unwrap_or_else(|e| panic!("{w:08x?}: {e}"));
        assert_eq!(expected_listing(&p), mesa_listing(text), "{w:08x?}");
    }
    assert!(blocks.next().is_none());
}
