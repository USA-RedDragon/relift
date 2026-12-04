//! `<api>.c`: the OpenGL or EGL forwarding of a 64-bit Linux guest (x86-64
//! or AArch64), from the commands [`crate::glreg`] read.
//!
//! Guest and host share the LP64 data model, so nothing is converted:
//! integers, floats and pointer-sized integers pass as they are, opaque
//! handles are the host pointers themselves (a guest only passes them
//! back), and data pointers point into the guest window in place. What is
//! left is the calling convention: the guest passes arguments in registers
//! then stack slots, which the generator assigns statically for the ABI
//! (`tg64_ai`, `tg64_af` and `tg64_as` read them through the CPU layer),
//! lists of pointers (`glShaderSource`), pointers GL gives back and
//! strings. A GL parameter that holds a buffer offset while a buffer is
//! bound goes through `tg64_gl_offset`.

use std::fmt::Write;

use crate::Error;
use crate::config::Config;
use crate::emit_gl::{c_type, host_param_type};
use crate::glreg::{Api, Cmd, Param, Ty};

/// A 64-bit guest's calling convention.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cc {
    /// System V x86-64: six integer registers, eight vector registers.
    SysV,
    /// AAPCS64: eight integer registers, eight vector registers.
    Aapcs64,
}

impl Cc {
    /// The convention of a configuration's `target.abi`.
    pub fn by_abi(abi: &str) -> Option<Cc> {
        match abi {
            "x86_64" => Some(Cc::SysV),
            "aarch64" => Some(Cc::Aapcs64),
            _ => None,
        }
    }

    fn int_regs(self) -> usize {
        match self {
            Cc::SysV => 6,
            Cc::Aapcs64 => 8,
        }
    }

    fn name(self) -> &'static str {
        match self {
            Cc::SysV => "x86-64",
            Cc::Aapcs64 => "AArch64",
        }
    }
}

/// Where the guest put each parameter: the C expression of its raw 64 bits.
fn sources(api: &Api, cmd: &Cmd, cc: Cc) -> Vec<String> {
    let (mut ints, mut flts, mut stack) = (0, 0, 0);
    let mut out = Vec::new();
    for p in &cmd.params {
        let float = p.ptr == 0 && matches!(api.ty(&p.ty), Ty::Float(_));
        if float && flts < 8 {
            out.push(format!("tg64_af(k, {flts})"));
            flts += 1;
        } else if !float && ints < cc.int_regs() {
            out.push(format!("tg64_ai(k, {ints})"));
            ints += 1;
        } else {
            out.push(format!("tg64_as(k, {stack})"));
            stack += 1;
        }
    }
    out
}

struct Ctx<'a> {
    api: &'a Api,
    cfg: &'a Config,
    cmd: &'a Cmd,
    src: Vec<String>,
}

impl Ctx<'_> {
    fn key(&self, p: &Param) -> String {
        format!("{}.{}", self.cmd.name, p.name)
    }

    fn binding(&self, p: &Param) -> Result<Option<String>, Error> {
        let key = self.key(p);
        for (b, list) in &self.cfg.offsets {
            if list.contains(&key) {
                let v =
                    self.api.enums.get(b).ok_or_else(|| {
                        Error(format!("offset binding {b} is not in the registry"))
                    })?;
                return Ok(Some(v.clone()));
            }
        }
        Ok(None)
    }

    /// The element count of a pointer parameter, read from the argument it names.
    fn count(&self, p: &Param) -> Result<Option<String>, Error> {
        let len = self
            .cfg
            .lens
            .get(&self.key(p))
            .cloned()
            .or_else(|| p.len.clone());
        let Some(len) = len else { return Ok(None) };
        let j = self
            .cmd
            .params
            .iter()
            .position(|q| q.name == len && q.ptr == 0)
            .ok_or_else(|| {
                Error(format!(
                    "{}: count {len} of {} is not a parameter",
                    self.cmd.name, p.name
                ))
            })?;
        let s = &self.src[j];
        Ok(Some(match self.api.ty(&self.cmd.params[j].ty) {
            Ty::Int(4, _) => format!("(uint64_t)tg_count((uint32_t){s})"),
            _ => format!("(uint64_t){s}"),
        }))
    }
}

