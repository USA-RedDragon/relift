//! Decode and disassembly goldens: every CF, vector, scalar and fetch
//! opcode, every vertex format, and whole control-flow programs. Each
//! golden listing is in `tests/golden/`; `XENOS_BLESS=1` rewrites them.

use crate::common::*;
use relift_gpu_xenos::decode::{Where, decode_alu};
use relift_gpu_xenos::isa::{
    AllocKind, Cf, CfOp, DstSel, ExecCond, Export, Fetch, FetchOp, ScalarArgs, ScalarOp, VectorOp,
    VertexFormat,
};
use relift_gpu_xenos::{Instr, Slot, Stage, decode, listing, words_from_be_bytes};
use std::path::Path;

fn golden(name: &str, got: &str) {
    let path = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/golden")
        .join(name);
    if std::env::var_os("XENOS_BLESS").is_some() {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&path, got.as_bytes()).expect("bless");
        return;
    }
    let want = std::fs::read_to_string(&path)
        .unwrap_or_else(|e| panic!("{}: {e}; run with XENOS_BLESS=1", path.display()));
    if want != got {
        for (i, (w, g)) in want.lines().zip(got.lines()).enumerate() {
            assert_eq!(w, g, "{name} line {}", i + 1);
        }
        assert_eq!(want.lines().count(), got.lines().count(), "{name} length");
        panic!("{name} differs");
    }
}

/// One program running `slots` from a single `EXEC_END`, ALU slots unless
/// `fetch`.
fn single_exec(slots: &[[u32; 3]], fetch: bool) -> Vec<u32> {
    let mut out = Vec::new();
    for chunk in slots.chunks(6) {
        let seq = if fetch {
            (0..chunk.len()).fold(0, |s, k| s | 1 << (2 * k))
        } else {
            0
        };
        let w = program(&[exec(2, 1, chunk.len() as u64, seq)], chunk);
        out.push(w);
    }
    out.concat()
}

fn list_each(slots: &[[u32; 3]], fetch: bool, stage: Stage) -> String {
    let mut s = String::new();
    for chunk in slots.chunks(6) {
        let w = single_exec(chunk, fetch);
        let p = decode(&w, stage).unwrap_or_else(|e| panic!("{w:08x?}: {e}"));
        s += &listing(&p);
    }
    s
}

#[test]
fn opcode_tables_are_complete() {
    assert_eq!(CfOp::ALL.len(), 16);
    for (i, op) in CfOp::ALL.iter().enumerate() {
        assert_eq!(op.bits(), i as u32);
        assert_eq!(CfOp::from_bits(i as u32), Some(*op));
    }
    assert_eq!(VectorOp::ALL.len(), 30);
    for v in 0..32 {
        assert_eq!(VectorOp::from_bits(v).is_some(), v < 30, "vector {v}");
    }
    let sops = scalar_ops();
    assert_eq!(ScalarOp::ALL.len(), sops.len());
    for s in 0..64 {
        let op = ScalarOp::from_bits(s);
        assert_eq!(op.is_some(), sops.contains(&s), "scalar {s}");
        if let Some(op) = op {
            assert_eq!(op.bits(), s);
        }
    }
    for f in 0..32 {
        let op = FetchOp::from_bits(f);
        assert_eq!(op.is_some(), FETCH_OPS.contains(&f), "fetch {f}");
        if let Some(op) = op {
            assert_eq!(op.bits(), f);
        }
    }
    for f in 0..64 {
        let fmt = VertexFormat::from_bits(f);
        assert_eq!(fmt.is_some(), VERTEX_FORMATS.contains(&f), "format {f}");
        if let Some(fmt) = fmt {
            assert_eq!(fmt.bits(), f);
        }
    }
}

#[test]
fn every_vector_opcode() {
    let slots: Vec<_> = vector_ops()
        .into_iter()
        .map(|v| AluW::op(v, 50).words())
        .collect();
    let s = list_each(&slots, false, Stage::Vertex);
    for v in VectorOp::ALL {
        assert!(s.contains(&format!(" {} ", v.name())), "{}", v.name());
    }
    golden("vector.txt", &s);
}

