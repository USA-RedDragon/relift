//! Every write the Switch NVN layer makes into guest memory sets its write
//! marks (`nvn_wrote`, `nvn_st8` to `nvn_st64` in
//! `runtime/guests/switch/nvn/nvn_priv.h`): pages a capture tracks are found
//! written from the marks alone, so an unmarked write leaves stale bytes in
//! the capture the GPU reads. This scan holds the layer's sources to that:
//!
//! - no `rl_st8` to `rl_st64` call, but into the host buffers listed in
//!   [`HOST_STORES`];
//! - every `memcpy`, `memmove` or `memset` whose destination is guest memory
//!   (`mem + ...` and the other names in [`GUEST`]), and every store through
//!   `mem[...]` or a cast of `mem + ...`, is followed by an `nvn_wrote`
//!   before its function ends (a loop of stores is marked once after it).
//!   The copy and fill primitives in `nvn_memory.c` use the lower-level
//!   `nvn_mark_dirty` as part of their write transaction.
//!
//! A writer through a pointer of another name is beyond a scan; the marks
//! check (`debug.check_marks`) finds those at run time. Every exception must
//! still match a line, so the list cannot go stale.

use std::path::{Path, PathBuf};

/// Names a guest memory base goes by in the layer's sources.
const GUEST: [&str; 5] = ["mem", "r->mem", "rq.mem", "g_set.mem", "hos.vm.base"];

/// `rl_stNN` stores allowed: (file, first argument, why).
const HOST_STORES: [(&str, &str, &str); 9] = [
    (
        "nvn_counters.c",
        "b",
        "a host buffer of a report's bytes, written into guest memory through the marking path",
    ),
    (
        "nvn_counters.c",
        "record",
        "a stack buffer staging the value and ticks for a replay report",
    ),
    (
        "nvn_dev.c",
        "storage",
        "the 24-byte stack record copied into device command storage by nvn_copy",
    ),
    (
        "nvn_dev.c",
        "header",
        "the 32-byte stack header copied into the fenced GL sync by nvn_copy",
    ),
    (
        "nvn_draw.c",
        "c0",
        "a host copy of a CUDA kernel's constant bank, given to the GPU",
    ),
    (
        "nvn_memory.c",
        "bytes",
        "stack buffers encoding scalars before nvn_copy into guest memory",
    ),
    (
        "nvn_tex.c",
        "layout",
        "a stack buffer encoding sparse tile layout words before nvn_copy",
    ),
    (
        "nvn_xfb.c",
        "b",
        "a host buffer of a control word, written into guest memory through the marking path",
    ),
    (
        "nvn_xfb.c",
        "st->xfb.counters.map",
        "the transform feedback counters' host-mapped GPU buffer",
    ),
];

fn nvn_dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime/guests/switch/nvn")
}

fn sources() -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = std::fs::read_dir(nvn_dir())
        .expect("nvn sources")
        .filter_map(|e| {
            let p = e.ok()?.path();
            (p.extension()? == "c").then(|| {
                let name = p.file_name().unwrap().to_string_lossy().into_owned();
                (name, std::fs::read_to_string(&p).expect("read"))
            })
        })
        .collect();
    out.sort();
    out
}

/// Whether line l holds code (not a comment line).
fn code(l: &str) -> bool {
    let t = l.trim_start();
    !(t.starts_with("//") || t.starts_with("/*") || t.starts_with('*'))
}

/// The first argument of the call to `f(` at byte i of l.
fn first_arg(l: &str, i: usize, f: &str) -> String {
    let rest = &l[i + f.len()..];
    let mut depth = 0;
    let mut end = rest.len();
    for (k, c) in rest.char_indices() {
        match c {
            '(' => depth += 1,
            ')' if depth == 0 => {
                end = k;
                break;
            }
            ')' => depth -= 1,
            ',' if depth == 0 => {
                end = k;
                break;
            }
            _ => {}
        }
    }
    rest[..end].trim().to_string()
}

/// Whether expression e starts with a guest memory base plus an offset.
fn guest_dest(e: &str) -> bool {
    let e = e.trim_start_matches('(').trim_start();
    GUEST.iter().any(|g| {
        e.strip_prefix(g)
            .is_some_and(|r| r.trim_start().starts_with('+'))
    })
}