/// Emits one thunk.
fn emit_thunk(
    api: &Api,
    cfg: &Config,
    cmd: &Cmd,
    idx: usize,
    pfx: &str,
    cc: Cc,
    o: &mut String,
) -> Result<(), Error> {
    let cx = Ctx {
        api,
        cfg,
        cmd,
        src: sources(api, cmd, cc),
    };
    let name = &cmd.name;
    let fail = |what: &str| Error(format!("{name}: {what}; list it in hand_commands"));
    writeln!(
        o,
        "static uint64_t tgt_{name}(rl_ctx *c, uint8_t *mem)\n{{\n    tg64_call kk, *k = &kk;\n    tg64_begin(k, c, mem);"
    )
    .ok();
    let mut after = Vec::new();
    for (i, p) in cmd.params.iter().enumerate() {
        let s = &cx.src[i];
        let t = api.ty(&p.ty);
        if p.ptr == 0 {
            match t {
                Ty::Int(..) => writeln!(o, "    {} a{i} = ({}){s};", c_type(t)?, c_type(t)?),
                Ty::Word(true) => writeln!(o, "    intptr_t a{i} = (intptr_t){s};"),
                Ty::Word(false) => writeln!(o, "    uintptr_t a{i} = (uintptr_t){s};"),
                Ty::Float(4) => writeln!(
                    o,
                    "    float a{i};\n    {{\n        uint32_t b = (uint32_t){s};\n        memcpy(&a{i}, &b, 4);\n    }}"
                ),
                Ty::Float(_) => writeln!(
                    o,
                    "    double a{i};\n    {{\n        uint64_t b = {s};\n        memcpy(&a{i}, &b, 8);\n    }}"
                ),
                Ty::Handle => writeln!(o, "    void *a{i} = (void *)(uintptr_t){s};"),
                _ => return Err(fail(&format!("parameter {} by value", p.name))),
            }
            .ok();
            continue;
        }
        writeln!(o, "    uint64_t g{i} = {s};").ok();
        let binding = cx.binding(p)?;
        if p.ptr == 1
            && let Some(b) = &binding
        {
            if p.pointee_const {
                writeln!(o, "    const void *a{i} = tg64_gl_offset(k, g{i}, {b});").ok();
            } else {
                writeln!(
                    o,
                    "    void *a{i} = (void *)(uintptr_t)tg64_gl_offset(k, g{i}, {b});"
                )
                .ok();
            }
        } else if p.ptr == 1 {
            let q = if p.pointee_const {
                "const void *"
            } else {
                "void *"
            };
            writeln!(o, "    {q}a{i} = tg64_ptr(k, g{i});").ok();
        } else if p.ptr == 2 && p.pointee_const && matches!(t, Ty::Int(1, _) | Ty::Void) {
            let n = cx
                .count(p)?
                .ok_or_else(|| fail(&format!("pointer array {} without a count", p.name)))?;
            let each = match &binding {
                Some(b) => format!("tg64_gl_offset(k, e, {b})"),
                None => "tg64_ptr(k, e)".to_string(),
            };
            writeln!(
                o,
                "    uint64_t n{i} = g{i} ? {n} : 0;\n    const void **a{i} = g{i} ? tg64_alloc(k, (n{i} ? n{i} : 1) * sizeof *a{i}) : NULL;\n    for (uint64_t j = 0; j < n{i}; j++) {{\n        uint64_t e = tg_ld(mem + g{i} + 8 * j, 8);\n        a{i}[j] = {each};\n    }}"
            )
            .ok();
        } else if p.ptr == 2
            && !p.pointee_const
            && t == Ty::Void
            && matches!(p.len.as_deref(), None | Some("1"))
        {
            writeln!(
                o,
                "    void *p{i} = NULL;\n    void **a{i} = g{i} ? &p{i} : NULL;"
            )
            .ok();
            after.push(format!(
                "    if (g{i})\n        tg_st(mem + g{i}, 8, tg64_gl_unptr(k, p{i}, \"{name}\"));"
            ));
        } else {
            return Err(fail(&format!(
                "parameter {} has no {} conversion",
                p.name,
                cc.name()
            )));
        }
    }
    let rt = api.ty(&cmd.ret.ty);
    let ret = if cmd.ret.ptr > 0 {
        if cmd.ret.ptr == 1 && cmd.ret.pointee_const && matches!(rt, Ty::Int(1, _)) {
            "const char *".to_string()
        } else {
            return Err(fail("pointer result"));
        }
    } else {
        match rt {
            Ty::Int(..) | Ty::Word(_) | Ty::Handle | Ty::Void => c_type(rt)?.to_string(),
            _ => return Err(fail("result type")),
        }
    };
    let ps: Vec<String> = cmd
        .params
        .iter()
        .map(|p| host_param_type(api, p))
        .collect::<Result<_, _>>()?;
    writeln!(
        o,
        "    typedef {ret} (*fn_t)({});\n    fn_t fn = (fn_t){pfx}_host({idx}, \"{name}\");",
        if ps.is_empty() {
            "void".into()
        } else {
            ps.join(", ")
        }
    )
    .ok();
    let args: Vec<String> = (0..cmd.params.len()).map(|i| format!("a{i}")).collect();
    let call = format!("fn({})", args.join(", "));
    if ret == "void" {
        writeln!(o, "    {call};").ok();
    } else {
        writeln!(o, "    {ret} r = {call};").ok();
    }
    for a in &after {
        writeln!(o, "{a}").ok();
    }
    if cmd.ret.ptr > 0 {
        writeln!(o, "    tg64_set_ret(c, tg64_str_out(k, r));").ok();
    } else {
        match rt {
            Ty::Handle => writeln!(o, "    tg64_set_ret(c, (uint64_t)(uintptr_t)r);"),
            Ty::Void => Ok(()),
            Ty::Word(_) => writeln!(o, "    tg64_set_ret(c, (uint64_t)(uintptr_t)r);"),
            Ty::Int(8, _) => writeln!(o, "    tg64_set_ret(c, (uint64_t)r);"),
            Ty::Int(n, true) => writeln!(
                o,
                "    tg64_set_ret(c, (uint64_t)(uint{}_t)r);",
                u32::from(n) * 8
            ),
            _ => writeln!(o, "    tg64_set_ret(c, (uint64_t)r);"),
        }
        .ok();
    }
    writeln!(o, "    return tg64_end(k);\n}}\n").ok();
    Ok(())
}