#[test]
fn every_scalar_opcode() {
    let slots: Vec<_> = scalar_ops()
        .into_iter()
        .map(|sop| {
            AluW {
                vmask: 0,
                swz: [0, 0, 0b0100_1011],
                ..AluW::op(0, sop)
            }
            .words()
        })
        .collect();
    let s = list_each(&slots, false, Stage::Pixel);
    for (op, _) in ScalarOp::ALL {
        assert!(s.contains(&format!(" {} ", op.name())), "{}", op.name());
    }
    golden("scalar.txt", &s);
}

#[test]
fn scalar_operand_forms() {
    let one = |sop, temp3, swz3, neg3| {
        let w = AluW {
            vmask: 0,
            temp: [1, 1, temp3],
            reg: [1, 2, 9],
            swz: [0, 0, swz3],
            neg: [0, 0, neg3],
            ..AluW::op(0, sop)
        }
        .words();
        decode_alu(w, Stage::Vertex).unwrap()
    };
    let a = one(42, 0, 0b1011_1100, 1);
    assert_eq!(a.scalar_op, ScalarOp::Mulsc0);
    assert_eq!(a.scalar_op.args(), ScalarArgs::ConstTemp);
    assert_eq!(a.scalar_const_temp(), 0b111100);
    let b = one(43, 1, 0, 0);
    assert_eq!(b.scalar_const_temp(), 0b11);
    assert_eq!(ScalarOp::Adds.args(), ScalarArgs::AB);
    assert_eq!(ScalarOp::Exp.args(), ScalarArgs::A);
    assert_eq!(ScalarOp::RetainPrev.args(), ScalarArgs::None);
    let slots = [
        AluW {
            vmask: 0,
            temp: [1, 1, 0],
            reg: [1, 2, 9],
            swz: [0, 0, 0b1011_1100],
            neg: [0, 0, 1],
            ..AluW::op(0, 42)
        }
        .words(),
        AluW {
            vmask: 0,
            temp: [1, 1, 1],
            reg: [1, 2, 9],
            ..AluW::op(0, 47)
        }
        .words(),
    ];
    golden("scalar_const.txt", &list_each(&slots, false, Stage::Vertex));
}

#[test]
fn alu_operands_and_exports() {
    let v = Stage::Vertex;
    let slots = [
        AluW {
            abs_c: 1,
            temp: [0, 1, 0],
            reg: [5, 0x80 | 7, 200],
            swz: [0x1b, 0xe4, 0x55],
            neg: [1, 0, 1],
            c0rel: 1,
            c1rel: 1,
            const_a0: 1,
            ..AluW::op(11, 0)
        }
        .words(),
        AluW {
            temp: [1, 1, 1],
            reg: [0x40 | 3, 4, 5],
            vdst_rel: 1,
            sdst_rel: 1,
            vclamp: 1,
            sclamp: 1,
            predicated: 1,
            pred_value: 0,
            ..AluW::op(0, 2)
        }
        .words(),
        AluW {
            temp: [0, 0, 0],
            reg: [1, 2, 3],
            c1rel: 1,
            ..AluW::op(1, 0)
        }
        .words(),
        AluW {
            export: 1,
            vdst: 62,
            vmask: 0b0111,
            smask: 0b1000,
            ..AluW::op(0, 0)
        }
        .words(),
        AluW {
            export: 1,
            vdst: 63,
            vmask: 0b0011,
            smask: 0b0110,
            sdst_rel: 1,
            sdst: 0,
            ..AluW::op(0, 50)
        }
        .words(),
        AluW {
            export: 1,
            vdst: 32,
            vmask: 0xf,
            smask: 0,
            ..AluW::op(1, 50)
        }
        .words(),
    ];
    let s = list_each(&slots, false, v);
    let a = decode_alu(slots[3], v).unwrap();
    assert_eq!(Export::from_reg(v, a.vector_dest), Some(Export::Position));
    assert_eq!((a.vector_write(), a.scalar_write()), (0b0111, 0b1000));
    let b = decode_alu(slots[4], v).unwrap();
    assert_eq!((b.vector_write(), b.scalar_write()), (0b0001, 0b0100));
    assert_eq!((b.export_one(), b.export_zero()), (0b0010, 0b1000));
    let c = decode_alu(slots[0], v).unwrap();
    assert!(!c.const_relative(1) || c.src[1].temp);
    assert!(c.const_relative(0) && c.const_relative(2));
    let px = [
        AluW {
            export: 1,
            vdst: 3,
            ..AluW::op(0, 0)
        }
        .words(),
        AluW {
            export: 1,
            vdst: 61,
            vmask: 1,
            smask: 0,
            ..AluW::op(0, 0)
        }
        .words(),
        AluW {
            export: 1,
            vdst: 37,
            ..AluW::op(0, 0)
        }
        .words(),
    ];
    golden(
        "alu_operands.txt",
        &(s + &list_each(&px, false, Stage::Pixel)),
    );
}

