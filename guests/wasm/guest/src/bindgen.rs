//! Ahead-of-time import adapters for wasm-bindgen 0.2.130 `--target web` output.

use relift_wasm_formats::{FuncType, ImportKind, ValType};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

/// C definitions and the names of imports with no known glue lowering.
pub struct Shims {
    /// A translation unit built alongside the lifted module.
    pub c: String,
    /// These definitions trap rather than guessing at a JavaScript operation.
    pub unsupported: Vec<String>,
}

fn bodies(js: &str) -> Result<BTreeMap<&str, String>, String> {
    let (_, imports) = js
        .split_once("function __wbg_get_imports(")
        .ok_or("missing __wbg_get_imports")?;
    let mut map = BTreeMap::new();
    let mut lines = imports.lines();
    while let Some(line) = lines.next() {
        if line == "    };" {
            break;
        }
        let Some((name, _)) = line
            .strip_prefix("        ")
            .and_then(|s| s.split_once(": function("))
        else {
            continue;
        };
        let mut body = Vec::new();
        loop {
            let line = lines.next().ok_or_else(|| format!("unterminated {name}"))?;
            if line == "        }," || line == "        }, arguments); }," {
                break;
            }
            if !line.trim().starts_with("//") {
                body.push(line.trim());
            }
        }
        if map.insert(name, body.join(" ")).is_some() {
            return Err(format!("duplicate {name}"));
        }
    }
    Ok(map)
}

fn ident(s: &str) -> bool {
    !s.is_empty() && s.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_')
}

fn scalar(t: ValType) -> Option<char> {
    match t {
        ValType::I32 => Some('i'),
        ValType::ExternRef => Some('r'),
        ValType::F32 => Some('f'),
        ValType::F64 => Some('d'),
        _ => None,
    }
}

fn index(s: &str, ty: &FuncType) -> Option<usize> {
    let i = s.strip_prefix("arg")?.parse::<usize>().ok()?;
    (i < ty.params.len()).then_some(i)
}

fn split_args(s: &str) -> Option<Vec<&str>> {
    let mut a = Vec::new();
    let mut start = 0;
    let mut depth = 0u32;
    for (i, c) in s.char_indices() {
        match c {
            '(' => depth += 1,
            ')' => depth = depth.checked_sub(1)?,
            ',' if depth == 0 => {
                a.push(s[start..i].trim());
                start = i + 1;
            }
            _ => (),
        }
    }
    if start < s.len() {
        a.push(s[start..].trim());
    }
    (depth == 0).then_some(a)
}

type Enums<'a> = BTreeMap<&'a str, Vec<&'a str>>;

fn enums(js: &str) -> Enums<'_> {
    js.lines()
        .filter_map(|line| {
            let (k, v) = line
                .strip_prefix("const __wbindgen_enum_")?
                .split_once(" = [")?;
            let names = v
                .strip_suffix("];")?
                .split(", ")
                .map(|s| {
                    let name = s.strip_prefix('"')?.strip_suffix('"')?;
                    name.bytes()
                        .all(|c| c.is_ascii_alphanumeric() || b"-_ .".contains(&c))
                        .then_some(name)
                })
                .collect::<Option<Vec<_>>>()?;
            Some((k, names))
        })
        .collect()
}

fn arg(s: &str, ty: &FuncType, enums: &Enums<'_>) -> Option<String> {
    if let Some((k, i)) = s
        .strip_prefix("__wbindgen_enum_")
        .and_then(|s| s.split_once('['))
    {
        let i = index(i.strip_suffix(']')?, ty)?;
        let names = enums.get(k)?;
        let list = names
            .iter()
            .map(|x| format!("\"{x}\""))
            .collect::<Vec<_>>()
            .join(", ");
        return Some(format!(
            "rlw_enum(r, (const char *const[]){{{list}}}, {}, c->fp[{i}])",
            names.len()
        ));
    }
    if let Some((k, a)) = s
        .strip_prefix("get")
        .and_then(|s| s.split_once("FromWasm0("))
    {
        let (p, n) = a.strip_suffix(')')?.split_once(", ")?;
        let (p, n) = (index(p, ty)?, index(n, ty)?);
        if k == "ArrayJsValueView" && ty.params[p] == ValType::I32 && ty.params[n] == ValType::I32 {
            return Some(format!("rlw_extern_array(c,mem,c->fp[{p}],c->fp[{n}])"));
        }
        let (kind, width) = match k {
            "String" => ('s', 1),
            "ArrayU8" => ('u', 1),
            "ArrayI8" => ('i', 1),
            "ArrayU16" => ('u', 2),
            "ArrayI16" => ('i', 2),
            "ArrayI32" => ('i', 4),
            "ArrayU32" => ('u', 4),
            "ArrayF32" => ('f', 4),
            _ => return None,
        };
        return Some(format!(
            "rlw_span(c, mem, c->fp[{p}], c->fp[{n}], {width}, '{kind}')"
        ));
    }
    let (i, t) = if let Some(i) = s.strip_suffix(" >>> 0") {
        (index(i, ty)?, 'u')
    } else if let Some(i) = s.strip_suffix(" !== 0") {
        (index(i, ty)?, 'b')
    } else {
        let i = index(s, ty)?;
        (i, scalar(ty.params[i])?)
    };
    Some(format!("rlw_scalar(r, c->fp[{i}], '{t}')"))
}