/// Emits the forwarding of one OpenGL-family library for a 64-bit guest.
pub fn emit(api: &Api, cfg: &Config, tag: &str) -> Result<String, Error> {
    let cc = Cc::by_abi(&cfg.abi)
        .ok_or_else(|| Error(format!("{} is not a 64-bit guest ABI", cfg.abi)))?;
    let pfx = format!("tg64_{}", cfg.api);
    let soname = &cfg.soname;
    if soname.is_empty() {
        return Err(Error(
            "target.soname is required for an OpenGL-family API".into(),
        ));
    }
    for h in &cfg.hand_commands {
        if !api.commands.iter().any(|c| &c.name == h) {
            return Err(Error(format!("hand command {h} is not a selected command")));
        }
    }
    let keys: Vec<String> = api
        .commands
        .iter()
        .flat_map(|c| {
            c.params
                .iter()
                .map(move |p| format!("{}.{}", c.name, p.name))
        })
        .collect();
    for k in cfg
        .offsets
        .values()
        .flatten()
        .chain(&cfg.word_pointers)
        .chain(cfg.lens.keys())
    {
        if !keys.contains(k) {
            return Err(Error(format!(
                "{k} is not a parameter of a selected command"
            )));
        }
    }
    let n = api.commands.len();
    let lookup = if cfg.proc_address.is_empty() {
        "NULL".to_string()
    } else {
        format!("\"{}\"", cfg.proc_address)
    };
    let mut o = String::new();
    writeln!(
        o,
        "/* Generated by relift-vkgen from the Khronos registry ({tag}) for an {} guest. Do not edit. */\n#include \"../../../lp64/tg64.h\"\n\n#include <pthread.h>\n",
        cc.name()
    )
    .ok();
    if !cfg.offsets.is_empty() {
        writeln!(o, "/** @brief A GL pointer argument: a buffer offset while a buffer is bound to binding, else a guest pointer (gl_hand.c). */\nconst void *tg64_gl_offset(tg64_call *k, uint64_t g, uint32_t binding);").ok();
    }
    if api
        .commands
        .iter()
        .any(|c| c.params.iter().any(|p| p.ptr == 2 && !p.pointee_const))
    {
        writeln!(o, "/** @brief A pointer GL gives back: a guest address, or a buffer offset as it is (gl_hand.c). */\nuint64_t tg64_gl_unptr(tg64_call *k, const void *h, const char *fn);").ok();
    }
    writeln!(
        o,
        "\nstatic void *{pfx}_fns[{n}];\nstatic const char *const {pfx}_names[{n}] = {{"
    )
    .ok();
    for c in &api.commands {
        writeln!(o, "    \"{}\",", c.name).ok();
    }
    writeln!(
        o,
        "}};\nstatic pthread_once_t {pfx}_once = PTHREAD_ONCE_INIT;\n\nstatic void {pfx}_bind(void)\n{{\n    for (uint32_t i = 0; i < {n}; i++)\n        {pfx}_fns[i] = tg64_dlsym(\"{soname}\", {pfx}_names[i], {lookup});\n}}\n\n/** @brief The host function of command i; a missing one stops the program. */\nstatic void *{pfx}_host(uint32_t i, const char *name)\n{{\n    pthread_once(&{pfx}_once, {pfx}_bind);\n    if (!{pfx}_fns[i])\n        tg64_fail(name, \"missing in the host library {soname}\");\n    return {pfx}_fns[i];\n}}\n"
    )
    .ok();
    let hand = |c: &Cmd| c.hand || cfg.hand_commands.contains(&c.name);
    for c in api.commands.iter().filter(|c| hand(c)) {
        writeln!(o, "uint64_t tgh_{}(rl_ctx *c, uint8_t *mem);", c.name).ok();
    }
    writeln!(o).ok();
    for (i, c) in api.commands.iter().enumerate() {
        if !hand(c) {
            emit_thunk(api, cfg, c, i, &pfx, cc, &mut o)?;
        }
    }
    writeln!(o, "static const tg64_fn {pfx}_table[{n}] = {{").ok();
    for c in &api.commands {
        let f = if hand(c) { "tgh" } else { "tgt" };
        writeln!(o, "    {{\"{}\", {f}_{}}},", c.name, c.name).ok();
    }
    writeln!(
        o,
        "}};\n\nstatic void {pfx}_load(void)\n{{\n    pthread_once(&{pfx}_once, {pfx}_bind);\n}}\n\nconst tg64_lib tg_lib_{} = {{\"{soname}\", {n}, {pfx}_table, 0, NULL, 0, NULL, {pfx}_load}};",
        cfg.api
    )
    .ok();
    Ok(o)
}
