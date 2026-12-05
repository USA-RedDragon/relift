//! Reads a library's headers through clang: `zig cc -fsyntax-only -Xclang
//! -ast-dump=json` for one target, then the declarations into an [`Api`].
//! Typedefs come from clang's structured type trees; members and parameters
//! from their printed spellings ([`crate::ctype`]). Functions are kept when
//! the header that declares them is one of the library's own.

use std::collections::BTreeMap;
use std::path::Path;

use serde::Deserialize;

use crate::Error;
use crate::ctype::{self, Names};
use crate::model::{Api, Enum, Field, FnTy, Func, Prim, Record, Ty};

/// What to parse and how.
#[derive(Clone, Debug)]
pub struct Input<'a> {
    /// The zig executable.
    pub zig: &'a Path,
    /// The clang target, such as `x86-linux-gnu` or `x86_64-linux-gnu`.
    pub target: &'a str,
    /// Directories searched after zig's own libc headers (`-idirafter`).
    pub include_dirs: &'a [String],
    /// Macros defined first (`NAME` or `NAME=value`).
    pub defines: &'a [String],
    /// The headers to include, as `<...>` names.
    pub headers: &'a [String],
    /// Path prefixes of the library's own headers; a function declared in a
    /// file under one of them belongs to the library.
    pub own: &'a [String],
    /// A directory for the probe source clang reads.
    pub work: &'a Path,
}

/// Writes the probe source (defines, then includes) and returns its path.
pub fn probe(inp: &Input<'_>, body: &str) -> Result<std::path::PathBuf, Error> {
    let mut src = String::new();
    for d in inp.defines {
        let (n, v) = d.split_once('=').unwrap_or((d, "1"));
        src.push_str(&format!("#define {n} {v}\n"));
    }
    for h in inp.headers {
        src.push_str(&format!("#include <{h}>\n"));
    }
    src.push_str(body);
    std::fs::create_dir_all(inp.work).map_err(|e| Error(format!("{}: {e}", inp.work.display())))?;
    let path = inp.work.join(format!("probe-{}.c", inp.target));
    relift_cache::write_if_changed(&path, src.as_bytes())
        .map_err(|e| Error(format!("{}: {e}", path.display())))?;
    Ok(path)
}

#[derive(Deserialize, Default)]
struct Loc {
    #[serde(default)]
    file: Option<String>,
    #[serde(default, rename = "spellingLoc")]
    spelling: Option<Box<Loc>>,
    #[serde(default, rename = "expansionLoc")]
    expansion: Option<Box<Loc>>,
}

#[derive(Deserialize, Default)]
struct Range {
    #[serde(default)]
    begin: Option<Loc>,
    #[serde(default)]
    end: Option<Loc>,
}

#[derive(Deserialize, Default)]
struct QualType {
    #[serde(default, rename = "qualType")]
    qual: String,
}

#[derive(Deserialize, Default)]
struct DeclRef {
    #[serde(default)]
    id: String,
    #[serde(default)]
    name: String,
}

#[derive(Deserialize, Default)]
struct Node {
    #[serde(default)]
    id: String,
    #[serde(default)]
    kind: String,
    #[serde(default)]
    name: Option<String>,
    #[serde(default)]
    loc: Option<Loc>,
    #[serde(default)]
    range: Option<Range>,
    #[serde(default, rename = "type")]
    ty: Option<QualType>,
    #[serde(default)]
    decl: Option<DeclRef>,
    #[serde(default, rename = "tagUsed")]
    tag_used: Option<String>,
    #[serde(default, rename = "completeDefinition")]
    complete: bool,
    #[serde(default, rename = "isBitfield")]
    bitfield: bool,
    #[serde(default)]
    variadic: bool,
    #[serde(default, rename = "storageClass")]
    storage: Option<String>,
    #[serde(default)]
    value: Option<serde_json::Value>,
    #[serde(default)]
    size: Option<u64>,
    #[serde(default)]
    qualifiers: Option<String>,
    #[serde(default)]
    inner: Vec<Node>,
}