/// Calls of name `f(` in l (not as part of a longer name), by byte offset.
fn calls<'a>(l: &'a str, f: &'a str) -> impl Iterator<Item = usize> + 'a {
    l.match_indices(f).filter_map(move |(i, _)| {
        let before = l[..i].chars().next_back();
        (!before.is_some_and(|c| c.is_alphanumeric() || c == '_')).then_some(i)
    })
}

/// Whether the write on line i of lines is marked by an `nvn_wrote` before its function ends (its closing brace in
/// the first column).
fn marked_after(lines: &[&str], i: usize) -> bool {
    for l in &lines[i..] {
        if l.contains("nvn_wrote(") {
            return true;
        }
        if l.starts_with('}') {
            return false;
        }
    }
    false
}

/// These are the implementations of the copy and fill API: invoking nvn_wrote again would duplicate
/// their logical-write notifications. Require the matching dirty mark in the same primitive, not an
/// exemption for arbitrary writes in that file. nvn_guest_ranges exercises the real marks at runtime.
fn primitive_marks_copy(name: &str, lines: &[&str], i: usize, copy: &str) -> bool {
    if name != "nvn_memory.c" {
        return false;
    }
    let (function, mark) = match copy.trim_end() {
        "memmove(hos.vm.base + guest, src, size);" => (
            "nvn_notify_write",
            "nvn_mark_dirty((nvn_guest_view){ 0 }, guest, size);",
        ),
        "memset(hos.vm.base + addr, byte, size);" => (
            "nvn_fill",
            "nvn_mark_dirty((nvn_guest_view){ 0 }, addr, size);",
        ),
        _ => return false,
    };
    lines[..i]
        .windows(2)
        .rev()
        .take_while(|pair| !pair[0].starts_with('}'))
        .any(|pair| {
            let Some((signature, _)) = pair[0].split_once('(') else {
                return false;
            };
            !signature.starts_with(char::is_whitespace)
                && pair[1].starts_with('{')
                && signature.strip_suffix(function).is_some_and(|ty| {
                    !ty.trim().is_empty()
                        && (ty.ends_with(char::is_whitespace) || ty.ends_with('*'))
                })
        })
        && lines[i + 1..]
            .iter()
            .take_while(|l| !l.starts_with('}'))
            .any(|l| l.trim() == mark)
}

#[test]
fn the_nvn_layers_guest_memory_writes_set_write_marks() {
    let mut bad = Vec::new();
    let mut used_host = [false; HOST_STORES.len()];
    let srcs = sources();
    assert!(
        srcs.len() > 20,
        "nvn sources not found at {}",
        nvn_dir().display()
    );
    for (name, text) in &srcs {
        let lines: Vec<&str> = text.lines().collect();
        for (i, l) in lines.iter().enumerate() {
            if !code(l) {
                continue;
            }
            for w in ["rl_st8(", "rl_st16(", "rl_st32(", "rl_st64("] {
                for at in calls(l, w) {
                    let arg = first_arg(l, at, w);
                    match HOST_STORES.iter().position(|(f, a, _)| f == name && *a == arg) {
                        Some(k) => used_host[k] = true,
                        None => bad.push(format!(
                            "{name}:{}: {} into {arg}: use nvn_st{} (guest memory) or list it in HOST_STORES",
                            i + 1,
                            l.trim(),
                            &w[5..w.len() - 1]
                        )),
                    }
                }
            }
            for w in ["memcpy(", "memmove(", "memset("] {
                for at in calls(l, w) {
                    if guest_dest(&first_arg(l, at, w))
                        && !marked_after(&lines, i)
                        && !primitive_marks_copy(name, &lines, i, &l[at..])
                    {
                        bad.push(format!(
                            "{name}:{}: {}: a copy into guest memory with no write mark after it",
                            i + 1,
                            l.trim()
                        ));
                    }
                }
            }
            let t = l.trim();
            for g in GUEST {
                let indexed = t.starts_with(&format!("{g}[")) && store_op(t);
                let cast = t.starts_with("*(") && t.contains(&format!("({g} +")) && store_op(t);
                if (indexed || cast) && !marked_after(&lines, i) {
                    bad.push(format!(
                        "{name}:{}: {t}: a raw store into guest memory; use nvn_st*",
                        i + 1
                    ));
                }
            }
        }
    }
    for (k, (f, a, why)) in HOST_STORES.iter().enumerate() {
        if !used_host[k] {
            bad.push(format!(
                "HOST_STORES lists {f} {a} ({why}), which no line matches any more"
            ));
        }
    }
    assert!(
        bad.is_empty(),
        "unmarked guest memory writes in the NVN layer:\n{}",
        bad.join("\n")
    );
}

