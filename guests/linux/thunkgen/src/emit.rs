//! Emits a library's thunk source: one rl_fn per function that reads the
//! i386 cdecl arguments, converts them to the host's x86-64 types, calls
//! the host library and converts the results back, plus converters for the
//! records whose layouts differ and the table the loader binds.
//!
//! Values convert by class. Data whose layout is the same on both sides is
//! used in place (`mem + addr`); integers widen or narrow; pointers to such
//! data stay in the guest window; pointers to incomplete records are opaque
//! handles; records listed as shadows get a persistent host copy; anything
//! else a pointer parameter points to is copied into the call's arena and
//! back.

use std::collections::BTreeMap;
use std::fmt::Write;

use crate::Error;
use crate::abi::{I386, Layouts, X86_64};
use crate::config::Config;
use crate::model::{Api, FnTy, Prim, Ty};

/// The output of one library.
pub struct Output {
    /// `tg_<lib>.c`: converters, thunks and the table.
    pub thunks: String,
    /// The functions wrapped, in table order.
    pub wrapped: Vec<String>,
    /// The functions the guest library's own lifted code provides.
    pub lifted: Vec<String>,
    /// Functions left out and why (skipped by the annotations or not
    /// convertible), for the report.
    pub left_out: Vec<(String, String)>,
}

/// How a pointer is translated.
#[derive(Clone, Debug, PartialEq, Eq)]
enum PtrClass {
    /// To data used in place in the guest window; `string` for `char`.
    Window { string: bool },
    /// To a `wchar_t` string (4-byte characters on both sides).
    WideString,
    /// To an incomplete record: an opaque handle.
    Handle,
    /// To a function: a callback, by signature index, or why its
    /// signature cannot be converted.
    Func(Result<usize, String>),
    /// To data whose layout differs: converted only as a parameter.
    Deep,
    /// To a record the host makes and the guest uses through a mirror, by
    /// guest record index.
    Mirror(usize),
}

/// How a value is converted between the guest and host layouts.
#[derive(Clone, Debug, PartialEq, Eq)]
enum Class {
    /// The same bytes on both sides.
    Same(u64),
    /// An integer of guest size g and host size h.
    Int { g: u64, h: u64, signed: bool },
    /// x87 extended precision, 12 bytes on i386 and 16 on x86-64.
    LongDouble,
    /// A pointer.
    Ptr(PtrClass),
    /// An array of n elements.
    Array {
        elem: Box<Class>,
        n: u64,
        gs: u64,
        hs: u64,
    },
    /// A record whose layout differs, by guest record index.
    Record(usize),
    /// Not convertible.
    No(String),
}

/// True for `wchar_t` (through `const`).
fn is_wchar(t: &Ty) -> bool {
    match t {
        Ty::Const(i) => is_wchar(i),
        Ty::Named(n) => n == "wchar_t",
        _ => false,
    }
}

/// Trampolines per callback signature: how many distinct guest functions
/// of one signature the host can hold at once.
const CB_POOL: usize = 16;

struct Gen<'a> {
    g: &'a Api,
    h: &'a Api,
    gl: Layouts<'a>,
    hl: Layouts<'a>,
    cfg: &'a Config,
    /// Guest record index to host record index, for records needing conversion.
    records: BTreeMap<usize, usize>,
    /// Records whose converters are emitted, in order.
    order: Vec<usize>,
    /// Record classes already computed, by guest record index.
    memo: BTreeMap<usize, Class>,
    /// C types of records passed by value, by name.
    value_types: BTreeMap<String, String>,
    /// Their names in definition order.
    value_order: Vec<String>,
    /// Callback signatures (guest, host), by index.
    sigs: Vec<(FnTy, FnTy)>,
    /// The trampoline pools of the signatures.
    cb_code: String,
    /// Prototypes of the signatures' bind and unbind functions.
    cb_protos: String,
    /// Records whose class is being computed (a pointer cycle reaches them again).
    visiting: std::collections::BTreeSet<usize>,
    lib: String,
}

fn c_string(s: &str) -> String {
    let mut out = String::from('"');
    for byte in s.bytes() {
        match byte {
            b'"' | b'\\' => {
                out.push('\\');
                out.push(char::from(byte));
            }
            b' '..=b'~' if byte != b'?' => out.push(char::from(byte)),
            _ => {
                let _ = write!(out, "\\{byte:03o}");
            }
        }
    }
    out.push('"');
    out
}

fn ident(s: &str) -> String {
    s.chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect()
}

impl<'a> Gen<'a> {
    fn rname(&self, gi: usize) -> String {
        let r = &self.g.records[gi];
        let n = if r.tag.is_empty() { &r.typedef } else { &r.tag };
        if n.is_empty() {
            format!("anon{gi}")
        } else {
            ident(n)
        }
    }

    fn host_record(&self, gi: usize) -> Result<usize, Error> {
        let r = &self.g.records[gi];
        let name = if r.tag.is_empty() { &r.typedef } else { &r.tag };
        if name.is_empty() {
            return Err(Error(format!("anonymous record {gi} has no host match")));
        }
        self.h
            .record(name)
            .ok_or_else(|| Error(format!("record {name} is missing on the host")))
    }

    /// The class of a guest type and its host counterpart.
    fn class(&mut self, gt: &Ty, ht: &Ty) -> Class {
        let (gt, ht) = (gt.strip(self.g).clone(), ht.strip(self.h).clone());
        match (&gt, &ht) {
            (Ty::Prim(gp), Ty::Prim(hp)) => {
                if gp.is_float() || hp.is_float() {
                    if gp != hp {
                        return Class::No(format!("{} against {}", gp.c_name(), hp.c_name()));
                    }
                    if *gp == Prim::LongDouble {
                        return Class::LongDouble;
                    }
                    return Class::Same(self.gl.prim(*gp).map_or(0, |l| l.size));
                }
                let (Ok(g), Ok(h)) = (self.gl.prim(*gp), self.hl.prim(*hp)) else {
                    return Class::No(format!("{} has no size", gp.c_name()));
                };
                if g.size == h.size {
                    Class::Same(g.size)
                } else {
                    Class::Int {
                        g: g.size,
                        h: h.size,
                        signed: gp.is_signed(),
                    }
                }
            }
            (Ty::Enum(gi), Ty::Enum(hi)) => {
                let (gp, hp) = (self.g.enums[*gi].repr, self.h.enums[*hi].repr);
                self.class(&Ty::Prim(gp), &Ty::Prim(hp))
            }
            (Ty::Ptr(gp), Ty::Ptr(hp)) => Class::Ptr(self.ptr_class(gp, hp)),
            (Ty::Array(ge, Some(n)), Ty::Array(he, Some(m))) if n == m => {
                let elem = self.class(ge, he);
                let (Ok(gs), Ok(hs)) = (self.gl.of(ge), self.hl.of(he)) else {
                    return Class::No("array of unsized elements".into());
                };
                match elem {
                    Class::Same(s) => Class::Same(s * n),
                    Class::No(e) => Class::No(e),
                    e => Class::Array {
                        elem: Box::new(e),
                        n: *n,
                        gs: gs.size,
                        hs: hs.size,
                    },
                }
            }
            (Ty::Record(gi), Ty::Record(hi)) => self.record_class(*gi, *hi),
            _ => Class::No(format!("{gt:?} against {ht:?}")),
        }
    }

    fn record_class(&mut self, gi: usize, hi: usize) -> Class {
        if let Some(c) = self.memo.get(&gi) {
            return c.clone();
        }
        if !self.visiting.insert(gi) {
            return Class::Record(gi);
        }
        let c = self.record_class_new(gi, hi);
        self.visiting.remove(&gi);
        if let Class::Record(_) = c
            && let std::collections::btree_map::Entry::Vacant(e) = self.records.entry(gi)
        {
            e.insert(hi);
            self.order.push(gi);
        }
        self.memo.insert(gi, c.clone());
        c
    }