#[test]
fn every_fetch_opcode_and_format() {
    let mut slots: Vec<_> = VERTEX_FORMATS
        .iter()
        .map(|&f| {
            VtxW {
                format: f,
                ..VtxW::default()
            }
            .words()
        })
        .collect();
    slots.push(
        VtxW {
            src: 63,
            src_rel: 1,
            dst: 5,
            dst_rel: 1,
            cidx: 31,
            csel: 2,
            prefetch: 3,
            src_comp: 2,
            dst_sel: 4 | 5 << 3 | 7 << 6 | 3 << 9,
            signed: 1,
            unnorm: 1,
            rf: 1,
            round: 1,
            exp: 0x3e,
            mini: 1,
            predicated: 1,
            pred_value: 1,
            stride: 12,
            offset: 0x7f_fffc,
            ..VtxW::default()
        }
        .words(),
    );
    for op in FETCH_OPS.into_iter().skip(1) {
        slots.push(
            TexW {
                op,
                ..TexW::default()
            }
            .words(),
        );
    }
    for dim in 0..4 {
        slots.push(
            TexW {
                dim,
                cidx: 7 + dim,
                ..TexW::default()
            }
            .words(),
        );
    }
    slots.push(
        TexW {
            src_rel: 1,
            dst_rel: 1,
            valid_only: 1,
            unnorm: 1,
            src_swz: 0b00_11_10,
            mag: 1,
            min: 0,
            mip: 2,
            aniso: 3,
            arb: 4,
            vmag: 0,
            vmin: 1,
            comp_lod: 0,
            reg_lod: 1,
            reg_grad: 1,
            center: 0,
            lod_bias: 0x70,
            off: [0x1f, 1, 0x10],
            predicated: 1,
            pred_value: 0,
            ..TexW::default()
        }
        .words(),
    );
    let s = list_each(&slots, true, Stage::Pixel);
    for (op, _) in FetchOp::ALL {
        assert!(s.contains(op.name()), "{}", op.name());
    }
    for (f, _) in VertexFormat::ALL {
        assert!(s.contains(&format!(" {} ", f.name())), "{}", f.name());
    }
    let w = single_exec(&slots[15..16], true);
    let p = decode(&w, Stage::Vertex).unwrap();
    let Slot::Fetch(Fetch::Vertex(v)) = p.slots[1] else {
        panic!("not a vertex fetch")
    };
    assert_eq!(v.constant, 95);
    assert_eq!(v.exp_adjust, -2);
    assert_eq!(v.offset, -4);
    assert_eq!(
        v.dst_sel,
        [DstSel::Zero, DstSel::One, DstSel::Keep, DstSel::W]
    );
    golden("fetch.txt", &s);
}