fn closure(js: &str, expr: &str) -> Option<String> {
    let (maker, name) = expr.split_once("(arg0, arg1, ")?;
    let mutable = match maker {
        "makeClosure" => 0,
        "makeMutClosure" => 1,
        _ => return None,
    };
    let name = name.strip_suffix(')')?;
    if !ident(name) {
        return None;
    }
    let (_, adapter) = js.split_once(&format!("function {name}("))?;
    let (args, target) = adapter.split_once(") {")?;
    let (target, fallible) = if let Some(rest) = target.trim_start().strip_prefix("try {") {
        let (head, _) = rest.split_once("\n}")?;
        if !head.contains("throw takeFromExternrefTable0(r0);")
            || !head.contains("wasm.__wbindgen_add_to_stack_pointer(16);")
        {
            return None;
        }
        (
            head.trim_start()
                .strip_prefix("const retptr = wasm.__wbindgen_add_to_stack_pointer(-16) >>> 0;")?,
            1,
        )
    } else {
        (target, 0)
    };
    let (target, params) = target.trim_start().strip_prefix("wasm.")?.split_once('(')?;
    let params = if fallible == 1 {
        params.strip_prefix("retptr, ")?
    } else {
        params
    };
    let argc = match args {
        "arg0, arg1" => 0,
        "arg0, arg1, arg2" => 1,
        "arg0, arg1, arg2, arg3" => 2,
        _ => return None,
    };
    let allocator = if argc == 1
        && params.starts_with("arg0, arg1, isLikeNone(arg2) ? 0 : addToExternrefTable0(arg2));")
    {
        let (_, helper) = js.split_once("function addToExternrefTable0(obj) {")?;
        let (alloc, rest) = helper
            .trim_start()
            .strip_prefix("const idx = wasm.")?
            .split_once("();")?;
        if !ident(alloc)
            || !rest
                .trim_start()
                .starts_with("wasm.__wbindgen_externrefs.set(idx, obj);")
        {
            return None;
        }
        format!("\"{alloc}\"")
    } else if params.strip_prefix(args)?.starts_with(");") {
        "NULL".to_owned()
    } else {
        return None;
    };
    if !ident(target) {
        return None;
    }
    let (_, release) = js
        .split_once(&format!("function {maker}("))?
        .1
        .split_once("real._wbg_cb_unref = () => {")?;
    let drop = release
        .split_once("wasm.")?
        .1
        .split_once("(state.a, state.b);")?
        .0;
    ident(drop).then(|| {
        format!("rlw_closure(c, mem, \"{target}\", \"{drop}\", {argc}, {mutable}, {fallible}, {allocator})")
    })
}

