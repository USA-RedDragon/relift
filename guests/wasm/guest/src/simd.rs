//! The fixed-width SIMD proposal: stack effects from wasmparser and direct
//! lowering into checked memory operations, lane IR or static C helpers.

use relift_ir::{Builder, Endian, Order, Value, Width};
use wasmparser::{MemArg, Operator};

use crate::lift::{Ctx, address};

const W8: Width = Width::W8;
const W16: Width = Width::W16;
const W32: Width = Width::W32;
const W64: Width = Width::W64;
const W128: Width = Width::W128;

pub(crate) struct Simd {
    pub(crate) pops: u32,
    pub(crate) pushes: u32,
    intrinsic: &'static str,
    name: &'static str,
}

macro_rules! proposal {
    (simd, $op:ident, arity memarg $p:literal -> $r:literal) => {
        proposal!(simd, $op, arity $p -> $r)
    };
    (simd, $op:ident, arity $p:literal -> $r:literal) => {
        Some(Simd {
            pops: $p,
            pushes: $r,
            intrinsic: concat!("wasm.pure_simd_", stringify!($op)),
            name: stringify!($op),
        })
    };
    ($proposal:ident, $op:ident, $($other:tt)*) => { None };
}

macro_rules! shapes {
    ($( @$p:ident $op:ident $({ $($arg:ident: $ty:ty),* })? => $visit:ident ($($ann:tt)*) )*) => {
        pub(crate) fn shape(op: &Operator<'_>) -> Option<Simd> {
            match op {
                $(Operator::$op $({ $($arg: _),* })? => proposal!($p, $op, $($ann)*),)*
                _ => None,
            }
        }
    };
}

wasmparser::for_each_operator!(shapes);

#[derive(Clone, Copy)]
enum Load {
    Full,
    Extend(Width, bool),
    Splat(Width),
    Zero(Width),
    Lane(Width, u8),
}

impl Load {
    fn width(self) -> Width {
        match self {
            Self::Full => Width::W128,
            Self::Extend(..) => Width::W64,
            Self::Splat(w) | Self::Zero(w) | Self::Lane(w, _) => w,
        }
    }
}

#[derive(Clone, Copy)]
enum Memory {
    Load(Load),
    Store(Option<(Width, u8)>),
}

fn memory(op: &Operator<'_>) -> Option<(MemArg, Memory)> {
    use Load as L;
    use Memory as M;
    use Operator as O;
    let load = M::Load;
    let store = |w, lane| M::Store(Some((w, lane)));
    Some(match *op {
        O::V128Load { memarg } => (memarg, load(L::Full)),
        O::V128Load8x8S { memarg } => (memarg, load(L::Extend(W8, true))),
        O::V128Load8x8U { memarg } => (memarg, load(L::Extend(W8, false))),
        O::V128Load16x4S { memarg } => (memarg, load(L::Extend(W16, true))),
        O::V128Load16x4U { memarg } => (memarg, load(L::Extend(W16, false))),
        O::V128Load32x2S { memarg } => (memarg, load(L::Extend(W32, true))),
        O::V128Load32x2U { memarg } => (memarg, load(L::Extend(W32, false))),
        O::V128Load8Splat { memarg } => (memarg, load(L::Splat(W8))),
        O::V128Load16Splat { memarg } => (memarg, load(L::Splat(W16))),
        O::V128Load32Splat { memarg } => (memarg, load(L::Splat(W32))),
        O::V128Load64Splat { memarg } => (memarg, load(L::Splat(W64))),
        O::V128Load32Zero { memarg } => (memarg, load(L::Zero(W32))),
        O::V128Load64Zero { memarg } => (memarg, load(L::Zero(W64))),
        O::V128Load8Lane { memarg, lane } => (memarg, load(L::Lane(W8, lane))),
        O::V128Load16Lane { memarg, lane } => (memarg, load(L::Lane(W16, lane))),
        O::V128Load32Lane { memarg, lane } => (memarg, load(L::Lane(W32, lane))),
        O::V128Load64Lane { memarg, lane } => (memarg, load(L::Lane(W64, lane))),
        O::V128Store { memarg } => (memarg, M::Store(None)),
        O::V128Store8Lane { memarg, lane } => (memarg, store(W8, lane)),
        O::V128Store16Lane { memarg, lane } => (memarg, store(W16, lane)),
        O::V128Store32Lane { memarg, lane } => (memarg, store(W32, lane)),
        O::V128Store64Lane { memarg, lane } => (memarg, store(W64, lane)),
        _ => return None,
    })
}

fn splat(b: &mut Builder, mut v: Value) -> Value {
    while b.width(v) != Width::W128 {
        v = b.concat(v, v);
    }
    v
}

fn lane(b: &mut Builder, vec: Value, w: Width, i: u32) -> Value {
    b.extract(vec, i * w.bits(), w)
}

fn pack(b: &mut Builder, values: &[Value]) -> Value {
    if values.len() == 1 {
        return values[0];
    }
    let (lo, hi) = values.split_at(values.len() / 2);
    let lo = pack(b, lo);
    let hi = pack(b, hi);
    b.concat(hi, lo)
}