#[test]
fn every_cf_opcode() {
    let s = first_slot(16);
    let cf = [
        0,
        exec(1, s, 1, 0),
        exec(3, s, 1, 0) | 1 << 34 | 1 << 42,
        exec(5, s, 1, 0) | 1 << 42,
        put(exec(13, s, 1, 0), 34, 8, 255),
        looped(7, 7, 3) | 1 << 13,
        looped(8, 5, 3) | 1 << 21 | 1 << 42,
        branch(9, 12) | 1 << 13,
        branch(11, 14) | 1 << 14 | 1 << 33 | 1 << 42,
        alloc(1, 0),
        alloc(2, 4) | 1 << 40,
        alloc(3, 1) | 1 << 43,
        alloc(0, 0),
        put(0, 44, 4, 15),
        put(0, 44, 4, 10) | 1 << 43,
        exec(14, s, 1, 0) | 1 << 34,
    ];
    let mut cf = cf.to_vec();
    cf.extend([
        exec(2, s, 1, 1 << 1) | 1 << 15 | 5 << 28 | 1 << 43,
        exec(4, s, 1, 0) | 2 << 34,
        exec(6, s, 1, 0) | 1 << 41,
    ]);
    let s = first_slot(cf.len());
    for c in cf
        .iter_mut()
        .filter(|c| CfOp::from_bits((**c >> 44) as u32).unwrap().is_exec())
    {
        *c = put(*c, 0, 12, s);
    }
    let w = program(&cf, &[AluW::op(0, 0).words()]);
    let p = decode(&w, Stage::Vertex).unwrap();
    let ops: Vec<_> = p.cf.iter().map(|c| c.op()).collect();
    for op in CfOp::ALL {
        assert!(ops.contains(&op), "{}", op.name());
    }
    assert!(matches!(
        p.cf[2],
        Cf::Exec(e) if e.cond == ExecCond::Bool { index: 1, value: true }
    ));
    assert!(matches!(
        p.cf[18],
        Cf::Exec(e) if e.cond == ExecCond::Pred { value: false } && e.pred_clean
    ));
    assert!(matches!(
        p.cf[11],
        Cf::Alloc {
            kind: AllocKind::Memory,
            size: 1,
            alloc_mode: true,
            ..
        }
    ));
    golden("cf.txt", &listing(&p));
}

/// A vertex shader: fetch position and color, transform, export.
fn vertex_program() -> Vec<u32> {
    let s = first_slot(4);
    let cf = [
        exec(1, s, 2, 0b01_01),
        alloc(1, 0),
        exec(1, s + 2, 4, 0),
        alloc(2, 0),
    ];
    let mut cf = cf.to_vec();
    cf.push(exec(2, s + 6, 1, 0));
    let s = first_slot(cf.len());
    for (i, c) in cf.iter_mut().enumerate() {
        let a = [0u64, 0, 2, 0, 6][i];
        if (*c >> 44) & 0xf != 12 {
            *c = put(*c, 0, 12, s + a);
        }
    }
    let slots = [
        VtxW::default().words(),
        VtxW {
            dst: 2,
            format: 6,
            cidx: 0,
            csel: 1,
            mini: 1,
            offset: 3,
            ..VtxW::default()
        }
        .words(),
        AluW {
            temp: [1, 0, 1],
            reg: [1, 0, 1],
            vdst: 3,
            smask: 0,
            ..AluW::op(15, 0)
        }
        .words(),
        AluW {
            temp: [1, 0, 1],
            reg: [1, 1, 1],
            vdst: 3,
            vmask: 0b0010,
            smask: 0,
            swz: [0, 0, 0],
            ..AluW::op(15, 0)
        }
        .words(),
        AluW {
            vdst: 62,
            export: 1,
            temp: [1, 1, 1],
            reg: [3, 3, 3],
            vmask: 0b0011,
            smask: 0b1100,
            ..AluW::op(0, 0)
        }
        .words(),
        AluW {
            vdst: 63,
            export: 1,
            temp: [1, 1, 1],
            reg: [3, 3, 3],
            vmask: 0,
            smask: 0,
            ..AluW::op(0, 50)
        }
        .words(),
        AluW {
            vdst: 0,
            export: 1,
            temp: [1, 1, 1],
            reg: [2, 2, 2],
            vmask: 0xf,
            smask: 0,
            ..AluW::op(1, 50)
        }
        .words(),
    ];
    program(&cf, &slots)
}