impl Node {
    fn qual(&self) -> &str {
        self.ty.as_ref().map_or("", |t| t.qual.as_str())
    }
}

/// Splits the quoted words of a `-###` command line.
fn words(line: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur: Option<String> = None;
    let mut esc = false;
    for c in line.chars() {
        match (&mut cur, c) {
            (Some(w), _) if esc => {
                w.push(c);
                esc = false;
            }
            (Some(_), '\\') => esc = true,
            (Some(_), '"') => out.extend(cur.take()),
            (Some(w), _) => w.push(c),
            (None, '"') => cur = Some(String::new()),
            (None, _) => {}
        }
    }
    out
}

/// Runs clang on the probe (the headers, then `body`) for the input's
/// target with `action` (such as `-ast-dump=json`, or none for a plain
/// syntax check) and returns what it prints. zig's driver is asked for
/// its compiler command line (`-###`) and that command is run directly,
/// since the driver expects an object file that a syntax-only run never
/// writes.
pub fn clang(inp: &Input<'_>, action: Option<&str>, body: &str) -> Result<String, Error> {
    let path = probe(inp, body)?;
    let mut cmd = relift_proc::command(inp.zig);
    cmd.args(["cc", "-target", inp.target, "-fsyntax-only", "-std=gnu11"]);
    cmd.arg("-Wno-macro-redefined");
    if let Some(a) = action {
        cmd.args(["-Xclang", a]);
    }
    for d in inp.include_dirs {
        cmd.arg("-idirafter").arg(d);
    }
    cmd.arg(&path).arg("-###");
    let out = cmd
        .output()
        .map_err(|e| Error(format!("{}: {e}", inp.zig.display())))?;
    let err = String::from_utf8_lossy(&out.stderr);
    let line = err
        .lines()
        .find(|l| l.contains("\"-cc1\""))
        .ok_or_else(|| {
            Error(format!(
                "zig cc -### printed no compiler command for {}",
                inp.target
            ))
        })?;
    let w = words(line);
    let out = relift_proc::command(&w[0])
        .args(&w[1..])
        .output()
        .map_err(|e| Error(format!("{}: {e}", w[0])))?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr);
        let lines: Vec<&str> = err
            .lines()
            .filter(|l| l.contains("error"))
            .take(8)
            .collect();
        return Err(Error(format!(
            "clang ({}) failed on {:?}:
{}",
            inp.target,
            inp.headers,
            lines.join(
                "
"
            )
        )));
    }
    String::from_utf8(out.stdout).map_err(|_| Error("clang printed non-UTF-8 output".into()))
}

/// Runs clang and returns the JSON AST.
pub fn dump(inp: &Input<'_>) -> Result<String, Error> {
    clang(inp, Some("-ast-dump=json"), "")
}

/// Tracks the file of each node: clang prints a location's file only when
/// it differs from the last one printed.
struct Files {
    last: String,
}

impl Files {
    fn bare(&mut self, l: &Loc) {
        if let Some(f) = &l.file {
            self.last.clone_from(f);
        }
    }

    /// Visits a location; returns the file of its expansion.
    fn loc(&mut self, l: &Loc) -> String {
        if l.spelling.is_none() && l.expansion.is_none() {
            self.bare(l);
            return self.last.clone();
        }
        if let Some(s) = &l.spelling {
            self.bare(s);
        }
        if let Some(e) = &l.expansion {
            self.bare(e);
        }
        self.last.clone()
    }