    fn record_class_new(&mut self, gi: usize, hi: usize) -> Class {
        if !self.g.records[gi].complete || !self.h.records[hi].complete {
            return Class::No("an incomplete record by value".into());
        }
        let (Ok(gl), Ok(hl)) = (self.gl.record(gi), self.hl.record(hi)) else {
            return Class::No("a record without a layout".into());
        };
        let (gf, hf) = (
            self.g.records[gi].fields.clone(),
            self.h.records[hi].fields.clone(),
        );
        if gf.len() != hf.len() {
            return Class::No(format!("{} differs between targets", self.rname(gi)));
        }
        if let Some(t) = self.tagged(gi) {
            let cases: Vec<String> = t.cases.values().cloned().collect();
            let mut any = false;
            let mut unselected = Vec::new();
            for (a, b) in gf.iter().zip(&hf) {
                match self.class(&a.ty, &b.ty) {
                    Class::Same(_) => {}
                    Class::No(e) => {
                        return Class::No(format!("{}.{}: {e}", self.rname(gi), a.name));
                    }
                    _ if cases.contains(&a.name) => any = true,
                    _ => unselected.push(a.name.clone()),
                }
            }
            if !unselected.is_empty() {
                return Class::No(format!(
                    "{} members {} differ between targets and no tag case selects them",
                    self.rname(gi),
                    unselected.join(", ")
                ));
            }
            if !any && gl.layout == hl.layout {
                return Class::Same(gl.layout.size);
            }
            return Class::Record(gi);
        }
        let mut same = gl.layout == hl.layout;
        for (i, (a, b)) in gf.iter().zip(&hf).enumerate() {
            if gl.fields[i] != hl.fields[i] || a.bits != b.bits {
                same = false;
            }
            match self.class(&a.ty, &b.ty) {
                Class::Same(_) => {}
                Class::No(e) if a.bits.is_none() => {
                    return Class::No(format!("{}.{}: {e}", self.rname(gi), a.name));
                }
                Class::No(_) => {}
                _ => same = false,
            }
        }
        if same {
            return Class::Same(gl.layout.size);
        }
        Class::Record(gi)
    }

    /// Registers a callback signature and writes its trampoline pool, or says
    /// why the signature cannot be converted.
    fn callback_sig(&mut self, g: &FnTy, h: &FnTy) -> Result<usize, String> {
        if let Some(i) = self.sigs.iter().position(|(a, b)| a == g && b == h) {
            return Ok(i);
        }
        if g.variadic || g.params.len() != h.params.len() {
            return Err("a variadic or mismatched signature".into());
        }
        let sig = self.sigs.len();
        let mut params = Vec::new();
        let mut body = String::new();
        let mut after = String::new();
        let mut names = Vec::new();
        for (i, (gt, ht)) in g.params.iter().zip(&h.params).enumerate() {
            let hc = self.host_c(ht).map_err(|e| e.0)?;
            params.push(format!("{hc} p{i}"));
            names.push(format!("p{i}"));
            let (gs, hs) = (gt.strip(self.g).clone(), ht.strip(self.h).clone());
            match (&gs, &hs) {
                (Ty::Ptr(gp), Ty::Ptr(hp)) => {
                    let v = match self.ptr_class(gp, hp) {
                        PtrClass::Window { .. } => format!("tg_unptr(k, p{i}, \"callback\")"),
                        PtrClass::Handle => format!("tg_handle(p{i})"),
                        PtrClass::Mirror(gi) => {
                            let rn = self.rname(gi);
                            writeln!(after, "    if (p{i})\n        tgm_{rn}_in(k, g{i});").ok();
                            writeln!(body, "    uint32_t g{i} = tgm_{rn}_out(k, p{i});").ok();
                            format!("g{i}")
                        }
                        PtrClass::Deep => {
                            let c = self.class(gp, hp);
                            if let Class::No(e) = &c {
                                return Err(format!("parameter {i}: {e}"));
                            }
                            let gsz = self.gl.of(gp).map_err(|e| e.0)?.size;
                            let mut out = String::new();
                            self.emit_out(
                                &c,
                                &format!("g{i}"),
                                &format!("((uint8_t *)p{i})"),
                                "callback",
                                &mut out,
                                "        ",
                            );
                            writeln!(
                                body,
                                "    uint8_t *t{i} = p{i} ? tg_heap_malloc({gsz}) : NULL;\n    uint32_t g{i} = t{i} ? (uint32_t)(t{i} - k->mem) : 0;\n    if (t{i}) {{\n{out}    }}"
                            )
                            .ok();
                            if !gp.is_const(self.g) {
                                let mut inn = String::new();
                                self.emit_in(
                                    &c,
                                    (&format!("g{i}"), &format!("((uint8_t *)p{i})"), "NULL"),
                                    "callback",
                                    &mut inn,
                                    "        ",
                                );
                                writeln!(after, "    if (t{i}) {{\n{inn}    }}").ok();
                            }
                            writeln!(after, "    tg_heap_free(t{i});").ok();
                            format!("g{i}")
                        }
                        _ => {
                            return Err(format!(
                                "parameter {i} points to data that needs conversion"
                            ));
                        }
                    };
                    writeln!(body, "    s[n++] = {v};").ok();
                }
                (Ty::Prim(Prim::Float), _) => {
                    writeln!(body, "    memcpy(&s[n++], &p{i}, 4);").ok();
                }
                (Ty::Prim(Prim::Double), _) => {
                    writeln!(body, "    memcpy(&s[n], &p{i}, 8);\n    n += 2;").ok();
                }
                (Ty::Prim(p), _) if p.is_float() => return Err("a long double parameter".into()),
                (Ty::Prim(_) | Ty::Enum(_), _) => {
                    let size = self.gl.of(gt).map_err(|e| e.0)?.size;
                    if size == 8 {
                        writeln!(body, "    s[n++] = (uint32_t)(uint64_t)p{i};\n    s[n++] = (uint32_t)((uint64_t)p{i} >> 32);").ok();
                    } else {
                        writeln!(body, "    s[n++] = (uint32_t)p{i};").ok();
                    }
                }
                _ => return Err(format!("parameter {i} cannot be converted")),
            }
        }
        let (gr, hr) = (g.ret.strip(self.g).clone(), h.ret.strip(self.h).clone());
        let ret_c = match &hr {
            Ty::Prim(Prim::Void) => "void".to_string(),
            _ => self.host_c(&h.ret).map_err(|e| e.0)?,
        };
        let fin = match (&gr, &hr) {
            (Ty::Prim(Prim::Void), _) => String::new(),
            (Ty::Ptr(gp), Ty::Ptr(hp)) => match self.ptr_class(gp, hp) {
                PtrClass::Window { .. } => "    return tg_ptr(k, r);\n".to_string(),
                PtrClass::Handle => "    return tg_unhandle(r, \"callback\");\n".to_string(),
                _ => return Err("a result that needs conversion".into()),
            },
            (Ty::Prim(p), _) if p.is_float() => return Err("a floating result".into()),
            (Ty::Prim(_) | Ty::Enum(_), _) => {
                let gp = match &gr {
                    Ty::Enum(e) => self.g.enums[*e].repr,
                    Ty::Prim(p) => *p,
                    _ => Prim::Int,
                };
                let size = self.gl.prim(gp).map_err(|e| e.0)?.size;
                if size == 8 {
                    format!("    return ({ret_c})((uint64_t)hi << 32 | r);\n")
                } else if gp.is_signed() {
                    format!("    return ({ret_c})(int64_t)tg_sext(r, {size});\n")
                } else {
                    format!("    return ({ret_c})r;\n")
                }
            }
            _ => return Err("a result that cannot be converted".into()),
        };
        let pl = if params.is_empty() {
            "void".to_string()
        } else {
            params.join(", ")
        };
        let o = &mut self.cb_code;
        writeln!(o, "/** @brief The guest functions behind the trampolines of callback signature {sig}. */\nstatic uint32_t tgcb{sig}_fn[TG_CB_POOL];\n").ok();
        writeln!(
            o,
            "static {ret_c} tgcb{sig}_run(unsigned i{}{})\n{{\n    tg_call *k = tg_current(\"callback\");\n    uint32_t s[{}], n = 0, hi = 0;\n    (void)hi;\n{body}    uint32_t r = tg_i386_call_guest(k->c, k->mem, tgcb{sig}_fn[i], s, n, &hi);\n    (void)r;\n{after}{fin}}}\n",
            if params.is_empty() { "" } else { ", " },
            params.join(", "),
            (2 * g.params.len()).max(1)
        )
        .ok();
        let mut tr = Vec::new();
        for i in 0..CB_POOL {
            writeln!(
                o,
                "static {ret_c} tgcb{sig}_{i}({pl})\n{{\n    {}tgcb{sig}_run({i}{}{});\n}}",
                if ret_c == "void" { "" } else { "return " },
                if names.is_empty() { "" } else { ", " },
                names.join(", ")
            )
            .ok();
            tr.push(format!("(void *)tgcb{sig}_{i}"));
        }
        writeln!(
            o,
            "\nstatic void *const tgcb{sig}_tramp[TG_CB_POOL] = {{{}}};\n",
            tr.join(", ")
        )
        .ok();
        writeln!(
            self.cb_protos,
            "static void *tgcb{sig}_bind(uint32_t g);\nstatic uint32_t tgcb{sig}_unbind(const void *h);"
        )
        .ok();
        self.sigs.push((g.clone(), h.clone()));
        Ok(sig)
    }