fn lower(js: &str, body: &str, ty: &FuncType, enums: &Enums<'_>) -> Option<String> {
    if let Some(rest) = body.strip_prefix(
        "const table = wasm.__wbindgen_externrefs; table.set(0, undefined); table.set(",
    ) {
        let offset = rest.split_once(',')?.0.parse::<u32>().ok()?;
        let values = ["undefined", "null", "true", "false"];
        let expected = values
            .iter()
            .enumerate()
            .map(|(j, v)| format!("table.set({}, {v});", u64::from(offset) + j as u64))
            .collect::<Vec<_>>()
            .join(" ");
        return (format!("table.set({rest}") == expected)
            .then(|| format!("return rlw_seed(c, mem, {offset}u);"));
    }
    if let Some(class) = body
        .strip_prefix("let result; try { result = arg0 instanceof ")
        .and_then(|s| {
            s.strip_suffix("; } catch (_) { result = false; } const ret = result; return ret;")
        })
    {
        return (ty.params == [ValType::ExternRef] && class.split('.').all(ident)).then(|| {
            format!("c->fp[0] = rlw_instanceof(r, c->fp[0], \"{class}\"); return RL_OK;")
        });
    }
    if let Some(release) = body.strip_prefix("let deferred0_0; let deferred0_1; try { deferred0_0 = arg0; deferred0_1 = arg1; console.error(getStringFromWasm0(arg0, arg1)); } finally { wasm.").and_then(|s|s.strip_suffix("(deferred0_0, deferred0_1, 1); }")) {
        return ident(release).then(||format!("return rlw_console_bytes(c, mem, \"{release}\");"));
    }
    if ty.params == [ValType::I32, ValType::I32] && ty.results == [ValType::ExternRef]
        && let Some(executor) = body.strip_prefix("try { var state0 = {a: arg0, b: arg1}; var cb0 = (arg0, arg1) => { const a = state0.a; state0.a = 0; try { return ")
            .and_then(|s| s.strip_suffix("(a, state0.b, arg0, arg1); } finally { state0.a = a; } }; const ret = new Promise(cb0); return ret; } finally { state0.a = 0; }"))
        && ident(executor)
    {
        let args = "arg0, arg1, arg2, arg3";
        let (_, adapter) = js.split_once(&format!("function {executor}({args}) {{"))?;
        let (target, tail) = adapter.trim_start().strip_prefix("wasm.")?.split_once('(')?;
        if ident(target) && tail.strip_prefix(args)?.starts_with(");") {
            return Some(format!("return rlw_execute_promise(c,mem,\"{target}\");"));
        }
        return None;
    }
    let thrown = match body {
        "throw arg0;" if ty.params == [ValType::ExternRef] => Some("rlw_retain(r,c->fp[0])"),
        "throw new Error(getStringFromWasm0(arg0, arg1));"
            if ty.params == [ValType::I32, ValType::I32] =>
        {
            Some("rlw_error(c,rlw_span(c,mem,c->fp[0],c->fp[1],1,'s'))")
        }
        _ => None,
    };
    if let Some(value) = thrown {
        return Some(format!(
            "rlw_val v = {value}; if (c->trap) {{ rlw_release(r,v); return RL_PENDING; }} rlw_release(r,host->exception); host->exception=v; return rl_wasm_trap(c,mem,RL_WASM_TRAP_EXCEPTION,c->pc);"
        ));
    }
    let mut out = match &ty.results[..] {
        [] => 'v',
        [t] => scalar(*t)?,
        _ => return None,
    };
    if body.starts_with("const obj = arg1; const ret = typeof(obj) === 'number' ? obj : undefined; getDataViewMemory0().setFloat64(") && ty.params == [ValType::I32,ValType::ExternRef] {
        return Some("return rlw_return_number(c, mem, c->fp[1]);".into());
    }
    if body
        == "const v = arg0; const ret = typeof(v) === 'boolean' ? v : undefined; return isLikeNone(ret) ? 0xFFFFFF : ret ? 1 : 0;"
        && ty.params == [ValType::ExternRef]
    {
        return Some("c->fp[0] = rlw_kind(r,c->fp[0]) == RLW_K_BOOL ? c->fp[0] == RLW_TRUE : 0xffffff; return RL_OK;".into());
    }
    if body == "const val = arg0; const ret = typeof(val) === 'object' && val !== null; return ret;"
        && ty.params == [ValType::ExternRef]
        && ty.results == [ValType::I32]
    {
        return Some("enum rlw_kind kind = rlw_kind(r,c->fp[0]); c->fp[0] = kind == RLW_K_OBJECT || kind == RLW_K_ARRAY || kind == RLW_K_PROMISE || kind == RLW_K_HOST; return RL_OK;".into());
    }
    if ty.params == [ValType::I32, ValType::ExternRef] && ty.results.is_empty()
        && let Some(key) = body.strip_prefix("const ret = arg1.")
            .and_then(|s| s.strip_suffix("; getDataViewMemory0().setFloat64((arg0 >>> 0) + 8 * 1, isLikeNone(ret) ? 0 : ret, true); getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, !isLikeNone(ret), true);"))
        && ident(key)
    {
        return Some(format!("rlw_val v = rlw_get(r,c->fp[1],\"{key}\"); uint64_t rc = rlw_return_number(c, mem, v); rlw_release(r,v); return rc;"));
    }
    if ty.params == [ValType::I32, ValType::ExternRef] && ty.results.is_empty()
        && let Some(alloc) = body.strip_prefix("const ret = arg1.data; const ptr1 = passArray8ToWasm0(ret, wasm.").and_then(|s| s.strip_suffix("); const len1 = WASM_VECTOR_LEN; getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 1, len1, true); getDataViewMemory0().setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);"))
        && ident(alloc)
    {
        return Some(format!("rlw_val data = rlw_get(r,c->fp[1],\"data\"); size_t n; const uint8_t *p = rlw_bytes(r,data,&n); rlw_val bytes = p ? rlw_string(r,(const char *)p,n) : RLW_UNDEFINED; rlw_release(r,data); return rlw_return_string(c,mem,bytes,\"{alloc}\");"));
    }
    let mut alloc = None;
    let mut enum_result = None;
    let expr = if let Some((head, tail)) = body.split_once("passStringToWasm0(ret, wasm.") {
        if ty.params.first() != Some(&ValType::I32)
            || !tail.ends_with(".setInt32((arg0 >>> 0) + 4 * 0, ptr1, true);")
        {
            return None;
        }
        alloc = Some(tail.split_once(',')?.0).filter(|name| ident(name));
        alloc?;
        let head = head
            .strip_suffix("; var ptr1 = isLikeNone(ret) ? 0 : ")
            .or_else(|| head.strip_suffix("; const ptr1 = "))?;
        if head
            == "const val = `onmessage = function (ev) { let [ia, index, value] = ev.data; ia = new Int32Array(ia.buffer); let result = Atomics.wait(ia, index, value); postMessage(result); }; `; const ret = typeof URL.createObjectURL === 'undefined' ? \"data:application/javascript,\" + encodeURIComponent(val) : URL.createObjectURL(new Blob([val], { type: \"text/javascript\" }))"
            && ty.params == [ValType::I32]
        {
            return Some(format!(
                "return rlw_return_string(c,mem,rlw_wait_url(host),\"{}\");",
                alloc?
            ));
        }
        if head == "const obj = arg1; const ret = typeof(obj) === 'string' ? obj : undefined" {
            "arg1"
        } else {
            head.strip_prefix("const ret = ")?
        }
    } else if let Some((expression, tail)) = body
        .strip_prefix("const ret = ")
        .and_then(|s| s.split_once("; return (__wbindgen_enum_"))
    {
        let (key, fallback) = tail.split_once(".indexOf(ret) + 1 || ")?;
        let names = enums.get(key)?;
        let fallback = fallback.strip_suffix(") - 1;")?.parse::<usize>().ok()?;
        if fallback != names.len() + 1 || ty.results != [ValType::I32] {
            return None;
        }
        enum_result = Some(names);
        expression
    } else if let Some(s) = body
        .strip_prefix("const ret = ")
        .and_then(|s| s.strip_suffix("; return isLikeNone(ret) ? 0xFFFFFF : ret ? 1 : 0;"))
    {
        if ty.results != [ValType::I32] {
            return None;
        }
        out = 'B';
        s
    } else if let Some(s) = body
        .strip_prefix("const ret = ")
        .and_then(|s| s.strip_suffix("; return isLikeNone(ret) ? 0 : addToExternrefTable0(ret);"))
    {
        out = 'o';
        s
    } else {
        body.strip_prefix("const ret = ")
            .and_then(|s| s.strip_suffix("; return ret;"))
            .or_else(|| body.strip_suffix(';'))?
    };
    let mut code = String::new();
    let mut n = 0;
    let value = if expr.starts_with("makeMutClosure(") || expr.starts_with("makeClosure(") {
        closure(js, expr)?
    } else if expr == "debugString(arg1)"
        && alloc.is_some()
        && ty.params == [ValType::I32, ValType::ExternRef]
    {
        "rlw_debug_string(r, c->fp[1])".into()
    } else if expr == "Promise.resolve(arg0)" {
        "rlw_resolved(r, c->fp[0])".into()
    } else if expr == "queueMicrotask(arg0)" {
        "rlw_queue_microtask(r, c->fp[0])".into()
    } else if expr == "typeof(arg0) === 'string'" && ty.params == [ValType::ExternRef] {
        "rlw_bool(rlw_kind(r,c->fp[0]) == RLW_K_STRING)".into()
    } else if expr == "typeof(arg0) === 'function'" {
        "rlw_bool(rlw_kind(r,c->fp[0]) == RLW_K_FUNCTION)".into()
    } else if expr == "Reflect.get(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_reflect(r, c->fp[0], c->fp[1])".into()
    } else if expr == "arg0 === undefined" || expr == "arg0 === null" {
        let k = if expr.ends_with("null") {
            "RLW_NULL"
        } else {
            "RLW_UNDEFINED"
        };
        format!("rlw_bool(c->fp[0] == {k})")
    } else if ["globalThis", "window", "self"]
        .iter()
        .any(|g| expr == format!("typeof {g} === 'undefined' ? undefined : {g}"))
    {
        "rlw_retain(r, host->global)".into()
    } else if expr == "new Worker(getStringFromWasm0(arg0, arg1), arg2)"
        && ty.params == [ValType::I32, ValType::I32, ValType::ExternRef]
    {
        "rlw_spawn(c,mem,c->fp[2])".into()
    } else if expr == "new Worker(getStringFromWasm0(arg0, arg1))"
        && ty.params == [ValType::I32, ValType::I32]
    {
        "rlw_spawn(c,mem,RLW_UNDEFINED)".into()
    } else if expr == "Object.is(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_bool(rlw_same_value(r,c->fp[0],c->fp[1]))".into()
    } else if expr == "Math.random()" {
        "rlw_random(r)".into()
    } else if expr == "Reflect.set(arg0, arg1, arg2)" {
        "rlw_property(r,c->fp,1)".into()
    } else if expr == "Reflect.has(arg0, arg1)" {
        "rlw_property(r,c->fp,0)".into()
    } else if expr == "new Error(getStringFromWasm0(arg0, arg1))"
        && ty.params == [ValType::I32, ValType::I32]
    {
        "rlw_error(c, rlw_span(c,mem,c->fp[0],c->fp[1],1,'s'))".into()
    } else if expr == "console.error(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        code.push_str("rlw_log(r,c->fp[0]); ");
        "rlw_log(r,c->fp[1])".into()
    } else if expr == "typeof global === 'undefined' ? undefined : global" && ty.params.is_empty() {
        // Unlike globalThis, Node's `global` is absent in a browser realm.
        "RLW_UNDEFINED".into()
    } else if expr == "IDBKeyRange.bound(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_key_range(c,mem,c->fp[0],c->fp[1])".into()
    } else if expr == "new Uint8ClampedArray(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_clamped_array(r,c->fp[0])".into()
    } else if expr == "new ImageData(arg0, arg1 >>> 0)"
        && ty.params == [ValType::ExternRef, ValType::I32]
    {
        "rlw_image_data(c,mem,c->fp[0],c->fp[1])".into()
    } else if expr == "new Blob(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_blob(c,mem,c->fp[0],RLW_UNDEFINED)".into()
    } else if expr == "new Blob(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_blob(c,mem,c->fp[0],c->fp[1])".into()
    } else if expr == "URL.createObjectURL(arg1)"
        && alloc.is_some()
        && ty.params == [ValType::I32, ValType::ExternRef]
    {
        "rlw_object_url(host,c->fp[1])".into()
    } else if expr == "URL.revokeObjectURL(getStringFromWasm0(arg0, arg1))"
        && ty.params == [ValType::I32, ValType::I32]
    {
        "rlw_revoke_url(c,mem)".into()
    } else if expr == "import.meta.url" && ty.params.is_empty() {
        "host->module_url ? rlw_string(r,host->module_url,strlen(host->module_url)) : RLW_UNDEFINED"
            .into()
    } else if expr == "new FileReader()" && ty.params.is_empty() {
        "rlw_file_reader(r)".into()
    } else if expr == "new Image()" && ty.params.is_empty() {
        "rlw_empty_image(r)".into()
    } else if expr == "new Error()" {
        "rlw_error(c, RLW_UNDEFINED)".into()
    } else if matches!(
        expr,
        "new ResizeObserver(arg0)" | "new IntersectionObserver(arg0)"
    ) && ty.params == [ValType::ExternRef]
    {
        let key = expr.strip_prefix("new ")?.strip_suffix("(arg0)")?;
        format!("rlw_method(c,host->global,\"{key}\",(rlw_val[]){{c->fp[0]}},1)")
    } else if expr == "new VideoEncoder(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_video_new(c,mem,\"VideoEncoder\",(rlw_val[]){c->fp[0]},1)".into()
    } else if expr == "new VideoFrame(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_video_new(c,mem,\"VideoFrame\",(rlw_val[]){c->fp[0],c->fp[1]},2)".into()
    } else if expr == "VideoEncoder.isConfigSupported(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_video_support(c,c->fp[0])".into()
    } else if expr == "ResizeObserverEntry.prototype" {
        "rlw_object(r)".into()
    } else if expr == "Object.getOwnPropertyDescriptor(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_descriptor(r,c->fp[0],c->fp[1])".into()
    } else if expr == "new MessageChannel()" {
        "rlw_message_channel(host->loop)".into()
    } else if expr == "new Intl.DateTimeFormat(arg0, arg1)"
        && ty.params == [ValType::ExternRef, ValType::ExternRef]
    {
        "rlw_datetime(r,c->fp[1])".into()
    } else if expr == "startWorkers(arg0, arg1, wbg_rayon_PoolBuilder.__wrap(arg2))"
        && ty.params == [ValType::ExternRef, ValType::ExternRef, ValType::I32]
        && ty.results == [ValType::ExternRef]
    {
        "rlw_start_workers(c,mem,c->fp[0],c->fp[1],c->fp[2])".into()
    } else if expr == "Atomics.waitAsync" {
        "rlw_wait_function(c)".into()
    } else if expr == "Atomics.waitAsync(arg0, arg1 >>> 0, arg2)"
        && ty.params == [ValType::ExternRef, ValType::I32, ValType::I32]
    {
        "rlw_wait_async(c,c->fp[0],c->fp[1],c->fp[2])".into()
    } else if expr == "Date.now()" {
        "rlw_number(r,rlw_now())".into()
    } else if expr == "new Date()" {
        "rlw_date(r,rlw_now())".into()
    } else if expr == "new Date(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_date(r,rlw_num(r,c->fp[0]))".into()
    } else if expr == "wasmModule" && ty.params.is_empty() && ty.results == [ValType::ExternRef] {
        "rlw_module(c)".into()
    } else if expr == "wasm.memory" {
        "rlw_memory(c,mem)".into()
    } else if expr == "new Uint8Array(arg0, arg1 >>> 0, arg2 >>> 0)"
        && ty.params == [ValType::ExternRef, ValType::I32, ValType::I32]
    {
        "rlw_u8_new(c,mem,c->fp[0],c->fp[1],(uint32_t)c->fp[2])".into()
    } else if expr == "new Uint8Array(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_u8_new(c,mem,c->fp[0],0,UINT64_MAX)".into()
    } else if expr == "new Uint8Array(arg0 >>> 0)" && ty.params == [ValType::I32] {
        "rlw_u8_copy(r,NULL,(uint32_t)c->fp[0])".into()
    } else if expr == "new Uint8Array(getArrayU8FromWasm0(arg0, arg1))"
        && ty.params == [ValType::I32, ValType::I32]
    {
        "rlw_copy_bytes(c,mem,c->fp[0],c->fp[1],RLW_UNDEFINED)".into()
    } else if expr == "Uint8Array.prototype.set.call(getArrayU8FromWasm0(arg0, arg1), arg2)"
        && ty.params == [ValType::I32, ValType::I32, ValType::ExternRef]
    {
        "rlw_copy_bytes(c,mem,c->fp[0],c->fp[1],c->fp[2])".into()
    } else if expr == "new Int32Array(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_buffer_view(c,mem,c->fp[0],4,'i')".into()
    } else if expr == "Array.isArray(arg0)" && ty.params == [ValType::ExternRef] {
        "rlw_bool(rlw_kind(r,c->fp[0]) == RLW_K_ARRAY)".into()
    } else if expr == "Array.from(arg0)" && ty.params == [ValType::ExternRef] {
        code.push_str("if (rlw_kind(r,c->fp[0]) != RLW_K_ARRAY) return rlw_unsupported(c,mem,host->active_import);\n    rlw_val copy = rlw_array(r);\n    for (uint32_t j = 0; j < rlw_length(r,c->fp[0]); j++) rlw_push(r,copy,rlw_index(r,c->fp[0],j));\n    ");
        "copy".into()
    } else if let Some(items) = expr
        .strip_prefix("Array.of(")
        .and_then(|s| s.strip_suffix(')'))
    {
        code.push_str("rlw_val array = rlw_array(r);\n    ");
        for item in items.split(", ") {
            let i = index(item, ty)?;
            if ty.params[i] != ValType::ExternRef {
                return None;
            }
            let _ = write!(code, "rlw_push(r,array,rlw_retain(r,c->fp[{i}]));\n    ");
        }
        "array".into()
    } else if expr == "new Array()" {
        "rlw_array(r)".into()
    } else if expr == "arg0[arg1 >>> 0]" {
        "rlw_index(r, c->fp[0], c->fp[1])".into()
    } else if matches!(
        expr,
        "console.info(arg0)"
            | "console.log(arg0)"
            | "console.error(arg0)"
            | "console.warn(arg0)"
            | "console.debug(arg0)"
    ) {
        "rlw_log(r, c->fp[0])".into()
    } else if expr == "new Object()" {
        "rlw_object(r)".into()
    } else if let Some((receiver, member)) = expr.split_once('.').or(match expr {
        "setTimeout(arg0, arg1)" | "clearTimeout(arg0)" | "fetch(arg0)" => {
            Some(("globalThis", expr))
        }
        "new Headers()"
        | "new WebSocket(getStringFromWasm0(arg0, arg1))"
        | "new OffscreenCanvas(arg0 >>> 0, arg1 >>> 0)"
        | "new AbortController()"
        | "new Request(getStringFromWasm0(arg0, arg1), arg2)" => {
            Some(("globalThis", expr.strip_prefix("new ")?))
        }
        _ => None,
    }) {
        let object = if receiver == "globalThis" {
            "host->global".into()
        } else {
            let i = index(receiver, ty)?;
            if ty.params[i] != ValType::ExternRef {
                return None;
            }
            format!("c->fp[{i}]")
        };
        if let Some((key, v)) = member.split_once(" = ") {
            if !ident(key) {
                return None;
            }
            let v = if v == "arg1 === 0 ? undefined : getStringFromWasm0(arg1, arg2)"
                && ty.params == [ValType::ExternRef, ValType::I32, ValType::I32]
            {
                "c->fp[1] ? rlw_span(c,mem,c->fp[1],c->fp[2],1,'s') : RLW_UNDEFINED".into()
            } else {
                arg(v, ty, enums)?
            };
            return Some(format!(
                "rlw_val v = {v};\n    if (c->trap) return RL_PENDING;\n    rlw_set(r, {object}, \"{key}\", v);\n    return RL_OK;"
            ));
        } else if let Some((key, args)) = member.split_once('(') {
            if !ident(key) {
                return None;
            }
            let args = split_args(args.strip_suffix(')')?)?;
            n = args.len();
            if n > 0 {
                let _ = writeln!(code, "rlw_val a[{n}];");
                for (k, s) in args.iter().enumerate() {
                    let _ = writeln!(code, "    a[{k}] = {};", arg(s, ty, enums)?);
                }
            }
            let a = if n == 0 { "NULL" } else { "a" };
            format!("c->trap ? RLW_UNDEFINED : rlw_method(c, {object}, \"{key}\", {a}, {n})")
        } else if ident(member) {
            format!("rlw_get(r, {object}, \"{member}\")")
        } else {
            return None;
        }
    } else {
        arg(expr, ty, enums)?
    };
    let _ = writeln!(code, "rlw_val v = {value};");
    if n > 0 {
        let _ = writeln!(
            code,
            "    for (unsigned j = 0; j < {n}; j++) rlw_release(r, a[j]);"
        );
    }
    if let Some(names) = enum_result {
        let list = names
            .iter()
            .map(|x| format!("\"{x}\""))
            .collect::<Vec<_>>()
            .join(", ");
        let _ = write!(
            code,
            "    if (c->trap) {{ rlw_release(r,v); return RL_PENDING; }}\n    c->fp[0] = rlw_enum_index(r,v,(const char *const[]){{{list}}},{});\n    rlw_release(r,v); return RL_OK;",
            names.len()
        );
        return Some(code);
    }
    if let Some(name) = alloc {
        let _ = write!(
            code,
            "    if (c->trap) {{ rlw_release(r, v); return RL_PENDING; }}\n    return rlw_return_string(c, mem, v, \"{name}\");"
        );
        return Some(code);
    }
    let _ = write!(
        code,
        "    if (c->trap) {{ rlw_release(r, v); return RL_PENDING; }}\n    return rlw_result(c, mem, v, '{out}');"
    );
    Some(code)
}

