use super::*;
use crate::Decode;
use crate::lower::{Options, Stage};

const ROOT: [u32; 2] = [0xf408_0300, 0xfa00_0000];
const SCALAR: [u32; 2] = [0xf420_0406, 0x0400_0000];
const RAW: [u32; 2] = [0xe034_1000, 0x8003_0406];
const GLOBAL: [u32; 2] = [0xdc30_8000, 0x087d_0006];
const LGKM: u32 = 0xbf8c_c07f;
const WAIT: u32 = 0xbf8c_0000;

fn issue(state: &mut Pending, code: &[u32]) -> Res<()> {
    let i = Isa::Ps5.decode(code).unwrap();
    let row = if handles(&i) {
        access(&i)?
    } else {
        RegisterAccess::default()
    };
    state.step(&i, &row)
}

#[test]
fn dependent_descriptor_requires_wait() {
    let mut state = Pending::default();
    issue(&mut state, &ROOT).unwrap();
    for code in [SCALAR, RAW, ROOT] {
        let mut joined = Pending::default();
        joined.join(&state);
        assert!(
            issue(&mut joined, &code).is_err(),
            "pending descriptor hazard"
        );
        issue(&mut joined, &[LGKM]).unwrap();
        issue(&mut joined, &code).unwrap();
    }
}

#[test]
fn vector_retirement_tracks_the_youngest_path() {
    let mut old = Pending::default();
    issue(&mut old, &RAW).unwrap();
    let mut young = old.clone();
    issue(&mut old, &GLOBAL).unwrap();
    young.join(&old);
    for mut path in [young.clone(), old.clone()] {
        assert!(issue(&mut path, &RAW).is_err());
    }
    issue(&mut old, &[0xbf8c_3f71]).unwrap();
    issue(&mut old, &RAW).unwrap();
    issue(&mut young, &[0xbf8c_3f71]).unwrap();
    assert!(issue(&mut young, &RAW).is_err());
    let mut use_last = RegisterAccess::default();
    use_last.record(Vector(5), false);
    let alu = Isa::Ps5.decode(&[0x7e14_0305]).unwrap();
    assert!(young.step(&alu, &use_last).is_err());
    issue(&mut young, &[WAIT]).unwrap();
    young.step(&alu, &use_last).unwrap();
}

#[test]
fn subword_refusals() {
    let load = 0xe028_3000;
    let data = 0x8000_0406;
    for (x, y, reason) in [
        (0xe010_0000, data, "PIX1 MUBUF store"),
        (0xe0c8_0000, data, "PIX1 MUBUF atomic"),
        (0xe080_0000, data, "PIX1 MUBUF D16"),
        (0xe1c4_0000, 0, "PIX1 MUBUF opcode"),
        (0xe800_0000, data, "MTBUF instruction format"),
        (load | 0x4000, data, "PIX1 MUBUF controls"),
        (load, data | 0x0080_0000, "PIX1 MUBUF controls"),
        (load, 0x7e00_0406, "PIX1 buffer offset"),
        (load, data | 255, "PIX1 memory register span"),
        (load, data | 0x001a_0000, "PIX1 memory register span"),
    ] {
        let i = Isa::Ps5.decode(&[x, y]).unwrap();
        let Err(e) = access(&i) else {
            panic!("accepted {reason}");
        };
        assert!(e.to_string().contains(reason), "{reason}: {e}");
    }
}

#[test]
fn refuse_unproved_registers_and_controls() {
    for pair in [
        [SCALAR[0] | 1, SCALAR[1]],
        [ROOT[0], ROOT[1] | 2],
        [RAW[0], 0x8003_ff06],
        [RAW[0] | 0x2000, 0x8003_04ff],
        [GLOBAL[0], 0x0803_0006],
        [GLOBAL[0], 0x087d_00ff],
    ] {
        assert!(access(&Isa::Ps5.decode(&pair).unwrap()).is_err());
    }
}

use super::super::super::waits::{self, Vm};

/// Independent test of the operands supplied to the structured facts pass.
#[derive(Clone)]
struct Pending {
    scalar: u128,
    vm: Vm,
}

impl Default for Pending {
    fn default() -> Self {
        Self {
            scalar: 0,
            vm: Vm::EMPTY,
        }
    }
}

impl Pending {
    fn join(&mut self, other: &Self) {
        self.scalar |= other.scalar;
        self.vm.join(other.vm);
    }

    fn step(&mut self, i: &Inst, row: &RegisterAccess) -> Res<()> {
        let mut i = *i;
        waits::normalize_pixel_wait(&mut i).map_err(stop)?;
        if i.name() == "S_WAITCNT" {
            self.vm.wait(&i);
            if i.raw[0] & 0x3f00 == 0 {
                self.scalar = 0;
            }
        }
        for r in row.read.union(&row.write) {
            match *r {
                Scalar(s) if self.scalar & (1 << s) != 0 => return Err(stop("pending scalar")),
                Vector(v) => self.vm.check(v as usize)?,
                _ => (),
            }
        }
        if handles(&i) {
            let (mut start, mut end) = (256, 0);
            for r in &row.write {
                match *r {
                    Scalar(s) => self.scalar |= 1 << s,
                    Vector(v) => {
                        start = start.min(v);
                        end = end.max(v + 1);
                    }
                    _ => unreachable!(),
                }
            }
            if start < end {
                self.vm.issue(start..end);
            }
        }
        Ok(())
    }
}