    fn ptr_class(&mut self, gp: &Ty, hp: &Ty) -> PtrClass {
        let (gs, hs) = (gp.strip(self.g).clone(), hp.strip(self.h).clone());
        if let Ty::Record(gi) = gs
            && self.mirror_kind(gi).is_some()
        {
            return match self.force_record(gi) {
                Ok(()) => PtrClass::Mirror(gi),
                Err(_) => PtrClass::Deep,
            };
        }
        match (&gs, &hs) {
            _ if is_wchar(gp) => PtrClass::WideString,
            (Ty::Prim(Prim::Void), _) => PtrClass::Window { string: false },
            (Ty::Prim(Prim::Char | Prim::SChar | Prim::UChar), _) => {
                PtrClass::Window { string: true }
            }
            (Ty::Func(gf), Ty::Func(hf)) => PtrClass::Func(self.callback_sig(gf, hf)),
            (Ty::Record(gi), Ty::Record(_))
                if !self.g.records[*gi].complete || self.opaque(*gi) =>
            {
                PtrClass::Handle
            }
            _ => match self.class(gp, hp) {
                Class::Same(_) => PtrClass::Window { string: false },
                _ => PtrClass::Deep,
            },
        }
    }

    fn opaque(&self, gi: usize) -> bool {
        let r = &self.g.records[gi];
        self.cfg
            .types
            .opaque
            .iter()
            .any(|s| *s == r.tag || *s == r.typedef)
    }

    fn mirror_kind(&self, gi: usize) -> Option<usize> {
        let r = &self.g.records[gi];
        self.cfg
            .types
            .mirror
            .iter()
            .position(|s| *s == r.tag || *s == r.typedef)
    }

