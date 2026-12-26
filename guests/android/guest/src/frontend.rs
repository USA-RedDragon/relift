//! The frontend the emitter writes the program's methods with, over the
//! frame ABI of `runtime/cpus/jvm` (`relift/jvm/abi.h`): every method is a
//! C function over its own frame of `slots` 32-bit words (`rlj_f`, the
//! context's frame pointer at entry), `res` in the context, the thread's
//! `rl_j_env *e`, and the heap region as `mem`. Registers live in the
//! frame, not in C locals, so the collector's conservative frame scan sees
//! every reference a method holds.
//!
//! A call is the guest intrinsic `dvk.call.<method>` (or `dvk.call` with a
//! code address first): the argument words go to the callee's frame from
//! slot 0, `slots` words above the caller's, and the call returns with the
//! callee's result in `c->res` or an exception pending. A throw, catch or
//! unwind intrinsic names its site, `dvk.<what>.<method>.<position>`,
//! which becomes an `rl_j_site` of the method's `rld_mi_<method>`.

use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};

use crate::lift::regs;

/// The C name of the function of method `id`.
pub fn method_name(id: u32) -> String {
    format!("rld_m_{id}")
}

/// The C name of the `rl_j_method_info` of method `id`.
pub fn info_name(id: u32) -> String {
    format!("rld_mi_{id}")
}

/// The frontend of one program.
pub struct Android {
    /// Words of every frame.
    pub slots: u16,
    /// The C function of each method id.
    pub names: Vec<String>,
    /// The `fill-array-data` payloads: element width, count, bytes.
    pub payloads: Vec<(u32, u32, Vec<u8>)>,
}

fn site(m: &str, pos: &str) -> String {
    format!("({{ static const rl_j_site rld_s = {{ &rld_mi_{m}, {pos}u }}; &rld_s; }})")
}

impl Android {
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

    fn sited(what: &str, m: &str, pos: &str, args: &[String]) -> Option<String> {
        let s = site(m, pos);
        let body = match what {
            "throw" => format!("rl_j_throw_at(e, (rl_j_ref)({}), {s})", args.first()?),
            "throw_npe" => format!("rl_j_throw_npe(e); rl_j_unwind_site(e, {s})"),
            "throw_arith" => format!("rl_j_throw_arith(e); rl_j_unwind_site(e, {s})"),
            "throw_index" => format!(
                "rl_j_throw_index(e, (int32_t)({}), (int32_t)({})); rl_j_unwind_site(e, {s})",
                args.first()?,
                args.get(1)?
            ),
            "unwind" => format!("rl_j_unwind_site(e, {s})"),
            "catch" => format!("(uint64_t)rl_j_catch_site(e, {s})"),
            _ => return None,
        };
        Some(format!(
            "({{ extern const rl_j_method_info rld_mi_{m}; {body}; }})"
        ))
    }
}

/// The C function of a runtime primitive the lifter calls: whether it
/// takes `e` first, its arguments that are class ids, and its argument
/// that is a linkage-name id.
fn prim(name: &str) -> Option<(bool, &'static [usize], Option<usize>)> {
    Some(match name {
        "rl_j_new" | "rl_j_class_init" | "rl_j_array_new" | "rl_j_class_object" => {
            (true, &[0], None)
        }
        "rl_j_checkcast" | "rl_j_icall_target" => (true, &[1], None),
        "rl_j_instanceof" => (false, &[1], None),
        "rl_j_throw_linkage" => (true, &[], Some(1)),
        "rl_j_monitor_enter" | "rl_j_monitor_exit" | "rl_j_string" | "rl_j_vcall_target"
        | "rl_j_astore_ref" => (true, &[], None),
        "rl_j_frem" | "rl_j_drem" => (false, &[], None),
        _ => return None,
    })
}

impl Frontend for Android {
    fn granule(&self) -> u64 {
        2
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
            message: "the Android guest lifts every method before it emits".into(),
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
        if let Some(id) = name.strip_prefix("dvk.call.") {
            let id: usize = id.parse().ok()?;
            return Some(format!(
                "(e->exc ? (uint64_t)0 : {})",
                self.call(self.names.get(id)?, args)
            ));
        }
        if let Some(id) = name.strip_prefix("dvk.fill.") {
            let (w, n, bytes) = self.payloads.get(id.parse::<usize>().ok()?)?;
            let data = if bytes.is_empty() {
                "0".to_string()
            } else {
                bytes
                    .iter()
                    .map(|b| format!("{b}"))
                    .collect::<Vec<_>>()
                    .join(",")
            };
            return Some(format!(
                "({{ static const uint8_t rld_d[] = {{{data}}}; rl_j_array_fill(e, (rl_j_ref)({}), rld_d, {w}u, {n}u); }})",
                args.first()?
            ));
        }
        let parts: Vec<&str> = name.split('.').collect();
        if let ["dvk", what, m, pos] = parts.as_slice() {
            return Self::sited(what, m, pos, args);
        }
        Some(match name {
            "dvk.call" => format!(
                "(e->exc ? (uint64_t)0 : {})",
                self.call_dynamic(&args[0], &args[1..])
            ),
            "dvk.pending" => "(e->exc != 0)".into(),
            "dvk.poll" => "rl_jvm_poll(e)".into(),
            "dvk.pure_catch" => format!("rl_j_exception_is(e, rl_j_classes[{}])", args[0]),
            "dvk.pure_static" => format!(
                "((uint64_t)(uintptr_t)(rl_jvm_statics + ({})) - (uint64_t)(uintptr_t)mem)",
                args[0]
            ),
            _ => {
                let (env, classes, name_arg) = prim(name)?;
                let mut all: Vec<String> = Vec::new();
                if env {
                    all.push("e".into());
                }
                for (i, a) in args.iter().enumerate() {
                    all.push(if classes.contains(&i) {
                        format!("rl_j_classes[{a}]")
                    } else if name_arg == Some(i) {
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
                    "rl_j_vcall_target" | "rl_j_icall_target" => {
                        format!("(uint64_t)(uintptr_t){name}({})", all.join(", "))
                    }
                    "rl_j_frem" => format!(
                        "rl_jvm_fb(fmodf(rl_jvm_f({}), rl_jvm_f({})))",
                        args[0], args[1]
                    ),
                    "rl_j_drem" => format!(
                        "rl_jvm_db(fmod(rl_jvm_d({}), rl_jvm_d({})))",
                        args[0], args[1]
                    ),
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