/// Pairs the CLI's rewritten `_bg.wasm` imports with their JS adapter bodies.
///
/// # Errors
///
/// Refuses missing or ambiguous import definitions and invalid modules.
pub fn generate(bytes: &[u8], js: &str) -> Result<Shims, String> {
    let m = relift_wasm_formats::parse(bytes).map_err(|e| format!("{e:?}"))?;
    let mut bodies = bodies(js)?;
    let enums = enums(js);
    let allocator = js
        .split_once("function addToExternrefTable0(obj) {")
        .and_then(|(_, s)| s.trim_start().strip_prefix("const idx = wasm."))
        .and_then(|s| s.split_once("();"))
        .map(|(s, _)| s)
        .filter(|s| ident(s));
    let mut symbols = BTreeSet::new();
    let mut c = String::from("\n#include \"bindgen.h\"\n");
    let mut unsupported = Vec::new();
    for import in &m.imports {
        let ImportKind::Func(index) = import.kind else {
            continue;
        };
        let name = &import.name;
        let body = bodies
            .remove(name.as_str())
            .ok_or_else(|| format!("missing glue for {name}"))?;
        let symbol = crate::cgen::import_name(&import.module, name);
        if !symbols.insert(symbol.clone()) {
            return Err(format!("symbol collision: {symbol}"));
        }
        let _ = writeln!(c, "RL_LIFTED({symbol}) {{");
        if let Some(code) = lower(js, &body, &m.types[index as usize], &enums) {
            c.push_str("    rlw_bindgen *host = c->host;\n    if (!host) return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, c->pc);\n    rlw_realm *r = host->realm;\n");
            let _ = writeln!(c, "    (void)r; host->active_import = \"{symbol}\";");
            if let Some(alloc) = allocator {
                let _ = writeln!(c, "    host->allocator = \"{alloc}\";");
            }
            let _ = writeln!(c, "    {code}");
        } else {
            unsupported.push(name.clone());
            let _ = writeln!(c, "    return rlw_unsupported(c, mem, \"{symbol}\");");
        }
        c.push_str("}\n");
    }
    Ok(Shims { c, unsupported })
}
fn pascal(name: &str) -> String {
    let mut result = String::new();
    for part in name.split('_') {
        let mut chars = part.chars();
        if let Some(first) = chars.next() {
            result.push(first.to_ascii_uppercase());
            result.push_str(chars.as_str());
        }
    }
    result
}

/// Maps browser interface and method names to the pinned WebGPU C ABI.
pub fn gpu_methods() -> BTreeMap<(String, String), String> {
    let schema =
        include_str!("../../../../runtime/third_party/wgpu-native/ffi/webgpu-headers/webgpu.yml");
    let mut mappings = BTreeMap::new();
    let mut class = String::new();
    let mut in_methods = false;
    for line in schema.lines().skip_while(|s| *s != "objects:").skip(1) {
        if !line.is_empty() && !line.starts_with(' ') {
            break;
        }
        if let Some(name) = line.strip_prefix("  - name: ") {
            class = pascal(name);
            in_methods = false;
        } else if line == "    methods:" {
            in_methods = true;
        } else if in_methods && let Some(name) = line.strip_prefix("      - name: ") {
            let method = pascal(name);
            let mut js = method.clone();
            js[..1].make_ascii_lowercase();
            let receiver = match class.as_str() {
                "Instance" => "GPU".into(),
                "Surface" => "GPUCanvasContext".into(),
                _ => format!("GPU{class}"),
            };
            mappings.insert((receiver, js), format!("wgpu{class}{method}"));
        }
    }
    mappings
}