    /// The tag of a tagged union record.
    fn tagged(&self, gi: usize) -> Option<&'a crate::config::Tagged> {
        let r = &self.g.records[gi];
        if !r.union {
            return None;
        }
        self.cfg
            .types
            .tagged
            .iter()
            .find(|(n, _)| **n == r.tag || **n == r.typedef)
            .map(|(_, t)| t)
    }

    /// Makes sure record gi has converters, whatever its class.
    fn force_record(&mut self, gi: usize) -> Result<(), Error> {
        let hi = self.host_record(gi)?;
        if let Class::No(e) = self.record_class(gi, hi) {
            return Err(Error(e));
        }
        if let std::collections::btree_map::Entry::Vacant(e) = self.records.entry(gi) {
            e.insert(hi);
            self.order.push(gi);
        }
        Ok(())
    }

    fn shadow_kind(&self, gi: usize) -> Option<usize> {
        let r = &self.g.records[gi];
        self.cfg
            .types
            .shadow
            .iter()
            .position(|s| *s == r.tag || *s == r.typedef)
    }

    /// Statements converting the guest value at guest address `g` into
    /// host memory at `h`; `last` is the guest image of a shadow (C
    /// expression of type `const uint8_t *`, possibly NULL), `fun` the
    /// function name for messages.
    fn emit_in(&self, c: &Class, at: (&str, &str, &str), fun: &str, o: &mut String, ind: &str) {
        let (g, h, last) = at;
        match c {
            Class::Same(n) => {
                writeln!(o, "{ind}tg_get(k, {h}, {g}, {n});").ok();
            }
            Class::Int {
                g: gs,
                h: hs,
                signed,
            } => {
                let v = if *signed {
                    format!("tg_sext(tg_ld(k->mem + {g}, {gs}), {gs})")
                } else {
                    format!("tg_ld(k->mem + {g}, {gs})")
                };
                writeln!(o, "{ind}tg_st({h}, {hs}, {v});").ok();
            }
            Class::LongDouble => {
                writeln!(o, "{ind}tg_get(k, {h}, {g}, 10);").ok();
            }
            Class::Ptr(p) => {
                let gv = format!("(uint32_t)tg_ld(k->mem + {g}, 4)");
                let hv = match p {
                    PtrClass::Window { .. } | PtrClass::WideString => format!("tg_ptr(k, {gv})"),
                    PtrClass::Handle => format!("tg_unhandle_field({gv})"),
                    PtrClass::Mirror(gi) => format!("tgm_{}_host({gv})", self.rname(*gi)),
                    PtrClass::Func(Ok(sig)) => format!("tgcb{sig}_bind({gv})"),
                    PtrClass::Func(Err(e)) => {
                        writeln!(
                            o,
                            "{ind}if ({gv})\n{ind}    tg_fail({}, {});",
                            c_string(fun),
                            c_string(&format!("a callback: {e}"))
                        )
                        .ok();
                        "NULL".to_string()
                    }
                    PtrClass::Deep => {
                        let what = "a pointer in a record to data that needs conversion";
                        writeln!(
                            o,
                            "{ind}if ({gv})\n{ind}    tg_fail({}, {});",
                            c_string(fun),
                            c_string(what)
                        )
                        .ok();
                        "NULL".to_string()
                    }
                };
                writeln!(
                    o,
                    "{ind}{{\n{ind}    void *p = {hv};\n{ind}    memcpy({h}, &p, 8);\n{ind}}}"
                )
                .ok();
            }
            Class::Array { elem, n, gs, hs } => {
                writeln!(o, "{ind}for (uint32_t i = 0; i < {n}; i++) {{").ok();
                let last_i = if last == "NULL" {
                    "NULL".to_string()
                } else {
                    format!("({last} ? {last} + {gs} * i : NULL)")
                };
                self.emit_in(
                    elem,
                    (
                        &format!("{g} + {gs} * i"),
                        &format!("{h} + {hs} * i"),
                        &last_i,
                    ),
                    fun,
                    o,
                    &format!("{ind}    "),
                );
                writeln!(o, "{ind}}}").ok();
            }
            Class::Record(gi) => {
                writeln!(o, "{ind}tgi_{}(k, {h}, {g}, {last});", self.rname(*gi)).ok();
            }
            Class::No(e) => {
                writeln!(o, "{ind}tg_fail({}, {});", c_string(fun), c_string(e)).ok();
            }
        }
    }

    /// Statements converting host memory at `h` back to the guest value at `g`.
    fn emit_out(&self, c: &Class, g: &str, h: &str, fun: &str, o: &mut String, ind: &str) {
        match c {
            Class::Same(n) => {
                writeln!(o, "{ind}tg_put(k, {g}, {h}, {n});").ok();
            }
            Class::Int { g: gs, h: hs, .. } => {
                writeln!(o, "{ind}tg_st(k->mem + {g}, {gs}, tg_ld({h}, {hs}));").ok();
            }
            Class::LongDouble => {
                writeln!(
                    o,
                    "{ind}tg_put(k, {g}, {h}, 10);\n{ind}memset(k->mem + {g} + 10, 0, 2);"
                )
                .ok();
            }
            Class::Ptr(p) => {
                writeln!(
                    o,
                    "{ind}{{\n{ind}    void *p;\n{ind}    memcpy(&p, {h}, 8);"
                )
                .ok();
                let gv = match p {
                    PtrClass::Window { string: true } => "tg_str_out(k, p)".to_string(),
                    PtrClass::WideString => "tg_wstr_out(k, p)".to_string(),
                    PtrClass::Window { string: false } => {
                        format!("tg_unptr(k, p, {})", c_string(fun))
                    }
                    PtrClass::Handle | PtrClass::Func(Err(_)) => "tg_handle(p)".to_string(),
                    PtrClass::Func(Ok(sig)) => format!("tgcb{sig}_unbind(p)"),
                    PtrClass::Mirror(gi) => format!("tgm_{}_out(k, p)", self.rname(*gi)),
                    PtrClass::Deep => {
                        writeln!(
                            o,
                            "{ind}    if (p)\n{ind}        tg_fail({}, \"a host pointer in a record that needs conversion\");", c_string(fun)
                        )
                        .ok();
                        "0".to_string()
                    }
                };
                writeln!(o, "{ind}    tg_st(k->mem + {g}, 4, {gv});\n{ind}}}").ok();
            }
            Class::Array { elem, n, gs, hs } => {
                writeln!(o, "{ind}for (uint32_t i = 0; i < {n}; i++) {{").ok();
                self.emit_out(
                    elem,
                    &format!("{g} + {gs} * i"),
                    &format!("{h} + {hs} * i"),
                    fun,
                    o,
                    &format!("{ind}    "),
                );
                writeln!(o, "{ind}}}").ok();
            }
            Class::Record(gi) => {
                writeln!(o, "{ind}tgo_{}(k, {g}, {h});", self.rname(*gi)).ok();
            }
            Class::No(e) => {
                writeln!(o, "{ind}tg_fail({}, {});", c_string(fun), c_string(e)).ok();
            }
        }
    }

    /// The converter pair of one record.
    fn emit_record(&mut self, gi: usize, o: &mut String) -> Result<(), Error> {
        let hi = self.records[&gi];
        let gl = self.gl.record(gi)?;
        let hl = self.hl.record(hi)?;
        let gf = self.g.records[gi].fields.clone();
        let hf = self.h.records[hi].fields.clone();
        let name = self.rname(gi);
        let fun = self.g.records[gi].spelling();
        let mut classes = Vec::new();
        for (a, b) in gf.iter().zip(&hf) {
            classes.push(self.class(&a.ty, &b.ty));
        }
        if let Some(t) = self.tagged(gi) {
            let ti = gf
                .iter()
                .position(|f| f.name == t.field)
                .ok_or_else(|| Error(format!("{fun} has no tag member {}", t.field)))?;
            let (gt, ht) = (gl.fields[ti], hl.fields[ti]);
            let tsz = gt.bits / 8;
            let min = gl.layout.size.min(hl.layout.size);
            let ranges = t.ranges()?;
            for dir in [true, false] {
                if dir {
                    writeln!(
                        o,
                        "/** @brief Converters of the tagged union {fun}: guest {} bytes, host {} bytes. */\nstatic inline void tgi_{name}(tg_call *k, uint8_t *h, uint32_t g, const uint8_t *last)\n{{\n    (void)last;\n    memcpy(h, k->mem + g, {min});\n    uint64_t t = tg_ld(k->mem + g + {}, {tsz});",
                        gl.layout.size,
                        hl.layout.size,
                        gt.byte()
                    )
                    .ok();
                } else {
                    writeln!(
                        o,
                        "static inline void tgo_{name}(tg_call *k, uint32_t g, const uint8_t *h)\n{{\n    memcpy(k->mem + g, h, {min});\n    uint64_t t = tg_ld(h + {}, {tsz});",
                        ht.byte()
                    )
                    .ok();
                }
                for (lo, hi_v, m) in &ranges {
                    let mi = gf
                        .iter()
                        .position(|f| f.name == *m)
                        .ok_or_else(|| Error(format!("{fun} has no member {m}")))?;
                    let (gm, hm) = (gl.fields[mi].byte(), hl.fields[mi].byte());
                    writeln!(o, "    if (t >= {lo}u && t <= {hi_v}u) {{").ok();
                    if dir {
                        self.emit_in(
                            &classes[mi],
                            (&format!("g + {gm}"), &format!("h + {hm}"), "NULL"),
                            &fun,
                            o,
                            "        ",
                        );
                    } else {
                        self.emit_out(
                            &classes[mi],
                            &format!("g + {gm}"),
                            &format!("h + {hm}"),
                            &fun,
                            o,
                            "        ",
                        );
                    }
                    writeln!(o, "    }}").ok();
                }
                writeln!(o, "}}\n").ok();
            }
            return Ok(());
        }
        writeln!(
            o,
            "/** @brief Converters of {fun}: guest {} bytes, host {} bytes. */",
            gl.layout.size, hl.layout.size
        )
        .ok();
        writeln!(
            o,
            "static inline void tgi_{name}(tg_call *k, uint8_t *h, uint32_t g, const uint8_t *last)\n{{"
        )
        .ok();
        writeln!(o, "    (void)last;").ok();
        for (i, f) in gf.iter().enumerate() {
            let (gp, hp) = (gl.fields[i], hl.fields[i]);
            if let Some(w) = f.bits {
                if w == 0 {
                    continue;
                }
                writeln!(
                    o,
                    "    tg_bits_put(h, {}, {w}, tg_bits_get(k->mem + g, {}, {w}));",
                    hp.bit, gp.bit
                )
                .ok();
                continue;
            }
            let gsz = gp.bits / 8;
            let (goff, hoff) = (gp.byte(), hp.byte());
            if gsz == 0 {
                continue;
            }
            let mut body = String::new();
            let last_f = format!("(last ? last + {goff} : NULL)");
            self.emit_in(
                &classes[i],
                (&format!("g + {goff}"), &format!("h + {hoff}"), &last_f),
                &fun,
                &mut body,
                "        ",
            );
            writeln!(
                o,
                "    if (!last || memcmp(k->mem + g + {goff}, last + {goff}, {gsz})) {{\n{body}    }}",
            )
            .ok();
        }
        writeln!(o, "}}\n").ok();
        writeln!(
            o,
            "static inline void tgo_{name}(tg_call *k, uint32_t g, const uint8_t *h)\n{{"
        )
        .ok();
        for (i, f) in gf.iter().enumerate() {
            let (gp, hp) = (gl.fields[i], hl.fields[i]);
            if let Some(w) = f.bits {
                if w == 0 {
                    continue;
                }
                writeln!(
                    o,
                    "    tg_bits_put(k->mem + g, {}, {w}, tg_bits_get(h, {}, {w}));",
                    gp.bit, hp.bit
                )
                .ok();
                continue;
            }
            if gp.bits == 0 {
                continue;
            }
            self.emit_out(
                &classes[i],
                &format!("g + {}", gp.byte()),
                &format!("h + {}", hp.byte()),
                &fun,
                o,
                "    ",
            );
        }
        writeln!(o, "}}\n").ok();
        Ok(())
    }

    /// A C type spelling for a host type inside a by-value record type,
    /// with the declarator suffix (array bounds) separate.
    fn value_field(&mut self, t: &Ty) -> Result<(String, String), Error> {
        Ok(match t.strip(self.h) {
            Ty::Array(e, n) => {
                let (b, suf) = self.value_field(e)?;
                (b, format!("[{}]{suf}", n.unwrap_or(0)))
            }
            Ty::Record(i) => (self.value_type(*i)?, String::new()),
            other => (self.host_c(&other.clone())?, String::new()),
        })
    }

    /// The name of a C type with the host record's members, so the host
    /// compiler passes it by value the way the library expects.
    fn value_type(&mut self, hi: usize) -> Result<String, Error> {
        let name = format!("tgv{hi}");
        if self.value_types.contains_key(&name) {
            return Ok(name);
        }
        self.value_types.insert(name.clone(), String::new());
        let r = self.h.records[hi].clone();
        let mut body = format!("typedef {} {{\n", if r.union { "union" } else { "struct" });
        for (i, f) in r.fields.iter().enumerate() {
            if f.bits.is_some() {
                return Err(Error("a bitfield in a record passed by value".into()));
            }
            let (b, suf) = self.value_field(&f.ty)?;
            body.push_str(&format!("    {b} f{i}{suf};\n"));
        }
        body.push_str(&format!("}} {name};\n"));
        self.value_order.push(name.clone());
        self.value_types.insert(name.clone(), body);
        Ok(name)
    }

    /// The host C type of a parameter or result in the call prototype.
    fn host_c(&self, t: &Ty) -> Result<String, Error> {
        Ok(match t.strip(self.h) {
            Ty::Prim(p) => p.c_name().to_string(),
            Ty::Enum(i) => self.h.enums[*i].repr.c_name().to_string(),
            Ty::Ptr(_) | Ty::Array(..) | Ty::Func(_) => "void *".to_string(),
            other => return Err(Error(format!("{other:?} cannot cross by value"))),
        })
    }

    /// One thunk, or why it cannot be generated.
    fn emit_thunk(&mut self, idx: usize, name: &str, o: &mut String) -> Result<(), Error> {
        let gf = self
            .g
            .func(name)
            .cloned()
            .ok_or_else(|| Error("no guest declaration".into()))?;
        let hf = self
            .h
            .func(name)
            .cloned()
            .ok_or_else(|| Error("no host declaration".into()))?;
        let fc = self.cfg.funcs.get(name).cloned().unwrap_or_default();
        let target = format!("tg_{}_host({idx}, \"{name}\")", self.lib);
        self.emit_call(name, &format!("tgt_{name}"), (&gf, &hf), &fc, &target, o)
    }

    /// A thunk named `cname` for a call through the host function pointer
    /// `target` (a C expression) of the guest and host declarations `f`;
    /// `name` labels messages.
    fn emit_call(
        &mut self,
        name: &str,
        cname: &str,
        f: (&crate::model::Func, &crate::model::Func),
        fc: &crate::config::FnCfg,
        target: &str,
        o: &mut String,
    ) -> Result<(), Error> {
        let (gf, hf) = (f.0.clone(), f.1.clone());
        let fc = fc.clone();
        if gf.ty.variadic {
            return Err(Error("variadic".into()));
        }
        if gf.ty.params.len() != hf.ty.params.len() {
            return Err(Error("parameter counts differ between targets".into()));
        }
        let mut pre = String::new();
        let mut post = String::new();
        let mut args = Vec::new();
        let mut protos = Vec::new();
        let sret = match (
            gf.ty.ret.strip(self.g).clone(),
            hf.ty.ret.strip(self.h).clone(),
        ) {
            (Ty::Record(gi), Ty::Record(hi)) => match self.record_class(gi, hi) {
                Class::Same(size) => Some((hi, size, None)),
                Class::Record(_) => {
                    self.force_record(gi)?;
                    Some((hi, 0, Some(gi)))
                }
                Class::No(e) => return Err(Error(format!("the record result: {e}"))),
                _ => return Err(Error("a record result that cannot be converted".into())),
            },
            _ => None,
        };
        let mut deep_params: Vec<usize> = Vec::new();
        let mut slot = if sret.is_some() { 4u64 } else { 0 };
        let mut slots = Vec::new();
        for gt in &gf.ty.params {
            let gs = gt.strip(self.g);
            let size = match gs {
                Ty::Array(..) | Ty::Func(_) => 4,
                _ => self.gl.of(gt)?.size,
            };
            slots.push(slot);
            slot += size.div_ceil(4) * 4;
        }
        let pname = |i: usize| gf.params.get(i).cloned().unwrap_or_default();
        for (i, (gt, ht)) in gf.ty.params.iter().zip(&hf.ty.params).enumerate() {
            let off = slots[i];
            let hc = if matches!(ht.strip(self.h), Ty::Record(_)) {
                String::new()
            } else {
                self.host_c(ht)?
            };
            protos.push(hc.clone());
            let a = format!("a{i}");
            let pn = pname(i);
            if let Some(v) = fc.set.get(&pn) {
                let rec = v
                    .strip_prefix("sizeof:")
                    .ok_or_else(|| Error(format!("set {pn}: unknown value {v}")))?;
                let hi = self
                    .h
                    .record(rec)
                    .ok_or_else(|| Error(format!("set {pn}: no host record {rec}")))?;
                let size = self.hl.record(hi)?.layout.size;
                writeln!(pre, "    {hc} {a} = ({hc}){size};").ok();
                args.push(a);
                continue;
            }
            let gs = gt.strip(self.g).clone();
            let hs = ht.strip(self.h).clone();
            if let (Ty::Record(gi), Ty::Record(hi)) = (&gs, &hs) {
                let vt = self.value_type(*hi)?;
                protos.pop();
                protos.push(vt.clone());
                match self.record_class(*gi, *hi) {
                    Class::Same(size) => {
                        writeln!(
                            pre,
                            "    {vt} {a};\n    tg_get(k, &{a}, k->esp + 4 + {off}, {size});"
                        )
                        .ok();
                    }
                    Class::Record(_) => {
                        self.force_record(*gi)?;
                        writeln!(
                            pre,
                            "    {vt} {a};\n    memset(&{a}, 0, sizeof {a});\n    tgi_{}(k, (uint8_t *)&{a}, k->esp + 4 + {off}, NULL);",
                            self.rname(*gi)
                        )
                        .ok();
                    }
                    other => {
                        return Err(Error(format!(
                            "parameter {pn}: a record by value: {other:?}"
                        )));
                    }
                }
                args.push(a);
                continue;
            }
            match (&gs, &hs) {
                (Ty::Ptr(gp), Ty::Ptr(hp)) => {
                    let gv = format!("tg_arg32(k, {off})");
                    writeln!(pre, "    uint32_t g{i} = {gv};").ok();
                    let pc = self.ptr_class(gp, hp);
                    match pc {
                        PtrClass::Window { .. } | PtrClass::WideString => {
                            writeln!(pre, "    void *{a} = tg_ptr(k, g{i});").ok();
                        }
                        PtrClass::Handle => {
                            writeln!(pre, "    void *{a} = tg_unhandle(g{i}, \"{name}\");").ok();
                        }
                        PtrClass::Func(Ok(sig)) => {
                            writeln!(pre, "    void *{a} = tgcb{sig}_bind(g{i});").ok();
                        }
                        PtrClass::Mirror(gi) => {
                            let rn = self.rname(gi);
                            writeln!(pre, "    void *{a} = tgm_{rn}_in(k, g{i});").ok();
                            if fc.ends.as_deref() == Some(pn.as_str()) {
                                let kind = self.mirror_kind(gi).unwrap_or(0);
                                writeln!(
                                    post,
                                    "    if (g{i})\n        tg_mirror_drop({kind}, g{i});"
                                )
                                .ok();
                            } else {
                                writeln!(post, "    if ({a})\n        tgm_{rn}_out(k, {a});").ok();
                            }
                        }
                        PtrClass::Func(Err(e)) => {
                            return Err(Error(format!("callback parameter {pn}: {e}")));
                        }
                        PtrClass::Deep => {
                            let konst = gp.is_const(self.g);
                            let gps = gp.strip(self.g).clone();
                            let shadow = match &gps {
                                Ty::Record(ri) => self.shadow_kind(*ri).map(|k| (*ri, k)),
                                _ => None,
                            };
                            if let Some((ri, kind)) = shadow {
                                self.record_class(ri, self.host_record(ri)?);
                                let rn = self.rname(ri);
                                let gsz = self.gl.record(ri)?.layout.size;
                                let hsz = self.hl.record(self.host_record(ri)?)?.layout.size;
                                writeln!(
                                    pre,
                                    "    uint8_t *{a} = NULL, *l{i} = NULL;\n    if (g{i}) {{\n        int fresh;\n        {a} = tg_shadow({kind}, g{i}, {hsz}, {gsz}, &l{i}, &fresh);\n        tgi_{rn}(k, {a}, g{i}, fresh ? NULL : l{i});\n    }}"
                                )
                                .ok();
                                writeln!(
                                    post,
                                    "    if (g{i}) {{\n        tgo_{rn}(k, g{i}, {a});\n        memcpy(l{i}, k->mem + g{i}, {gsz});"
                                )
                                .ok();
                                if fc.ends.as_deref() == Some(pn.as_str()) {
                                    writeln!(post, "        tg_shadow_drop({kind}, g{i});").ok();
                                }
                                writeln!(post, "    }}").ok();
                            } else {
                                let c = self.class(gp, hp);
                                if let Class::No(e) = &c {
                                    return Err(Error(format!("parameter {pn}: {e}")));
                                }
                                let (gsz, hsz) = (self.gl.of(gp)?.size, self.hl.of(hp)?.size);
                                let n = match fc.len.get(&pn) {
                                    None => "1".to_string(),
                                    Some(l) if l.parse::<u64>().is_ok() => l.clone(),
                                    Some(l) => {
                                        let j = gf.params.iter().position(|p| p == l).ok_or_else(
                                            || Error(format!("len {pn}: no parameter {l}")),
                                        )?;
                                        format!("tg_count(tg_arg32(k, {}))", slots[j])
                                    }
                                };
                                writeln!(
                                    pre,
                                    "    uint32_t n{i} = {n};\n    uint8_t *{a} = g{i} ? tg_alloc(k, (size_t)n{i} * {hsz}) : NULL;"
                                )
                                .ok();
                                deep_params.push(i);
                                if !fc.out.contains(&pn) {
                                    writeln!(
                                        pre,
                                        "    for (uint32_t j = 0; {a} && j < n{i}; j++) {{"
                                    )
                                    .ok();
                                    self.emit_in(
                                        &c,
                                        (
                                            &format!("g{i} + {gsz} * j"),
                                            &format!("{a} + {hsz} * j"),
                                            "NULL",
                                        ),
                                        name,
                                        &mut pre,
                                        "        ",
                                    );
                                    writeln!(pre, "    }}").ok();
                                }
                                if !konst {
                                    writeln!(
                                        post,
                                        "    for (uint32_t j = 0; {a} && j < n{i}; j++) {{"
                                    )
                                    .ok();
                                    self.emit_out(
                                        &c,
                                        &format!("g{i} + {gsz} * j"),
                                        &format!("{a} + {hsz} * j"),
                                        name,
                                        &mut post,
                                        "        ",
                                    );
                                    writeln!(post, "    }}").ok();
                                }
                            }
                        }
                    }
                }
                (Ty::Prim(_) | Ty::Enum(_), _) => {
                    let gp = match &gs {
                        Ty::Enum(e) => self.g.enums[*e].repr,
                        Ty::Prim(p) => *p,
                        _ => Prim::Int,
                    };
                    let size = self.gl.prim(gp)?.size;
                    let v = match gp {
                        Prim::Float => {
                            writeln!(pre, "    uint32_t b{i} = tg_arg32(k, {off});\n    float {a};\n    memcpy(&{a}, &b{i}, 4);").ok();
                            args.push(a);
                            continue;
                        }
                        Prim::Double => {
                            writeln!(pre, "    uint64_t b{i} = tg_arg64(k, {off});\n    double {a};\n    memcpy(&{a}, &b{i}, 8);").ok();
                            args.push(a);
                            continue;
                        }
                        Prim::LongDouble => return Err(Error("long double parameter".into())),
                        _ if size == 8 => format!("tg_arg64(k, {off})"),
                        _ if gp.is_signed() => format!("tg_sext(tg_arg32(k, {off}), {size})"),
                        _ if size < 4 => {
                            format!("(tg_arg32(k, {off}) & 0x{:x}u)", (1u64 << (8 * size)) - 1)
                        }
                        _ => format!("tg_arg32(k, {off})"),
                    };
                    writeln!(pre, "    {hc} {a} = ({hc}){v};").ok();
                }
                _ => return Err(Error(format!("parameter {pn}: {gs:?} is not supported"))),
            }
            args.push(a);
        }
        let gr = gf.ty.ret.strip(self.g).clone();
        let hr = hf.ty.ret.strip(self.h).clone();
        let ret_c = match (&hr, sret) {
            (_, Some((hi, _, _))) => self.value_type(hi)?,
            (Ty::Prim(Prim::Void), _) => "void".to_string(),
            _ => self.host_c(&hf.ty.ret)?,
        };
        let mut fin = String::new();
        match (&gr, &hr) {
            _ if sret.is_some() => {
                let (_, size, conv) = sret.unwrap_or((0, 0, None));
                match conv {
                    None => {
                        writeln!(fin, "    uint32_t ret = tg_arg32(k, 0);\n    tg_put(k, ret, &r, {size});\n    tg_i386_set_eax(k->c, ret);").ok();
                    }
                    Some(gi) => {
                        writeln!(
                            fin,
                            "    uint32_t ret = tg_arg32(k, 0);\n    tgo_{}(k, ret, (const uint8_t *)&r);\n    tg_i386_set_eax(k->c, ret);",
                            self.rname(gi)
                        )
                        .ok();
                    }
                }
            }
            (Ty::Prim(Prim::Void), _) => {}
            (Ty::Ptr(gp), Ty::Ptr(hp)) if fc.ret_count.is_some() => {
                let n = fc.ret_count.unwrap_or(0);
                if !matches!(self.class(gp, hp), Class::Same(_)) {
                    return Err(Error("ret_count on data that needs conversion".into()));
                }
                let size = self.gl.of(gp)?.size * n;
                writeln!(fin, "    tg_i386_set_eax(k->c, tg_copy_out(k, r, {size}));").ok();
            }
            (Ty::Ptr(gp), Ty::Ptr(hp)) => {
                let v = match self.ptr_class(gp, hp) {
                    PtrClass::Window { string: true } => "tg_str_out(k, r)".to_string(),
                    PtrClass::WideString => "tg_wstr_out(k, r)".to_string(),
                    PtrClass::Window { string: false } => format!("tg_unptr(k, r, \"{name}\")"),
                    PtrClass::Handle => "tg_handle(r)".to_string(),
                    PtrClass::Mirror(gi) => format!("tgm_{}_out(k, r)", self.rname(gi)),
                    PtrClass::Func(Ok(sig)) => format!("tgcb{sig}_unbind(r)"),
                    PtrClass::Deep if !deep_params.is_empty() => {
                        let mut v = String::new();
                        for d in &deep_params {
                            v.push_str(&format!("(void *)r == (void *)a{d} ? g{d} : "));
                        }
                        writeln!(
                            fin,
                            "    if (r{})\n        tg_fail(\"{name}\", \"a result that is none of its record arguments\");",
                            deep_params.iter().map(|d| format!(" && (void *)r != (void *)a{d}")).collect::<String>()
                        )
                        .ok();
                        format!("{v}0")
                    }
                    _ => return Err(Error("a pointer result that needs conversion".into())),
                };
                writeln!(fin, "    tg_i386_set_eax(k->c, {v});").ok();
            }
            (Ty::Prim(p), _) | (Ty::Enum(_), Ty::Prim(p)) if p.is_float() => {
                writeln!(fin, "    uint8_t x[10];\n    tg_f64_to_x87((double)r, x);\n    tg_i386_push_x87(k->c, x);").ok();
                if *p == Prim::LongDouble {
                    return Err(Error("long double result".into()));
                }
            }
            (Ty::Prim(_) | Ty::Enum(_), _) => {
                let gp = match &gr {
                    Ty::Enum(e) => self.g.enums[*e].repr,
                    Ty::Prim(p) => *p,
                    _ => Prim::Int,
                };
                let size = self.gl.prim(gp)?.size;
                if size == 8 {
                    writeln!(
                        fin,
                        "    tg_i386_set_eax(k->c, (uint32_t)(uint64_t)r);\n    tg_i386_set_edx(k->c, (uint32_t)((uint64_t)r >> 32));"
                    )
                    .ok();
                } else if gp.is_signed() {
                    writeln!(
                        fin,
                        "    tg_i386_set_eax(k->c, (uint32_t)tg_sext((uint64_t)r, {size}));"
                    )
                    .ok();
                } else {
                    writeln!(
                        fin,
                        "    tg_i386_set_eax(k->c, (uint32_t)((uint64_t)r & 0x{:x}u));",
                        if size == 4 {
                            0xffff_ffffu64
                        } else {
                            (1u64 << (8 * size)) - 1
                        }
                    )
                    .ok();
                }
            }
            _ => return Err(Error(format!("result {gr:?} is not supported"))),
        }
        writeln!(o, "static uint64_t {cname}(rl_ctx *c, uint8_t *mem)\n{{").ok();
        writeln!(o, "    tg_call kk, *k = &kk;\n    tg_begin(k, c, mem);").ok();
        o.push_str(&pre);
        writeln!(
            o,
            "    typedef {ret_c} (*fn_t)({});\n    fn_t fn = (fn_t)({target});",
            if protos.is_empty() {
                "void".to_string()
            } else {
                protos.join(", ")
            }
        )
        .ok();
        let call = format!("fn({})", args.join(", "));
        if ret_c == "void" {
            writeln!(o, "    {call};").ok();
        } else {
            writeln!(o, "    {ret_c} r = {call};").ok();
        }
        o.push_str(&post);
        o.push_str(&fin);
        writeln!(
            o,
            "    return tg_end(k, {});\n}}\n",
            if sret.is_some() { 4 } else { 0 }
        )
        .ok();
        Ok(())
    }
}

