//! The frontend the emitter writes the program's methods with: every
//! method is a C function over its own frame of `slots` 32-bit slots
//! (`rlj_f`, the context's frame pointer at entry), `res` in the context,
//! the thread's `rl_j_env *e`, and the heap region as `mem`. Slots live
//! in the frame, not in C locals, so the collector's conservative frame
//! scan sees every reference a method holds.
//!
//! A call is the guest intrinsic `jvm.call.<method>` (or `jvm.call` with a
//! code address first): the arguments go to the callee's frame, which
//! starts `slots` slots above the caller's, and the call returns with the
//! callee's result in `c->res` or an exception pending.

use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};

use crate::lift::regs;

/// The C name of the function of method `id`.
pub fn method_name(id: u32) -> String {
    format!("rlj_m_{id}")
}

/// The C name of the body of synchronized method `id`, which its
/// function ([`method_name`]) calls holding the method's monitor.
pub fn body_name(id: u32) -> String {
    format!("rlj_b_{id}")
}

/// The frontend of one program.
pub struct Java {
    /// Slots of every frame.
    pub slots: u16,
    /// The C function of each method id.
    pub names: Vec<String>,
}

impl Java {
    fn call(&self, callee: &str, args: &[String]) -> String {
        let s = self.slots;
        let mut t = format!(
            "({{ extern RL_LIFTED({callee}); uint32_t *rlj_n = rlj_f + {s}; if (RL_UNLIKELY(rlj_n + {s} > c->fp_hi)) rl_jvm_overflow(e); else {{ "
        );
        for (i, a) in args.iter().enumerate() {
            t.push_str(&format!("rlj_n[{i}] = (uint32_t)({a}); "));
        }
        t.push_str(&format!(
            "c->fp = rlj_n; {callee}(c, mem); c->fp = rlj_f; }} c->res; }})"
        ));
        t
    }

    fn call_dynamic(&self, target: &str, args: &[String]) -> String {
        let s = self.slots;
        let mut t = format!(
            "({{ rl_fn rlj_t = (rl_fn)(uintptr_t)({target}); uint32_t *rlj_n = rlj_f + {s}; if (!rlj_t) {{ }} else if (RL_UNLIKELY(rlj_n + {s} > c->fp_hi)) rl_jvm_overflow(e); else {{ "
        );
        for (i, a) in args.iter().enumerate() {
            t.push_str(&format!("rlj_n[{i}] = (uint32_t)({a}); "));
        }
        t.push_str("c->fp = rlj_n; rlj_t(c, mem); c->fp = rlj_f; } c->res; })");
        t
    }
}

impl Frontend for Java {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs(self.slots)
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
            message: "the Java guest lifts every method before it emits".into(),
        })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/jvm/abi.h"]
    }

    fn function_frame(
        &self,
        _entry: u64,
        name: &str,
        _piece: Option<usize>,
    ) -> Option<(String, String)> {
        Some((
            format!(
                "\nRL_TEXT RL_LIFTED({name})\n{{\n    uint32_t *rlj_f = c->fp;\n    rl_j_env *e = c->env;\n"
            ),
            "}\n".into(),
        ))
    }

    fn live_after_return(&self, _entry: u64, reg: Reg) -> bool {
        reg.0 == self.slots
    }

    fn home(&self, reg: Reg) -> Home {
        if reg.0 == self.slots {
            Home::Field("c->res".into())
        } else {
            Home::Field(format!("rlj_f[{}]", reg.0))
        }
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        if let Some(id) = name.strip_prefix("jvm.call.") {
            let id: usize = id.parse().ok()?;
            return Some(format!(
                "(e->exc ? (uint64_t)0 : {})",
                self.call(self.names.get(id)?, args)
            ));
        }
        Some(match name {
            "jvm.call" => format!(
                "(e->exc ? (uint64_t)0 : {})",
                self.call_dynamic(&args[0], &args[1..])
            ),
            "jvm.take" => "rl_j_exception_take(e)".into(),
            "jvm.pure_catch" => format!("rl_j_instanceof(e->exc, rl_j_classes[{}])", args[0]),
            "jvm.poll" => "rl_jvm_poll(e)".into(),
            "jvm.pure_static" => format!(
                "((uint64_t)(uintptr_t)(rl_jvm_statics + ({})) - (uint64_t)(uintptr_t)mem)",
                args[0]
            ),
            "jvm.throw_arith" => "rl_j_throw_arith(e)".into(),
            "jvm.throw_npe" => "rl_j_throw_npe(e)".into(),
            "rl_j_pending" => "(e->exc != 0)".into(),
            _ => {
                let p = relift_cpu_jvm::prim_of(name)?;
                let mut all: Vec<String> = Vec::new();
                if p.env {
                    all.push("e".into());
                }
                for (i, a) in args.iter().enumerate() {
                    all.push(if p.classes.contains(&i) {
                        format!("rl_j_classes[{a}]")
                    } else if p.name_arg == Some(i) {
                        format!("rl_j_link_names[{a}]")
                    } else {
                        a.clone()
                    });
                }
                match name {
                    "rl_j_class_init" => format!(
                        "(rl_j_class_ready({cls}) ? (void)0 : rl_j_class_init({}))",
                        all.join(", "),
                        cls = all[1]
                    ),
                    "rl_j_array_new_multi" if all.len() > 3 => format!(
                        "rl_j_array_new_multi({}, (const int32_t[]){{{}}})",
                        all[..3].join(", "),
                        all[3..]
                            .iter()
                            .map(|a| format!("(int32_t)({a})"))
                            .collect::<Vec<_>>()
                            .join(", ")
                    ),
                    "rl_j_element" => format!(
                        "({{ uint8_t *p_ = rl_j_element({}); p_ ? (uint64_t)(p_ - mem) : 0; }})",
                        all.join(", ")
                    ),
                    "rl_j_vcall_target" | "rl_j_icall_target" => {
                        format!("(uint64_t)(uintptr_t){name}({})", all.join(", "))
                    }
                    "rl_j_frem" => format!("fmodf({})", all.join(", ")),
                    "rl_j_drem" => format!("fmod({})", all.join(", ")),
                    _ => format!("{name}({})", all.join(", ")),
                }
            }
        })
    }

    fn clock(&self) -> Option<&'static str> {
        None
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "NULL"
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        let (f, t) = (from.bits(), to.bits());
        let name = match op {
            FpOp::Add => format!("f{f}_add"),
            FpOp::Sub => format!("f{f}_sub"),
            FpOp::Mul => format!("f{f}_mul"),
            FpOp::Div => format!("f{f}_div"),
            FpOp::ToSInt(relift_ir::FpRound::Zero) => format!("f{f}_s{t}"),
            FpOp::FromSInt => format!("s{f}_f{t}"),
            FpOp::Convert => format!("f{f}_f{t}"),
            _ => return None,
        };
        Some(format!("rl_jvm_{name}({})", args.join(", ")))
    }

    fn crypto(&self, _op: CryptoOp, _arg: &str) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, _code: u32, _pc: u64, _insn: u64) -> Option<String> {
        None
    }
}