    /// Visits a node and every node under it, in print order; returns the
    /// file of the node's own location.
    fn node(&mut self, n: &Node, files: &mut BTreeMap<*const Node, String>) -> String {
        let f = n.loc.as_ref().map(|l| self.loc(l)).unwrap_or_default();
        if let Some(r) = &n.range {
            if let Some(b) = &r.begin {
                self.loc(b);
            }
            if let Some(e) = &r.end {
                self.loc(e);
            }
        }
        files.insert(n as *const Node, f.clone());
        for c in &n.inner {
            self.node(c, files);
        }
        f
    }
}

struct Builder {
    api: Api,
    by_id: BTreeMap<String, Ty>,
    tags: BTreeMap<(bool, String), usize>,
    enum_tags: BTreeMap<String, usize>,
    anon: Option<Ty>,
}

impl Names for Builder {
    fn tag(&self, union: bool, tag: &str) -> Ty {
        match self.tags.get(&(union, tag.to_string())) {
            Some(i) => Ty::Record(*i),
            None => Ty::Other(format!("{} {tag}", if union { "union" } else { "struct" })),
        }
    }
    fn enum_tag(&self, tag: &str) -> Ty {
        match self.enum_tags.get(tag) {
            Some(i) => Ty::Enum(*i),
            None => Ty::Other(format!("enum {tag}")),
        }
    }
    fn anon(&self) -> Option<Ty> {
        self.anon.clone()
    }
}

fn prim_of(s: &str) -> Option<Prim> {
    Some(match s {
        "void" => Prim::Void,
        "_Bool" | "bool" => Prim::Bool,
        "char" => Prim::Char,
        "signed char" => Prim::SChar,
        "unsigned char" => Prim::UChar,
        "short" => Prim::Short,
        "unsigned short" => Prim::UShort,
        "int" => Prim::Int,
        "unsigned int" => Prim::UInt,
        "long" => Prim::Long,
        "unsigned long" => Prim::ULong,
        "long long" => Prim::LongLong,
        "unsigned long long" => Prim::ULongLong,
        "__int128" => Prim::Int128,
        "unsigned __int128" => Prim::UInt128,
        "float" => Prim::Float,
        "double" => Prim::Double,
        "long double" => Prim::LongDouble,
        _ => return None,
    })
}

fn int_value(n: &Node) -> Option<i128> {
    match &n.value {
        Some(serde_json::Value::String(v)) => {
            if let Ok(x) = v.parse() {
                return Some(x);
            }
        }
        Some(serde_json::Value::Number(v)) => return v.as_i64().map(i128::from),
        _ => {}
    }
    n.inner.iter().find_map(int_value)
}

impl Builder {
    /// A structured type tree (typedefs and function pointers in them).
    fn tree(&self, n: &Node) -> Ty {
        let first = n.inner.first();
        let sub = |b: &Builder| first.map_or(Ty::Other(n.qual().into()), |c| b.tree(c));
        match n.kind.as_str() {
            "BuiltinType" => match n.qual() {
                "__builtin_va_list" | "__va_list_tag" => Ty::VaList,
                q => prim_of(q).map_or(Ty::Other(q.into()), Ty::Prim),
            },
            "PointerType" | "DecayedType" => Ty::Ptr(Box::new(sub(self))),
            "QualType" => {
                let t = sub(self);
                if n.qualifiers.as_deref().is_some_and(|q| q.contains("const")) {
                    Ty::Const(Box::new(t))
                } else {
                    t
                }
            }
            "ElaboratedType"
            | "ParenType"
            | "AttributedType"
            | "MacroQualifiedType"
            | "BTFTagAttributedType"
            | "CountAttributedType" => sub(self),
            "TypedefType" => match &n.decl {
                Some(d)
                    if d.name == "__builtin_va_list"
                        || d.name == "va_list"
                        || d.name == "__gnuc_va_list" =>
                {
                    Ty::Named(d.name.clone())
                }
                Some(d) => Ty::Named(d.name.clone()),
                None => sub(self),
            },
            "RecordType" | "EnumType" => {
                let id = n.decl.as_ref().map_or("", |d| d.id.as_str());
                self.by_id
                    .get(id)
                    .cloned()
                    .unwrap_or(Ty::Other(n.qual().into()))
            }
            "ConstantArrayType" => Ty::Array(Box::new(sub(self)), n.size),
            "IncompleteArrayType" => Ty::Array(Box::new(sub(self)), None),
            "FunctionProtoType" | "FunctionNoProtoType" => {
                let mut it = n.inner.iter();
                let ret = it.next().map_or(Ty::Prim(Prim::Void), |c| self.tree(c));
                let params = it.map(|c| self.tree(c)).collect();
                Ty::Func(Box::new(FnTy {
                    ret,
                    params,
                    variadic: n.variadic,
                }))
            }
            _ => Ty::Other(n.qual().into()),
        }
    }