/// Whether statement t assigns (`=`, `+=` and the like, not `==`) at its top level after its target.
fn store_op(t: &str) -> bool {
    let b = t.as_bytes();
    let mut depth = 0i32;
    for k in 0..b.len() {
        match b[k] {
            b'(' | b'[' => depth += 1,
            b')' | b']' => depth -= 1,
            b'=' if depth == 0 => {
                let prev = if k > 0 { b[k - 1] } else { b' ' };
                let next = b.get(k + 1).copied().unwrap_or(b' ');
                return next != b'=' && !matches!(prev, b'=' | b'!' | b'<' | b'>');
            }
            _ => {}
        }
    }
    false
}

#[test]
fn the_scan_requires_the_matching_mark_within_the_copy_primitive() {
    let copy = "memset(hos.vm.base + addr, byte, size);";
    let mut lines = [
        "void nvn_fill(nvn_guest_view view, uint64_t addr, int byte, size_t size)",
        "{",
        copy,
        "    nvn_mark_dirty((nvn_guest_view){ 0 }, addr, size);",
        "}",
    ];
    assert!(primitive_marks_copy("nvn_memory.c", &lines, 2, copy));
    assert!(!primitive_marks_copy("nvn_other.c", &lines, 2, copy));
    assert!(!primitive_marks_copy(
        "nvn_memory.c",
        &lines,
        2,
        "memset(hos.vm.base + addr, byte, other_size);"
    ));
    lines.swap(3, 4);
    assert!(!primitive_marks_copy("nvn_memory.c", &lines, 2, copy));
    lines.swap(3, 4);
    lines[0] = "void other_writer(void)";
    assert!(!primitive_marks_copy("nvn_memory.c", &lines, 2, copy));
}

#[test]
fn the_scan_rejects_an_unmarked_copy_in_a_bool_primitive() {
    let copy = "memmove(hos.vm.base + guest, src, size);";
    let mut lines = [
        "bool nvn_notify_write(uint64_t guest, uint64_t size, nvn_write_kind kind, const void *src)",
        "{",
        copy,
        "    nvn_mark_dirty((nvn_guest_view){ 0 }, guest, size);",
        "    return true;",
        "}",
    ];
    assert!(primitive_marks_copy("nvn_memory.c", &lines, 2, copy));
    lines[3] = "    /* missing mark */";
    assert!(!primitive_marks_copy("nvn_memory.c", &lines, 2, copy));
}

#[test]
fn the_scan_finds_unmarked_writes() {
    let lines = [
        "    memcpy(mem + a, src, n);",
        "    x = 1;",
        "}",
        "    for (i = 0; i < n; i++)",
        "        mem[a + i] = 0;",
        "    nvn_wrote(mem, a, n);",
    ];
    assert!(!marked_after(&lines, 0));
    assert!(marked_after(&lines, 4));
    assert!(guest_dest(&first_arg(
        "memset(r->mem + at, 0, 4);",
        0,
        "memset("
    )));
    assert!(!guest_dest(&first_arg(
        "memset(local, 0, 4);",
        0,
        "memset("
    )));
    assert!(store_op("mem[a + 1] = 3;"));
    assert!(store_op("*(uint32_t *)(mem + a) |= 3;"));
    assert!(!store_op("mem[a] == 3;"));
    assert_eq!(
        calls("x = nvn_rl_st64(a); rl_st64(b, 0, v);", "rl_st64(").count(),
        1
    );
}
