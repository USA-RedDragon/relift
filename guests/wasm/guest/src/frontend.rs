//! The WebAssembly frontend: the register window and the C the emitter
//! writes for floating point, intrinsics and traps.

use std::collections::HashMap;
use std::sync::Mutex;

use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, FpOp, FpRound, Reg, RegDecl, RegFile, Width};

/// The frontend of one module: the memory size, `globals` globals, then
/// `frame` window slots.
#[derive(Debug)]
pub struct Wasm {
    pub(crate) abi: Option<crate::direct::Abi>,
    regs: RegFile,
    globals: u16,
    stride: u32,
}

static FILES: Mutex<Option<HashMap<(usize, usize), RegFile>>> = Mutex::new(None);

fn leak(s: String) -> &'static str {
    Box::leak(s.into_boxed_str())
}

impl Wasm {
    /// The frontend of a module with `globals` globals whose largest frame
    /// has `frame` slots.
    ///
    /// # Panics
    ///
    /// More than 65,535 slots in all.
    pub fn new(globals: usize, frame: usize) -> Wasm {
        Self::with_stride(globals, frame, 1)
    }

    pub(crate) fn with_stride(globals: usize, frame: usize, stride: u32) -> Wasm {
        let globals = globals * stride as usize;
        assert!(
            1 + globals + frame <= usize::from(u16::MAX),
            "too many slots"
        );
        let mut files = FILES.lock().unwrap_or_else(|e| e.into_inner());
        let regs = *files
            .get_or_insert_with(HashMap::new)
            .entry((globals, frame))
            .or_insert_with(|| {
                let mut d = vec![RegDecl {
                    name: "msize",
                    width: Width::W64,
                }];
                d.extend((0..globals).map(|i| RegDecl {
                    name: leak(format!("g{i}")),
                    width: Width::W64,
                }));
                d.extend((0..frame).map(|i| RegDecl {
                    name: leak(format!("s{i}")),
                    width: Width::W64,
                }));
                RegFile::new("wasm", Box::leak(d.into_boxed_slice()))
            });
        Wasm {
            regs,
            globals: globals as u16,
            stride,
            abi: None,
        }
    }

    /// The memory size in bytes.
    pub fn msize(&self) -> Reg {
        Reg(0)
    }

    /// Global `i`.
    pub fn global(&self, i: u32) -> Reg {
        Reg(1 + i as u16)
    }

    pub(crate) fn stride(&self) -> u32 {
        self.stride
    }

    pub(crate) fn global_hi(&self, i: u32) -> Reg {
        debug_assert_eq!(self.stride, 2);
        self.global(u32::from(self.globals) / 2 + i)
    }

    /// Window slot `i`.
    pub fn slot(&self, i: u32) -> Reg {
        Reg(1 + self.globals + i as u16)
    }
}

fn bits(w: Width) -> u32 {
    w.bits()
}