    fn spelled(&self, s: &str) -> Ty {
        ctype::parse(s, self).unwrap_or_else(|_| Ty::Other(s.into()))
    }

    /// Registers a record (and the anonymous ones inside it) before its
    /// members are read, so self-references resolve.
    fn declare_record(&mut self, n: &Node) -> usize {
        if let Some(Ty::Record(i)) = self.by_id.get(&n.id) {
            return *i;
        }
        let union = n.tag_used.as_deref() == Some("union");
        let tag = n.name.clone().unwrap_or_default();
        if !tag.is_empty()
            && let Some(&i) = self.tags.get(&(union, tag.clone()))
        {
            self.by_id.insert(n.id.clone(), Ty::Record(i));
            return i;
        }
        let i = self.api.records.len();
        self.api.records.push(Record {
            tag: tag.clone(),
            typedef: String::new(),
            union,
            complete: false,
            packed: false,
            align: None,
            fields: Vec::new(),
        });
        self.by_id.insert(n.id.clone(), Ty::Record(i));
        if !tag.is_empty() {
            self.tags.insert((union, tag), i);
        }
        i
    }

    fn define_record(&mut self, n: &Node) {
        let i = self.declare_record(n);
        if !n.complete || self.api.records[i].complete {
            return;
        }
        let mut fields = Vec::new();
        let (mut packed, mut align) = (false, None);
        let saved = self.anon.take();
        for c in &n.inner {
            match c.kind.as_str() {
                "RecordDecl" => {
                    self.define_record(c);
                    self.anon = self.by_id.get(&c.id).cloned();
                }
                "EnumDecl" => {
                    self.define_enum(c);
                    self.anon = self.by_id.get(&c.id).cloned();
                }
                "FieldDecl" => {
                    let ty = self.spelled(c.qual());
                    let bits = if c.bitfield {
                        c.inner.iter().find_map(int_value).map(|v| v as u32)
                    } else {
                        None
                    };
                    let falign = c
                        .inner
                        .iter()
                        .find(|a| a.kind == "AlignedAttr")
                        .and_then(int_value)
                        .map(|v| v as u64);
                    fields.push(Field {
                        name: c.name.clone().unwrap_or_default(),
                        ty,
                        bits,
                        align: falign,
                    });
                }
                "PackedAttr" => packed = true,
                "AlignedAttr" => align = int_value(c).map(|v| v as u64),
                _ => {}
            }
        }
        self.anon = saved;
        let r = &mut self.api.records[i];
        r.fields = fields;
        r.complete = true;
        r.packed = packed;
        r.align = align;
    }