/// A pixel shader with a loop, a predicated kill, a call and a jump.
fn pixel_program() -> Vec<u32> {
    let cf_n = 10;
    let s = first_slot(cf_n);
    let cf = [
        exec(1, s, 2, 0b00_01),
        looped(7, 5, 0),
        exec(5, s + 2, 1, 0) | 1 << 42,
        exec(3, s + 3, 1, 0) | 2 << 34,
        looped(8, 2, 0) | 1 << 21,
        branch(9, 8) | 1 << 13,
        branch(11, 9) | 1 << 14 | 1 << 42,
        alloc(2, 0),
        put(0, 44, 4, 10),
        exec(2, s + 4, 1, 0),
    ];
    assert_eq!(cf.len(), cf_n);
    let slots = [
        TexW::default().words(),
        AluW {
            vmask: 0,
            swz: [0, 0, 0],
            reg: [1, 1, 1],
            ..AluW::op(0, 27)
        }
        .words(),
        AluW {
            predicated: 1,
            pred_value: 1,
            vmask: 0,
            temp: [1, 0, 1],
            reg: [1, 0, 1],
            ..AluW::op(25, 32)
        }
        .words(),
        AluW {
            temp: [1, 1, 1],
            reg: [1, 2, 3],
            vdst: 1,
            ..AluW::op(11, 48)
        }
        .words(),
        AluW {
            export: 1,
            vdst: 0,
            temp: [1, 1, 1],
            reg: [1, 1, 1],
            smask: 0,
            ..AluW::op(1, 0)
        }
        .words(),
    ];
    program(&cf, &slots)
}

#[test]
fn control_flow_programs() {
    let vs = decode(&vertex_program(), Stage::Vertex).unwrap();
    let ps = decode(&pixel_program(), Stage::Pixel).unwrap();
    let Cf::Exec(e) = vs.cf[2] else {
        panic!("not an exec")
    };
    let ins = vs.exec_instrs(&e);
    assert_eq!(ins.len(), 4);
    assert!(ins.iter().all(|(_, i, _)| matches!(i, Instr::Alu(_))));
    assert!(matches!(
        ps.cf[4],
        Cf::LoopEnd {
            addr: 2,
            pred_break: true,
            ..
        }
    ));
    assert_eq!(ps.slots.iter().filter(|s| **s == Slot::Cf).count(), 5);
    golden(
        "programs.txt",
        &format!("vertex:\n{}pixel:\n{}", listing(&vs), listing(&ps)),
    );
}

#[test]
fn big_endian_words() {
    let w = vertex_program();
    let bytes: Vec<u8> = w.iter().flat_map(|x| x.to_be_bytes()).collect();
    assert_eq!(words_from_be_bytes(&bytes), w);
}

#[test]
fn program_errors() {
    let alu = AluW::op(0, 0).words();
    let cases: Vec<(Vec<u32>, Where, &str)> = vec![
        (vec![0; 4], Where::Program, "not a multiple of 3"),
        (program(&[0, 0], &[]), Where::Program, "no exec"),
        (
            program(&[exec(1, 0, 1, 0)], &[alu]),
            Where::Cf(0),
            "inside the CF program",
        ),
        (
            program(&[exec(1, 1, 2, 0)], &[alu]),
            Where::Cf(0),
            "past the 2 slots",
        ),
        (
            program(&[exec(1, 1, 1, 0), branch(11, 9)], &[alu]),
            Where::Cf(1),
            "past the 2 CF",
        ),
        (
            program(
                &[exec(1, 1, 1, 0), exec(2, 1, 1, 1)],
                &[AluW {
                    swz: [38, 0, 0],
                    ..AluW::op(0, 0)
                }
                .words()],
            ),
            Where::Slot(1),
            "both ALU and fetch",
        ),
        (
            program(&[exec(2, 1, 1, 0)], &[AluW::op(31, 0).words()]),
            Where::Slot(1),
            "bad vector opcode 31",
        ),
        (
            program(
                &[exec(2, 1, 1, 0)],
                &[AluW {
                    export: 1,
                    vdst: 62,
                    ..AluW::op(0, 0)
                }
                .words()],
            ),
            Where::Slot(1),
            "Pixel",
        ),
    ];
    for (w, at, what) in cases {
        let e = decode(&w, Stage::Pixel).expect_err(what);
        assert_eq!(e.at, at, "{e}");
        assert!(e.to_string().contains(what), "{e}");
    }
}
