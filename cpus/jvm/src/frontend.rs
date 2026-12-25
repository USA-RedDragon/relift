//! The JVM [`Frontend`] for one method: lifting through [`crate::lift`] at
//! the depths of the stack pass, and the context layout the Java guest's
//! runtime gives a frame.
//!
//! Local `li` is the context field `c->l[i]`, operand slot `si` is
//! `c->s[i]` and the result register is `c->res`; the emitter keeps them in
//! C locals inside a function. A runtime call (`rl_j_*`, listed in
//! [`crate::PRIMS`]) is the `jobj.h` function of that name: the thread's
//! `rl_j_env *e` first when it takes one, a class id read as
//! `rl_j_classes[id]` and a linkage-name id as `rl_j_link_names[id]` (the
//! program's tables), and `rl_j_element`'s address as an offset into the
//! heap region `mem`, the address space of the lifted loads and stores (0,
//! the null reference's word, while an exception is pending; the block
//! leaves before it uses it).

use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};

use crate::lift::{CONT, Frame, PENDING, TRAP_DIV_ZERO, TRAP_NULL, TRAP_THROW, lift, prim_of};
use crate::pool::Resolver;
use crate::regs;
use crate::stack::Depths;

/// The frontend for one method: its code at address `base`, its frame,
/// its depths and the resolver of its class.
pub struct Jvm<'a> {
    /// The method's code.
    pub code: &'a [u8],
    /// The address of byte 0 of the code.
    pub base: u64,
    /// The frame.
    pub frame: Frame,
    /// The depths of the stack pass.
    pub depths: &'a Depths,
    /// The resolver.
    pub resolver: &'a dyn Resolver,
}

impl Frontend for Jvm<'_> {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::frame(self.frame.locals, self.frame.stack)
    }

    fn stack_pointer(&self) -> Option<Reg> {
        None
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, _bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let fail = |message: String| LiftFailure { insn: 0, message };
        if pc & PENDING != 0 {
            let b = relift_ir::Builder::new(self.regs(), Width::W64, pc);
            return Ok(b.finish(
                0,
                relift_ir::Exit {
                    next: relift_ir::Next::Const(pc & !PENDING),
                    flow: relift_ir::Flow::Trap(TRAP_THROW),
                },
            ));
        }
        let off = (pc & !CONT).wrapping_sub(self.base) as usize;
        let at = if pc & CONT != 0 {
            (0..off)
                .rev()
                .find(|i| self.depths.get(*i).is_some())
                .ok_or_else(|| fail("a continuation without its invoke".into()))?
        } else {
            off
        };
        let depth = self
            .depths
            .get(at)
            .ok_or_else(|| fail(format!("byte {at} is no reachable instruction")))?;
        let l = lift(
            self.code,
            at,
            self.base + at as u64,
            self.frame,
            depth,
            self.resolver,
        )
        .map_err(|e| LiftFailure {
            insn: self.code.get(at).copied().map_or(0, u64::from),
            message: e.to_string(),
        })?;
        if pc & CONT != 0 {
            return l
                .cont
                .ok_or_else(|| fail(format!("the instruction at byte {at} has no continuation")));
        }
        Ok(l.block)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/jvm/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        let l = self.frame.locals;
        if reg == regs::res(l, self.frame.stack) {
            Home::Field("c->res".into())
        } else if reg.0 < l {
            Home::Field(format!("c->l[{}]", reg.0))
        } else {
            Home::Field(format!("c->s[{}]", reg.0 - l))
        }
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        let p = prim_of(name)?;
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
        Some(match name {
            "rl_j_pending" => "(e->exc != 0)".into(),
            "rl_j_class_init" => format!(
                "(rl_j_class_ready({cls}) ? (void)0 : rl_j_class_init({}))",
                all.join(", "),
                cls = all[1]
            ),
            "rl_j_array_new_multi" if all.len() > 3 => format!(
                "rl_j_array_new_multi({}, (const int32_t[]){{{}}})",
                all[..3].join(", "),
                all[3..].join(", ")
            ),
            "rl_j_element" => format!(
                "({{ uint8_t *p_ = rl_j_element({}); p_ ? (uint64_t)(p_ - mem) : 0; }})",
                all.join(", ")
            ),
            "rl_j_frem" => format!("fmodf({})", all.join(", ")),
            "rl_j_drem" => format!("fmod({})", all.join(", ")),
            _ => format!("{name}({})", all.join(", ")),
        })
    }

    fn clock(&self) -> Option<&'static str> {
        None
    }

    fn trap(&self, code: u32) -> String {
        match code {
            TRAP_DIV_ZERO => "rl_j_throw_arith(e)".into(),
            TRAP_NULL => "rl_j_throw_npe(e)".into(),
            TRAP_THROW => "rl_j_unwind(e)".into(),
            _ => format!("rl_trap(c, mem, {code:#x}u)"),
        }
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "NULL"
    }

    fn fp(
        &self,
        _op: FpOp,
        _from: Width,
        _to: Width,
        _args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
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