fn replace(b: &mut Builder, vec: Value, val: Value, index: u32) -> Value {
    let w = b.width(val);
    let values: Vec<_> = (0..128 / w.bits())
        .map(|i| if i == index { val } else { lane(b, vec, w, i) })
        .collect();
    pack(b, &values)
}

fn lift_memory(cx: &Ctx<'_>, b: &mut Builder, d: u32, memarg: &MemArg, m: Memory) {
    match m {
        Memory::Load(load) => {
            let w = load.width();
            let ea = address(cx, b, d, memarg, w.bits() / 8);
            let val = b.load(ea, w, Endian::Little, Order::Plain);
            let res = match load {
                Load::Full => val,
                Load::Zero(_) => {
                    let low = b.zext(val, Width::W64);
                    let hi = b.konst(Width::W64, 0);
                    b.concat(hi, low)
                }
                Load::Splat(_) => splat(b, val),
                Load::Lane(_, i) => {
                    let vec = cx.get(b, d + 1, Width::W128);
                    replace(b, vec, val, u32::from(i))
                }
                Load::Extend(small, signed) => {
                    let dst = Width::new(small.bits() * 2);
                    let lanes: Vec<_> = (0..64 / small.bits())
                        .map(|i| {
                            let x = lane(b, val, small, i);
                            if signed {
                                b.sext(x, dst)
                            } else {
                                b.zext(x, dst)
                            }
                        })
                        .collect();
                    pack(b, &lanes)
                }
            };
            cx.put(b, d, res);
        }
        Memory::Store(l) => {
            let w = l.map_or(Width::W128, |(w, _)| w);
            let ea = address(cx, b, d, memarg, w.bits() / 8);
            let vec = cx.get(b, d + 1, Width::W128);
            let val = l.map_or(vec, |(w, i)| lane(b, vec, w, u32::from(i)));
            b.store(ea, val, Endian::Little, Order::Plain);
        }
    }
}

fn lane_width(name: &str) -> Width {
    match &name[..name.find('x').expect("SIMD lane type")] {
        "I8" => Width::W8,
        "I16" => Width::W16,
        "I32" | "F32" => Width::W32,
        "I64" | "F64" => Width::W64,
        _ => unreachable!("unknown fixed SIMD lane layout"),
    }
}

pub(crate) fn lift(cx: &Ctx<'_>, b: &mut Builder, op: &Operator<'_>, h: u32, simd: Simd) {
    use Operator as O;
    let d = h - simd.pops;
    if let Some((memarg, m)) = memory(op) {
        lift_memory(cx, b, d, &memarg, m);
        return;
    }
    let name = simd.name;
    let v = match *op {
        O::V128Const { value } => {
            let bytes = *value.bytes();
            let lo = b.konst(
                W64,
                u128::from(u64::from_le_bytes(bytes[..8].try_into().unwrap())),
            );
            let hi = b.konst(
                W64,
                u128::from(u64::from_le_bytes(bytes[8..].try_into().unwrap())),
            );
            b.concat(hi, lo)
        }
        O::I8x16Shuffle { lanes } => {
            let x = cx.get(b, d, W128);
            let y = cx.get(b, d + 1, W128);
            let bytes = lanes.map(|i| lane(b, if i < 16 { x } else { y }, W8, u32::from(i % 16)));
            pack(b, &bytes)
        }
        O::I8x16ExtractLaneS { lane: i }
        | O::I8x16ExtractLaneU { lane: i }
        | O::I16x8ExtractLaneS { lane: i }
        | O::I16x8ExtractLaneU { lane: i }
        | O::I32x4ExtractLane { lane: i }
        | O::F32x4ExtractLane { lane: i }
        | O::I64x2ExtractLane { lane: i }
        | O::F64x2ExtractLane { lane: i } => {
            let w = lane_width(name);
            let vec = cx.get(b, d, W128);
            let x = lane(b, vec, w, u32::from(i));
            if name.ends_with('S') {
                b.sext(x, W32)
            } else {
                x
            }
        }
        O::I8x16ReplaceLane { lane: i }
        | O::I16x8ReplaceLane { lane: i }
        | O::I32x4ReplaceLane { lane: i }
        | O::F32x4ReplaceLane { lane: i }
        | O::I64x2ReplaceLane { lane: i }
        | O::F64x2ReplaceLane { lane: i } => {
            let vec = cx.get(b, d, W128);
            let val = cx.get(b, d + 1, lane_width(name));
            replace(b, vec, val, u32::from(i))
        }
        _ if name.ends_with("Splat") => {
            let x = cx.get(b, d, lane_width(name));
            splat(b, x)
        }
        _ => {
            let shift = name.ends_with("Shl") || name.ends_with("ShrS") || name.ends_with("ShrU");
            let args: Vec<_> = (0..simd.pops)
                .map(|i| cx.get(b, d + i, if shift && i == 1 { W32 } else { W128 }))
                .collect();
            let scalar = name.ends_with("Bitmask") || name.ends_with("True");
            b.intrinsic(simd.intrinsic, &args, Some(if scalar { W32 } else { W128 }))
        }
    };
    cx.put(b, d, v);
}