    fn define_enum(&mut self, n: &Node) {
        if self.by_id.contains_key(&n.id) {
            return;
        }
        let tag = n.name.clone().unwrap_or_default();
        if !tag.is_empty()
            && let Some(&i) = self.enum_tags.get(&tag)
        {
            self.by_id.insert(n.id.clone(), Ty::Enum(i));
            if !self.api.enums[i].values.is_empty() {
                return;
            }
        }
        let mut values = Vec::new();
        let mut repr = Prim::UInt;
        for c in &n.inner {
            if c.kind == "EnumConstantDecl" {
                if let Some(p) = prim_of(c.qual()) {
                    repr = p;
                }
                let v = c.inner.iter().find_map(int_value);
                let v =
                    v.unwrap_or_else(|| values.last().map_or(0, |(_, x): &(String, i128)| x + 1));
                values.push((c.name.clone().unwrap_or_default(), v));
            }
        }
        let e = Enum {
            tag: tag.clone(),
            repr,
            values,
        };
        let i = match self.by_id.get(&n.id) {
            Some(Ty::Enum(i)) => {
                self.api.enums[*i] = e;
                *i
            }
            _ => {
                self.api.enums.push(e);
                self.api.enums.len() - 1
            }
        };
        self.by_id.insert(n.id.clone(), Ty::Enum(i));
        if !tag.is_empty() {
            self.enum_tags.insert(tag, i);
        }
    }
}

/// Builds the interface from clang's JSON AST.
pub fn parse(json: &str, own: &[String]) -> Result<Api, Error> {
    let tu: Node = serde_json::from_str(json).map_err(|e| Error(format!("clang JSON: {e}")))?;
    let mut files = BTreeMap::new();
    Files {
        last: String::new(),
    }
    .node(&tu, &mut files);
    let mut b = Builder {
        api: Api::default(),
        by_id: BTreeMap::new(),
        tags: BTreeMap::new(),
        enum_tags: BTreeMap::new(),
        anon: None,
    };
    let mut prev_anon: Option<Ty> = None;
    for n in &tu.inner {
        match n.kind.as_str() {
            "RecordDecl" => {
                b.define_record(n);
                prev_anon = b.by_id.get(&n.id).cloned();
            }
            "EnumDecl" => {
                b.define_enum(n);
                prev_anon = b.by_id.get(&n.id).cloned();
            }
            "TypedefDecl" => {
                let name = n.name.clone().unwrap_or_default();
                let t = n
                    .inner
                    .first()
                    .map_or(Ty::Other(n.qual().into()), |c| b.tree(c));
                if let Ty::Record(i) = t
                    && b.api.records[i].tag.is_empty()
                    && b.api.records[i].typedef.is_empty()
                {
                    b.api.records[i].typedef.clone_from(&name);
                }
                if let Ty::Enum(i) = t
                    && b.api.enums[i].tag.is_empty()
                {
                    b.api.enums[i].tag.clone_from(&name);
                }
                b.api.typedefs.insert(name, t);
            }
            "VarDecl" if n.storage.as_deref() == Some("extern") => {
                let file = files.get(&(n as *const Node)).cloned().unwrap_or_default();
                let name = n.name.clone().unwrap_or_default();
                if own.iter().any(|o| file.starts_with(o.as_str()))
                    && !b.api.vars.iter().any(|(v, _)| *v == name)
                {
                    let ty = b.spelled(n.qual());
                    b.api.vars.push((name, ty));
                }
            }
            "FunctionDecl" => {
                let file = files.get(&(n as *const Node)).cloned().unwrap_or_default();
                if !own.iter().any(|o| file.starts_with(o.as_str())) {
                    continue;
                }
                let name = n.name.clone().unwrap_or_default();
                if b.api.funcs.iter().any(|f| f.name == name)
                    || n.storage.as_deref() == Some("static")
                {
                    continue;
                }
                b.anon = prev_anon.clone();
                let ty = match b.spelled(n.qual()) {
                    Ty::Func(f) => *f,
                    other => {
                        return Err(Error(format!("{name}: type {other:?} is not a function")));
                    }
                };
                let params = n
                    .inner
                    .iter()
                    .filter(|c| c.kind == "ParmVarDecl")
                    .map(|c| c.name.clone().unwrap_or_default())
                    .collect();
                b.api.funcs.push(Func {
                    name,
                    params,
                    ty,
                    file,
                });
            }
            _ => {}
        }
    }
    Ok(b.api)
}