/// Generates a library's thunk source from its guest and host interfaces.
pub fn emit(g: &Api, h: &Api, cfg: &Config) -> Result<Output, Error> {
    let mut gn = Gen {
        g,
        h,
        gl: Layouts::new(I386, g),
        hl: Layouts::new(X86_64, h),
        cfg,
        records: BTreeMap::new(),
        order: Vec::new(),
        memo: BTreeMap::new(),
        sigs: Vec::new(),
        cb_code: String::new(),
        cb_protos: String::new(),
        value_types: BTreeMap::new(),
        value_order: Vec::new(),
        visiting: std::collections::BTreeSet::new(),
        lib: ident(&cfg.library.name),
    };
    let mut names: Vec<String> = g.funcs.iter().map(|f| f.name.clone()).collect();
    names.sort();
    names.dedup();
    let mut left_out = Vec::new();
    let mut wrapped = Vec::new();
    let mut lifted = Vec::new();
    let mut thunks = String::new();
    for n in &names {
        if cfg.skipped(n) {
            left_out.push((n.clone(), "skipped by the annotations".to_string()));
            continue;
        }
        if cfg.lifted(n) {
            lifted.push(n.clone());
            continue;
        }
        if let Some(f) = g.func(n)
            && matches!(f.ty.ret.strip(g), Ty::Prim(p) if p.is_float())
            && !cfg
                .funcs
                .get(n)
                .is_some_and(|c| c.float_exact.is_some() || c.hand)
        {
            return Err(Error(format!(
                "{n} returns a floating value: mark it lifted, or float_exact with the reason it is exact"
            )));
        }
        let mut t = String::new();
        if cfg.funcs.get(n).is_some_and(|f| f.hand) {
            if g.func(n).is_none() {
                return Err(Error(format!("hand-written {n} is not declared")));
            }
            writeln!(
                t,
                "uint64_t tgh_{n}(rl_ctx *c, uint8_t *mem);\nstatic uint64_t tgt_{n}(rl_ctx *c, uint8_t *mem)\n{{\n    return tgh_{n}(c, mem);\n}}\n"
            )
            .ok();
            wrapped.push(n.clone());
            thunks.push_str(&t);
            continue;
        }
        let saved = (gn.records.clone(), gn.order.clone(), gn.memo.clone());
        match gn.emit_thunk(wrapped.len(), n, &mut t) {
            Ok(()) => {
                wrapped.push(n.clone());
                thunks.push_str(&t);
            }
            Err(e) => {
                (gn.records, gn.order, gn.memo) = saved;
                left_out.push((n.clone(), e.0));
            }
        }
    }
    let unhandled: Vec<String> = left_out
        .iter()
        .filter(|(n, _)| !cfg.skipped(n))
        .map(|(n, why)| format!("  {n}: {why}"))
        .collect();
    if !unhandled.is_empty() {
        return Err(Error(format!(
            "{} functions have no thunk; annotate them (hand, lifted, skip with a reason):\n{}",
            unhandled.len(),
            unhandled.join("\n")
        )));
    }
    for f in cfg.funcs.keys() {
        if !wrapped.contains(f) && !cfg.lifted(f) {
            let why = left_out
                .iter()
                .find(|(n, _)| n == f)
                .map_or("not declared", |(_, w)| w.as_str());
            return Err(Error(format!(
                "annotated function {f} is not wrapped: {why}"
            )));
        }
    }
    let mut data_code = String::new();
    let mut data_entries = Vec::new();
    for (vn, gty) in &g.vars {
        if cfg.skipped(vn) {
            left_out.push((
                vn.clone(),
                "an exported variable skipped by the annotations".into(),
            ));
            continue;
        }
        let Some((_, hty)) = h.vars.iter().find(|(n, _)| n == vn) else {
            return Err(Error(format!("variable {vn} is missing on the host")));
        };
        let i = data_entries.len();
        let (gsize, conv) = match gty.strip(g) {
            Ty::Array(e, None) => {
                let he = match hty.strip(h) {
                    Ty::Array(he, _) => he.as_ref().clone(),
                    _ => return Err(Error(format!("variable {vn} differs between targets"))),
                };
                if !matches!(gn.class(e, &he), Class::Same(_)) {
                    return Err(Error(format!(
                        "variable {vn}: an array of unknown bound whose elements need conversion"
                    )));
                }
                (
                    0,
                    "        size_t n = tg_symbol_size(hp);\n        memcpy(k->mem + d->at, hp, n);\n"
                        .to_string(),
                )
            }
            _ => {
                let c = gn.class(gty, hty);
                if let Class::No(e) = &c {
                    return Err(Error(format!("variable {vn}: {e}")));
                }
                let gsize = gn.gl.of(gty)?.size;
                let mut o = String::new();
                gn.emit_out(&c, "d->at", "hp", vn, &mut o, "        ");
                (gsize, o)
            }
        };
        writeln!(data_code, "    {{\n        tg_data *d = &tg_{0}_data[{i}];\n        const uint8_t *hp = tg_{0}_dataptr[{i}];\n        if (d->at && hp) {{\n{conv}        }}\n    }}", ident(&cfg.library.name)).ok();
        data_entries.push((vn.clone(), gsize));
    }
    let mut rev = String::new();
    let mut done_sigs = 0;
    while done_sigs < gn.sigs.len() {
        let sig = done_sigs;
        done_sigs += 1;
        let (g_ty, h_ty) = gn.sigs[sig].clone();
        let names: Vec<String> = (0..g_ty.params.len()).map(|i| format!("p{i}")).collect();
        let gfun = crate::model::Func {
            name: format!("callback{sig}"),
            params: names.clone(),
            ty: g_ty,
            file: String::new(),
        };
        let hfun = crate::model::Func {
            name: gfun.name.clone(),
            params: names,
            ty: h_ty,
            file: String::new(),
        };
        let mut pool = String::new();
        let mut ok = true;
        for i in 0..CB_POOL {
            let saved = (gn.records.clone(), gn.order.clone(), gn.memo.clone());
            if gn
                .emit_call(
                    &format!("host function of callback signature {sig}"),
                    &format!("tgrv{sig}_{i}"),
                    (&gfun, &hfun),
                    &crate::config::FnCfg::default(),
                    &format!("tgrv{sig}_fn[{i}]"),
                    &mut pool,
                )
                .is_err()
            {
                (gn.records, gn.order, gn.memo) = saved;
                ok = false;
                break;
            }
        }
        let tramp = format!(
            "    void *h = tg_cb_bind_host(g, tgrv{sig}_fn, tgrv{sig}_at, TG_CB_POOL);\n    if (h)\n        return h;\n"
        );
        if ok {
            let fns: Vec<String> = (0..CB_POOL).map(|i| format!("tgrv{sig}_{i}")).collect();
            writeln!(
                rev,
                "/** @brief Host functions of callback signature {sig} the guest holds, and their guest addresses. */\nstatic void *tgrv{sig}_fn[TG_CB_POOL];\nstatic uint32_t tgrv{sig}_at[TG_CB_POOL];\n{pool}static const rl_fn tgrv{sig}_thunk[TG_CB_POOL] = {{{}}};\n\nstatic inline void *tgcb{sig}_bind(uint32_t g)\n{{\n{tramp}    return tg_cb_bind(tgcb{sig}_fn, tgcb{sig}_tramp, TG_CB_POOL, g, \"callback signature {sig}\");\n}}\n\nstatic inline uint32_t tgcb{sig}_unbind(const void *h)\n{{\n    uint32_t g = tg_cb_guest(tgcb{sig}_fn, tgcb{sig}_tramp, TG_CB_POOL, h);\n    return g ? g : tg_cb_guest_host(h, tgrv{sig}_fn, tgrv{sig}_at, tgrv{sig}_thunk, TG_CB_POOL, \"callback signature {sig}\");\n}}\n",
                fns.join(", ")
            )
            .ok();
        } else {
            writeln!(
                rev,
                "static inline void *tgcb{sig}_bind(uint32_t g)\n{{\n    return tg_cb_bind(tgcb{sig}_fn, tgcb{sig}_tramp, TG_CB_POOL, g, \"callback signature {sig}\");\n}}\n\nstatic inline uint32_t tgcb{sig}_unbind(const void *h)\n{{\n    uint32_t g = tg_cb_guest(tgcb{sig}_fn, tgcb{sig}_tramp, TG_CB_POOL, h);\n    if (!g && h)\n        tg_fail(\"callback signature {sig}\", \"a host function the guest cannot call (its signature does not convert)\");\n    return g;\n}}\n"
            )
            .ok();
        }
    }
    let mut conv = String::new();
    let mut done = 0;
    let mut protos = String::new();
    while done < gn.order.len() {
        let gi = gn.order[done];
        let rn = gn.rname(gi);
        writeln!(
            protos,
            "static inline void tgi_{rn}(tg_call *k, uint8_t *h, uint32_t g, const uint8_t *last);\nstatic inline void tgo_{rn}(tg_call *k, uint32_t g, const uint8_t *h);"
        )
        .ok();
        gn.emit_record(gi, &mut conv)?;
        done += 1;
    }
    for gi in gn.order.clone() {
        let Some(kind) = gn.mirror_kind(gi) else {
            continue;
        };
        let rn = gn.rname(gi);
        let gsize = gn.gl.record(gi)?.layout.size;
        writeln!(
            protos,
            "static inline uint32_t tgm_{rn}_out(tg_call *k, const void *h);\nstatic inline void *tgm_{rn}_in(tg_call *k, uint32_t g);\nstatic inline void *tgm_{rn}_host(uint32_t g);"
        )
        .ok();
        writeln!(
            conv,
            "/** @brief The guest mirror of a host {rn}, written when this call has not written it yet. */\nstatic inline uint32_t tgm_{rn}_out(tg_call *k, const void *h)\n{{\n    uint8_t *last;\n    int convert;\n    uint32_t g = tg_mirror(k, {kind}, h, {gsize}, &last, &convert);\n    if (convert) {{\n        tgo_{rn}(k, g, h);\n        memcpy(last, k->mem + g, {gsize});\n    }}\n    return g;\n}}\n\n/** @brief The host {rn} of a guest mirror, with the fields the guest changed written to it. */\nstatic inline void *tgm_{rn}_in(tg_call *k, uint32_t g)\n{{\n    uint8_t *last;\n    if (!g)\n        return NULL;\n    uint8_t *h = tg_mirror_host({kind}, g, &last, \"{rn}\");\n    tgi_{rn}(k, h, g, last);\n    memcpy(last, k->mem + g, {gsize});\n    return h;\n}}\n\n/** @brief The host {rn} of a guest mirror, unchanged. */\nstatic inline void *tgm_{rn}_host(uint32_t g)\n{{\n    uint8_t *last;\n    return g ? tg_mirror_host({kind}, g, &last, \"{rn}\") : NULL;\n}}\n"
        )
        .ok();
    }
    let lib = &gn.lib;
    let mut o = String::new();
    writeln!(
        o,
        "/** @file\n * @brief Generated by relift-thunkgen from the headers of {} ({}). Do not edit.\n */\n#include \"../../tg.h\"\n\n#include <pthread.h>\n",
        cfg.library.soname,
        if cfg.library.package.is_empty() { "unpinned" } else { &cfg.library.package }
    )
    .ok();
    writeln!(
        o,
        "static const char *const tg_{lib}_names[{}] = {{",
        wrapped.len().max(1)
    )
    .ok();
    for n in &wrapped {
        writeln!(o, "    \"{n}\",").ok();
    }
    writeln!(o, "}};\nstatic void *tg_{lib}_fns[{}];\nstatic pthread_once_t tg_{lib}_once = PTHREAD_ONCE_INIT;\n", wrapped.len().max(1)).ok();
    writeln!(
        o,
        "{}static void tg_{lib}_bind_data(void);\n\nstatic void tg_{lib}_bind(void)\n{{\n{}    for (uint32_t i = 0; i < {}; i++)\n        tg_{lib}_fns[i] = tg_dlsym(\"{}\", tg_{lib}_names[i], {});\n    tg_{lib}_bind_data();\n}}\n",
        if cfg.library.init.is_empty() {
            String::new()
        } else {
            format!("void {}(void);\n\n", cfg.library.init)
        },
        if cfg.library.init.is_empty() {
            String::new()
        } else {
            format!("    {}();\n", cfg.library.init)
        },
        wrapped.len(),
        cfg.library.soname,
        if cfg.library.proc_address.is_empty() {
            "NULL".to_string()
        } else {
            format!("\"{}\"", cfg.library.proc_address)
        }
    )
    .ok();
    writeln!(
        o,
        "static void *tg_{lib}_host(uint32_t i, const char *name)\n{{\n    pthread_once(&tg_{lib}_once, tg_{lib}_bind);\n    if (!tg_{lib}_fns[i])\n        tg_fail(name, \"missing in the host library {}\");\n    return tg_{lib}_fns[i];\n}}\n",
        cfg.library.soname
    )
    .ok();
    writeln!(
        o,
        "/** @brief A handle in a record field: unknown tokens (fields the guest never set) are NULL. */\nstatic inline void *tg_unhandle_field(uint32_t t)\n{{\n    return t ? tg_unhandle(t, \"record field\") : NULL;\n}}\n"
    )
    .ok();
    writeln!(
        o,
        "/** @brief Trampolines per callback signature. */\n#define TG_CB_POOL {CB_POOL}\n"
    )
    .ok();
    for n in &gn.value_order {
        o.push_str(&gn.value_types[n]);
        o.push('\n');
    }
    o.push_str(&protos);
    o.push_str(&gn.cb_protos);
    o.push('\n');
    o.push_str(&gn.cb_code);
    o.push('\n');
    o.push_str(&conv);
    o.push_str(&rev);
    o.push_str(&thunks);
    writeln!(
        o,
        "static tg_data tg_{lib}_data[] = {{{}}};\nstatic const uint8_t *tg_{lib}_dataptr[{}];\n\n/** @brief Copies the exported variables to their guest copies. */\nstatic void tg_{lib}_sync(void)\n{{\n    tg_call kk = {{0}}, *k = &kk;\n    k->mem = tg_mem_base();\n    (void)k;\n{data_code}}}\n\nstatic void tg_{lib}_bind_data(void)\n{{\n{bind_body}}}\n",
        if data_entries.is_empty() {
            "{NULL, 0, 0}".to_string()
        } else {
            data_entries.iter().map(|(n, s)| format!("{{\"{n}\", {s}, 0}}")).collect::<Vec<_>>().join(", ")
        },
        data_entries.len().max(1),
        bind_body = if data_entries.is_empty() {
            "    (void)tg_{lib}_sync;\n    (void)tg_{lib}_dataptr;\n".replace("{lib}", lib)
        } else {
            format!(
                "    for (uint32_t i = 0; i < {}; i++)\n        tg_{lib}_dataptr[i] = tg_dlsym(\"{}\", tg_{lib}_data[i].name, NULL);\n    tg_sync_register(tg_{lib}_sync);\n    tg_{lib}_sync();\n",
                data_entries.len(),
                cfg.library.soname
            )
        }
    )
    .ok();
    writeln!(o, "static const tg_fn tg_{lib}_table[] = {{").ok();
    for n in &wrapped {
        writeln!(o, "    {{\"{n}\", tgt_{n}}},").ok();
    }
    writeln!(
        o,
        "}};\n\nstatic const char *const tg_{lib}_lifted[] = {{{}}};\n\nstatic void tg_{lib}_load(void)\n{{\n    pthread_once(&tg_{lib}_once, tg_{lib}_bind);\n}}\n\nconst tg_lib tg_lib_{lib} = {{\"{}\", {}, tg_{lib}_table, {}, tg_{lib}_lifted, {}, tg_{lib}_data, tg_{lib}_load}};",
        if lifted.is_empty() {
            "NULL".to_string()
        } else {
            lifted.iter().map(|n| format!("\"{n}\"")).collect::<Vec<_>>().join(", ")
        },
        cfg.library.soname,
        wrapped.len(),
        lifted.len(),
        data_entries.len()
    )
    .ok();
    Ok(Output {
        thunks: o,
        wrapped,
        lifted,
        left_out,
    })
}

#[test]
fn diagnostics_keep_both_c_literals() {
    let g = &Api::default();
    let h = g;
    let cfg = &Config::default();
    let gn = Gen {
        g,
        h,
        gl: Layouts::new(I386, g),
        hl: Layouts::new(X86_64, h),
        cfg,
        records: BTreeMap::new(),
        order: Vec::new(),
        memo: BTreeMap::new(),
        sigs: Vec::new(),
        cb_code: String::new(),
        cb_protos: String::new(),
        value_types: BTreeMap::new(),
        value_order: Vec::new(),
        visiting: std::collections::BTreeSet::new(),
        lib: ident(&cfg.library.name),
    };
    let mut text = String::new();
    let class = Class::No("é??/\n\"".to_owned());
    gn.emit_in(&class, ("g", "h", "NULL"), "a\\b", &mut text, "");
    gn.emit_out(&class, "g", "h", "a\\b", &mut text, "");
    let line = r#"tg_fail("a\\b", "\303\251\077\077/\012\"");"#;
    assert_eq!(text.lines().collect::<Vec<_>>(), [line, line]);
}