impl Frontend for Wasm {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        self.regs
    }

    fn stack_pointer(&self) -> Option<Reg> {
        None
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, _bytes: &[u8], _pc: u64) -> Result<Block, LiftFailure> {
        Err(LiftFailure {
            insn: 0,
            message: "wasm instructions are lifted per function (relift_wasm::lift)".into(),
        })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/wasm/abi.h"]
    }

    fn function_frame(
        &self,
        entry: u64,
        name: &str,
        piece: Option<usize>,
    ) -> Option<(String, String)> {
        Some(self.abi.as_ref()?.frame(entry, name, piece))
    }

    fn call_statement(&self, target: u64) -> Option<String> {
        Some(self.abi.as_ref()?.call(target))
    }

    fn live_after_return(&self, entry: u64, reg: Reg) -> bool {
        let i = u32::from(reg.0);
        let g = u32::from(self.globals);
        match &self.abi {
            Some(abi) if i > g => abi.reads_after_return(entry, (i - 1 - g) as usize),
            _ => true,
        }
    }

    fn home(&self, reg: Reg) -> Home {
        let i = u32::from(reg.0);
        let g = u32::from(self.globals);
        Home::Field(match i {
            0 => "c->mem_size".into(),
            _ if i <= g => format!("c->g[{}]", i - 1),
            _ if self.abi.is_some() => format!("slots[{}]", i - 1 - g),
            _ => format!("c->fp[{}]", i - 1 - g),
        })
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        let a = |i: usize| args.get(i).cloned().unwrap_or_default();
        Some(match name {
            "wasm.grow" => format!("rl_wasm_grow(c, mem, {}, (uint32_t){})", a(0), a(1)),
            "wasm.pure_size" => "rl_wasm_size(c)".into(),
            "wasm.pure_seg_len" => format!("rl_wasm_seg_len(c, {})", a(0)),
            "wasm.init" => format!("rl_wasm_init_seg(c, mem, {})", args.join(", ")),
            "wasm.drop" => format!("(void)(c->dropped[{}] = 1)", a(0)),
            "wasm.pure_elem_len" => format!("rl_wasm_elem_len(c, {})", a(0)),
            "wasm.pure_table_size" => format!("(uint64_t)c->tables[{}].size", a(0)),
            "wasm.table_get" => format!("c->tables[{}].e[{}].value", a(0), a(1)),
            "wasm.table_grow" => format!("rl_wasm_table_grow(c, {})", args.join(", ")),
            "wasm.table_set" => format!("rl_wasm_table_set(c, {})", args.join(", ")),
            "wasm.table_init" => format!("rl_wasm_table_init(c, {})", args.join(", ")),
            "wasm.table_copy" => format!("rl_wasm_table_copy(c, {})", args.join(", ")),
            "wasm.table_fill" => format!("rl_wasm_table_fill(c, {})", args.join(", ")),
            "wasm.elem_drop" => format!("(void)(c->elem_dropped[{}] = 1)", a(0)),
            "wasm.wait" => format!("rl_wasm_wait(c, mem, {})", args.join(", ")),
            "wasm.notify" => format!("rl_wasm_notify(c, mem, {}, (uint32_t){})", a(0), a(1)),
            "wasm.copy" => format!(
                "memmove(mem + (uint64_t){}, mem + (uint64_t){}, (size_t){})",
                a(0),
                a(1),
                a(2)
            ),
            "wasm.fill" => format!(
                "memset(mem + (uint64_t){}, (int)(uint8_t){}, (size_t){})",
                a(0),
                a(1),
                a(2)
            ),
            _ if name.starts_with("wasm.pure_simd_") => {
                let f = name.strip_prefix("wasm.pure_simd_")?;
                format!("rl_wasm_simd_{f}({})", args.join(", "))
            }
            _ if name.starts_with("wasm.pure_lazy_") => {
                let f = name.strip_prefix("wasm.pure_lazy_")?;
                format!("rl_wasm_lazy_{f}({})", args.join(", "))
            }
            _ => {
                let f = name.strip_prefix("wasm.")?;
                format!("rl_wasm_{f}({})", args.join(", "))
            }
        })
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_wasm_trap(c, mem, {code}u, 0)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "0"
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        let (f, t) = (bits(from), bits(to));
        let x = args.join(", ");
        let name = match op {
            FpOp::Add => format!("f{f}_add"),
            FpOp::Sub => format!("f{f}_sub"),
            FpOp::Mul => format!("f{f}_mul"),
            FpOp::Div => format!("f{f}_div"),
            FpOp::Sqrt => format!("f{f}_sqrt"),
            FpOp::RoundInt(FpRound::Ceil) => format!("f{f}_ceil"),
            FpOp::RoundInt(FpRound::Floor) => format!("f{f}_floor"),
            FpOp::RoundInt(FpRound::Zero) => format!("f{f}_trunc"),
            FpOp::RoundInt(FpRound::TiesEven) => format!("f{f}_nearest"),
            FpOp::ToSInt(FpRound::Zero) => format!("f{f}_s{t}"),
            FpOp::ToUInt(FpRound::Zero) => format!("f{f}_u{t}"),
            FpOp::FromSInt => format!("s{f}_f{t}"),
            FpOp::FromUInt => format!("u{f}_f{t}"),
            FpOp::Convert if f == 32 => "promote".into(),
            FpOp::Convert => "demote".into(),
            _ => return None,
        };
        Some(format!("rl_wasm_{name}({x})"))
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, pc: u64, _insn: u64) -> Option<String> {
        Some(format!("rl_wasm_trap(c, mem, {code}u, UINT64_C({pc:#x}))"))
    }

    fn terminal_guard_registers(&self, _code: u32) -> Option<usize> {
        Some(self.slot(0).index())
    }

    fn guard_ends(&self, _code: u32) -> bool {
        true
    }
}