#[test]
fn overlapping_sources_are_prewrite() {
    let i = Isa::Ps5.decode(&[0xf404_0000, 0xfa00_0000]).unwrap();
    assert_eq!(
        access(&i).unwrap().events,
        [
            (Scalar(0), false),
            (Scalar(1), false),
            (Scalar(0), true),
            (Scalar(1), true)
        ]
    );
    let i = Isa::Ps5.decode(&[0xdc34_8000, 0x067d_0006]).unwrap();
    assert_eq!(
        access(&i).unwrap().events,
        [
            (Vector(6), false),
            (Vector(7), false),
            (Vector(6), true),
            (Vector(7), true)
        ]
    );
}

fn report(t: &mut Tx, fault: u32) {
    let ty = t.m.t_struct_unique(&[t.u32t]);
    t.m.deco(ty, 2, &[]);
    t.m.member_deco(ty, 0, 35, &[0]);
    let pointer = t.m.t_ptr(12, ty);
    let data = t.m.global(pointer, 12);
    t.m.deco(data, 34, &[1]);
    t.m.deco(data, 33, &[137]);
    t.interface.push(data);
    let h = t.helper_invocation();
    let helper = t.m.emit(op::LOAD, t.boolt, &[h]);
    let real = t.not_b(helper);
    let bits = t.ld(fault);
    let bad = t.nz(bits);
    let publish = t.and_b(real, bad);
    t.guarded(publish, |t| {
        let zero = t.cu(0);
        let ptr = t.m.emit(op::ACCESS_CHAIN, t.pword, &[data, zero]);
        t.atomic(op::ATOMIC_OR, ptr, bits);
    });
}

/// Export the register file to the private audit target, including the
/// preinitialized sentinels after a fault. This is not a guest export.
fn module(family: &str, wide: bool) -> Res<Vec<u32>> {
    let mut o = Options::graphics(Stage::Pixel, 6, 0x302);
    o.wave64 = wide;
    o.float_mode = 0xc0;
    o.ieee = false;
    let mut t = Tx::buffers(&o, 1, true);
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let lane = t.cu(0);
    let one = t.cu(1);
    t.set_sreg(126, one);
    t.set_sreg(127, lane);
    let sentinel = t.cu(0xbf80_0000);
    t.set_sreg(16, sentinel);
    for v in [4, 5, 8] {
        t.set_vreg(v, lane, sentinel);
    }
    let f = t.m.t_f32();
    let rgba = t.m.t_vec(f, 4);
    let frag = t.io_var(1, rgba, None, Some(15));
    let xy = t.m.emit(op::LOAD, rgba, &[frag]);
    let x = t.m.emit(op::COMPOSITE_EXTRACT, f, &[xy, 0]);
    let index = t.un(op::CONVERT_F_TO_U, x);
    let offset = t.opk(op::I_MUL, index, 4);
    let fault = t.var(0);
    init(&mut t, fault, 3)?;
    guard(&mut t, fault, |t| {
        for s in 0..6 {
            let v = t.load_word(s);
            t.set_sreg(s, v);
        }
        let active = t.sreg(3);
        let run = t.nz(active);
        t.when(run, |t| {
            let mut state = Pending::default();
            let scalar = if matches!(family, "typed" | "formatted" | "reg") {
                [0xf400_0402, 0x0400_0000]
            } else {
                SCALAR
            };
            let vector = match family {
                "typed" => [0xe8b0_2000, 0x8003_0406],
                "formatted" => [0xe000_2000, 0x8003_0406],
                _ => RAW,
            };
            let global = if family == "vector" {
                GLOBAL
            } else {
                [0xdc30_8000, 0x0804_0006]
            };
            let addr = if matches!(family, "typed" | "formatted") {
                index
            } else {
                offset
            };
            t.set_vreg(6, lane, addr);
            for code in [ROOT, scalar, vector, global] {
                if code == global {
                    if family == "vector" {
                        let lo = t.sreg(4);
                        let hi = t.sreg(5);
                        let address = t.op(op::I_ADD, lo, offset);
                        t.set_vreg(6, lane, address);
                        t.set_vreg(7, lane, hi);
                    } else {
                        t.set_vreg(6, lane, offset);
                    }
                }
                issue(&mut state, &code)?;
                let i = Isa::Ps5.decode(&code).unwrap();
                emit(t, fault, lane, &i)?;
                issue(&mut state, &[WAIT])?;
            }
            Ok(())
        })
    })?;
    report(&mut t, fault);
    let values = [
        t.sreg(16),
        t.vreg(4, lane),
        t.vreg(5, lane),
        t.vreg(8, lane),
    ];
    let channels = values.map(|v| t.m.emit(op::BITCAST, f, &[v]));
    let color = t.m.emit(op::COMPOSITE_CONSTRUCT, rgba, &channels);
    let out = t.io_var(3, rgba, Some(0), None);
    t.st(out, color);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(main, splice, false))
}

#[test]
fn exact_read_modules() {
    for family in ["raw", "reg", "typed", "formatted", "vector"] {
        for wide in [false, true] {
            let spv = module(family, wide).unwrap();
            assert_eq!(spv[0], 0x0723_0203);
            if let Some(dir) = std::env::var_os("PIXMEM_DRAW_DIR") {
                let path = std::path::PathBuf::from(dir).join(format!("{family}-{wide}.spv"));
                relift_cache::write_if_changed(
                    &path,
                    &spv.into_iter()
                        .flat_map(u32::to_le_bytes)
                        .collect::<Vec<_>>(),
                )
                .unwrap();
            }
        }
    }
}
