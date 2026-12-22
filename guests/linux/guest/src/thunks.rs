//! Wrapped host libraries: i386 programs that link a library relift wraps
//! (zlib, OpenGL: the generated thunks in `runtime/guests/linux/thunks`)
//! call the host's library instead of a lifted copy.
//!
//! The wrapped library's place in the program is a small generated shared
//! object, a stub: it exports every wrapped function as eight bytes of code
//! that jump to the function's thunk slot in the program's slot window
//! (`mov eax, slot; jmp eax`, an indirect jump the dispatch table resolves
//! to the host thunk). The program interpreter loads the stub like any
//! library, so `DT_NEEDED`, symbol binding, `dlopen` and `dlsym` work
//! unchanged.

use std::path::Path;

use crate::program::PAGE;

/// The bytes of one thunk slot in the runtime's window
/// (`runtime/guests/linux/thunks.c`).
pub const SLOT_BYTES: u64 = 16;

/// The generated libraries that are forwarded to the host: only the GPU
/// APIs (OpenGL with GLX, EGL, Vulkan). Every other library, zlib and SDL
/// included, is the guest's own, lifted.
pub const FORWARDED: [&str; 3] = ["gl", "egl", "vulkan"];

/// The guest C library functions every i386 library thunk may call:
/// `__errno_location` to give the guest the errno the host library set,
/// and the stdio calls a host `FILE` over a guest stream makes (tg.c).
pub const LIBC_CALLS: [&str; 8] = [
    "__errno_location",
    "fclose",
    "ferror",
    "fflush",
    "fread",
    "fseek",
    "ftell",
    "fwrite",
];

/// Other sonames of a wrapped library: GLVND's `libOpenGL.so.0` (the GL entry points without GLX) is the
/// wrapped `libGL.so.1` under another name, since the wrapped one has every `gl*` function of it. A needed alias
/// is the wrapped library, and its stub answers to the alias's file name too.
pub const ALIASES: [(&str, &str); 1] = [("libOpenGL.so.0", "libGL.so.1")];

/// The soname of the wrapped library `name` is: `name` itself, or what it is an alias of.
pub fn canonical(name: &str) -> &str {
    ALIASES
        .iter()
        .find(|(alias, _)| *alias == name)
        .map_or(name, |(_, real)| real)
}

/// A library the thunk generator wrapped.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Wrapped {
    /// The generator's name for the library (`z`): the directory under
    /// `thunks/gen` and the suffix of the C table `tg_lib_<name>`.
    pub name: String,
    /// The soname the programs link.
    pub soname: String,
    /// The wrapped functions in table order (sorted by name).
    pub functions: Vec<String>,
    /// The names the guest's own copy of the library keeps: lifted, not
    /// wrapped. A library with any is split: its real file stays in the
    /// program, a stub preloaded before it overrides the wrapped names.
    pub lifted: Vec<String>,
    /// Functions of other guest libraries the hand-written thunks call
    /// (soname, name), such as libX11's XGetWindowAttributes for an EGL
    /// window surface's size: put in the program's symbol table when the
    /// program has that library, so tg64_guest_symbol finds them.
    pub guest_calls: Vec<(String, String)>,
}

impl Wrapped {
    /// Whether the guest's own copy of the library is part of the program.
    pub fn split(&self) -> bool {
        !self.lifted.is_empty()
    }

    /// The soname of the stub: the library's own when it is all wrapped,
    /// else a name of its own so both can be loaded.
    pub fn stub_soname(&self) -> String {
        if self.split() {
            format!("relift-thunks-{}.so", self.name)
        } else {
            self.soname.clone()
        }
    }
}

/// The i386 GPU libraries from their generated runtime tables, sorted by soname.
///
/// # Errors
///
/// A table cannot be read or its metadata and ordered entries disagree.
pub fn manifests(runtime: &Path) -> Result<Vec<Wrapped>, String> {
    let mut out = Vec::new();
    for name in FORWARDED {
        let file = runtime.join(i386_table_source(name));
        let text =
            std::fs::read_to_string(&file).map_err(|e| format!("{}: {e}", file.display()))?;
        out.push(parse_i386_table(name, &text).map_err(|e| format!("{}: {e}", file.display()))?);
    }
    out.sort_by(|a, b| a.soname.cmp(&b.soname));
    Ok(out)
}

/// Source path of an i386 GPU table relative to the runtime root.
pub fn i386_table_source(name: &str) -> String {
    if name == "vulkan" {
        "gpuapi/vk/gen/i386/vki.c".into()
    } else {
        format!("gpuapi/{name}/gen/i386/{name}.c")
    }
}

fn parse_i386_table(name: &str, text: &str) -> Result<Wrapped, &'static str> {
    let head = format!("const tg_lib tg_lib_{name} = {{\"");
    let (soname, rest) = text
        .lines()
        .find_map(|l| l.strip_prefix(&head))
        .and_then(|l| l.split_once("\", "))
        .ok_or("missing library declaration")?;
    let mut fields = rest.split(", ");
    let count: usize = fields
        .next()
        .and_then(|n| n.parse().ok())
        .ok_or("invalid function count")?;
    let table = fields.next().ok_or("missing function table name")?;
    let declaration = format!("static const tg_fn {table}[{count}] = {{");
    let lines = text
        .lines()
        .skip_while(|l| *l != declaration)
        .skip(1)
        .take_while(|l| *l != "};");
    let functions = lines
        .map(|l| {
            l.trim()
                .strip_prefix("{\"")
                .and_then(|l| l.split_once('"'))
                .map(|(n, _)| n.to_string())
                .ok_or("invalid function entry")
        })
        .collect::<Result<Vec<_>, _>>()?;
    if count == 0 || functions.len() != count || !functions.windows(2).all(|w| w[0] < w[1]) {
        return Err("function table count or ordering mismatch");
    }
    let mut guest_calls = Vec::new();
    if matches!(name, "gl" | "egl") {
        guest_calls.extend(["XDisplayString", "XSync"].map(|n| ("libX11.so.6".into(), n.into())));
    }
    if name == "gl" {
        guest_calls.push(("libX11.so.6".into(), "XGetVisualInfo".into()));
        guest_calls.push(("libc.so.6".into(), "malloc".into()));
    }
    Ok(Wrapped {
        name: name.into(),
        soname: soname.into(),
        functions,
        lifted: Vec::new(),
        guest_calls,
    })
}

/// One manifest: the first line is `<soname>: <count> wrapped`, then one
/// function name per indented line, then optionally `lifted from the guest
/// library: <n>` and its names; the `left out:` section is not read.
///
/// # Errors
///
/// No soname line, or a count that disagrees with the list.
pub fn parse_manifest(name: &str, text: &str) -> Result<Wrapped, String> {
    let mut lines = text.lines();
    let head = lines.next().ok_or("empty manifest")?;
    let (soname, rest) = head
        .split_once(": ")
        .ok_or("the first line is not `<soname>: <n> wrapped`")?;
    let count: usize = rest
        .split_whitespace()
        .next()
        .and_then(|n| n.parse().ok())
        .ok_or("the first line has no count")?;
    let mut lines = lines.peekable();
    let section = |lines: &mut std::iter::Peekable<std::str::Lines<'_>>| -> Vec<String> {
        let mut v = Vec::new();
        while let Some(l) = lines.next_if(|l| l.starts_with("  ")) {
            v.push(l.trim().to_string());
        }
        v
    };
    let functions = section(&mut lines);
    let mut lifted = Vec::new();
    if let Some(head) = lines.next_if(|l| l.starts_with("lifted from the guest library: ")) {
        let n: usize = head
            .rsplit(' ')
            .next()
            .and_then(|n| n.parse().ok())
            .ok_or("the lifted line has no count")?;
        lifted = section(&mut lines);
        if lifted.len() != n {
            return Err(format!("{n} lifted announced, {} listed", lifted.len()));
        }
    }
    if functions.len() != count {
        return Err(format!(
            "{count} functions announced, {} listed",
            functions.len()
        ));
    }
    Ok(Wrapped {
        name: name.into(),
        soname: soname.into(),
        functions,
        lifted,
        guest_calls: LIBC_CALLS
            .iter()
            .map(|n| ("libc.so.6".to_string(), (*n).to_string()))
            .collect(),
    })
}

/// The libraries of `wrapped` that `needed` names, in `wrapped` order (the
/// order that numbers the slots).
pub fn wanted<'a>(wrapped: &'a [Wrapped], needed: &[String]) -> Vec<&'a Wrapped> {
    wrapped
        .iter()
        .filter(|w| needed.iter().any(|n| canonical(n) == w.soname))
        .collect()
}

/// The guest address of slot `index` in a window at `base`.
pub fn slot_address(base: u64, index: usize) -> u64 {
    base + SLOT_BYTES * index as u64
}

/// The guest paths a stub answers to: where a loader on a typical i386 root
/// file system looks for `soname`.
pub fn stub_paths(soname: &str) -> Vec<String> {
    if soname.starts_with("relift-thunks-") {
        return vec![format!("/lib/{soname}")];
    }
    [
        "/lib",
        "/usr/lib",
        "/lib/i386-linux-gnu",
        "/usr/lib/i386-linux-gnu",
        "/lib32",
        "/usr/lib32",
    ]
    .iter()
    .map(|d| format!("{d}/{soname}"))
    .collect()
}

/// The guest paths a 64-bit stub answers to.
pub fn stub_paths64(soname: &str) -> Vec<String> {
    if soname.starts_with("relift-thunks-") {
        return vec![format!("/lib/{soname}")];
    }
    let names: Vec<&str> = std::iter::once(soname)
        .chain(
            ALIASES
                .iter()
                .filter(|(_, real)| *real == soname)
                .map(|(a, _)| *a),
        )
        .collect();
    [
        "/lib",
        "/usr/lib",
        "/lib64",
        "/usr/lib64",
        "/lib/x86_64-linux-gnu",
        "/usr/lib/x86_64-linux-gnu",
        "/lib/aarch64-linux-gnu",
        "/usr/lib/aarch64-linux-gnu",
    ]
    .iter()
    .flat_map(|d| names.iter().map(move |n| format!("{d}/{n}")))
    .collect()
}

fn elf_hash(name: &str) -> u32 {
    let mut h: u32 = 0;
    for b in name.bytes() {
        h = (h << 4).wrapping_add(u32::from(b));
        let g = h & 0xf000_0000;
        if g != 0 {
            h ^= g >> 24;
        }
        h &= !g;
    }
    h
}

/// The program header type of the stack's permissions.
const PT_GNU_STACK: u32 = 0x6474_e551;

fn put16(v: &mut [u8], at: usize, x: u16) {
    v[at..at + 2].copy_from_slice(&x.to_le_bytes());
}

fn put32(v: &mut [u8], at: usize, x: u32) {
    v[at..at + 4].copy_from_slice(&x.to_le_bytes());
}

/// The stub shared object of `lib`, whose function `i` jumps to the slot at
/// `slots[i]`: an ELF32 file of two segments, text (read and execute: the
/// headers, the symbol table with its SysV hash, and the code) and data
/// (read and write: `.dynamic`, which the loader updates), without section
/// headers.
pub fn stub_so(lib: &Wrapped, slots: &[u32]) -> Vec<u8> {
    assert_eq!(lib.functions.len(), slots.len());
    let mut code = Vec::with_capacity(8 * slots.len());
    for slot in slots {
        code.extend_from_slice(&[0xb8]);
        code.extend_from_slice(&slot.to_le_bytes());
        code.extend_from_slice(&[0xff, 0xe0, 0x90]);
    }
    let syms: Vec<(&str, usize, usize)> = lib
        .functions
        .iter()
        .enumerate()
        .map(|(i, f)| (f.as_str(), 8 * i, 8))
        .collect();
    shared_object(&lib.stub_soname(), &syms, &code)
}

/// The 64-bit Linux guests that forward the GPU APIs: the generated thunks
/// of `runtime/gpuapi/{gl,egl}/gen/<dir>` take the guest's registers as
/// they are, and a stub's code is the guest's own instructions.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Lp64 {
    /// x86-64: `movabs rax, slot; jmp rax`.
    X86_64,
    /// AArch64: `ldr x16, slot; br x16`.
    Aarch64,
}

impl Lp64 {
    /// The directory of the generated thunks.
    pub fn dir(self) -> &'static str {
        match self {
            Lp64::X86_64 => "x86_64",
            Lp64::Aarch64 => "aarch64",
        }
    }

    fn machine(self) -> u16 {
        match self {
            Lp64::X86_64 => 62,
            Lp64::Aarch64 => 183,
        }
    }
}

/// The wrapped libraries of a 64-bit guest under the runtime root
/// `runtime`: `gl` (libGL.so.1) and `egl` (libEGL.so.1) from the function
/// tables of `gpuapi/<name>/gen/<dir>/<name>.c`, sorted by soname.
///
/// # Errors
///
/// A generated table cannot be read or has no library line.
pub fn manifests64(runtime: &Path, arch: Lp64) -> Result<Vec<Wrapped>, String> {
    let mut out = Vec::new();
    for name in ["gl", "egl"] {
        let file = runtime.join(format!("gpuapi/{name}/gen/{}/{name}.c", arch.dir()));
        let text =
            std::fs::read_to_string(&file).map_err(|e| format!("{}: {e}", file.display()))?;
        let functions: Vec<String> = text
            .lines()
            .filter_map(|l| l.strip_prefix("    {\""))
            .filter_map(|l| l.split_once('"').map(|(n, _)| n.to_string()))
            .collect();
        let head = format!("const tg64_lib tg_lib_{name} = {{\"");
        let soname = text
            .lines()
            .find_map(|l| l.strip_prefix(head.as_str()))
            .and_then(|l| l.split_once('"'))
            .map(|(s, _)| s.to_string())
            .ok_or_else(|| format!("{}: no tg64_lib line", file.display()))?;
        // __errno_location: every thunk gives the guest the errno the host
        // library set; libX11's window size for an EGL window surface.
        let mut guest_calls = vec![("libc.so.6".to_string(), "__errno_location".to_string())];
        if name == "egl" {
            guest_calls.push(("libX11.so.6".into(), "XGetWindowAttributes".into()));
        }
        // GLX over EGL: glXChooseVisual asks the guest's Xlib for the screen's visuals, and a
        // GLX drawable's size is its X window's.
        if name == "gl" {
            guest_calls.push(("libX11.so.6".into(), "XGetVisualInfo".into()));
            guest_calls.push(("libX11.so.6".into(), "XGetWindowAttributes".into()));
        }
        out.push(Wrapped {
            name: name.into(),
            soname,
            functions,
            lifted: Vec::new(),
            guest_calls,
        });
    }
    out.sort_by(|a, b| a.soname.cmp(&b.soname));
    Ok(out)
}

/// The stub shared object of `lib` for a 64-bit guest, whose function `i`
/// jumps to the slot at `slots[i]`: 16 bytes of code each.
pub fn stub_so64(arch: Lp64, lib: &Wrapped, slots: &[u64]) -> Vec<u8> {
    assert_eq!(lib.functions.len(), slots.len());
    let mut code = Vec::with_capacity(16 * slots.len());
    for slot in slots {
        match arch {
            Lp64::X86_64 => {
                code.extend_from_slice(&[0x48, 0xb8]);
                code.extend_from_slice(&slot.to_le_bytes());
                code.extend_from_slice(&[0xff, 0xe0, 0xcc, 0xcc, 0xcc, 0xcc]);
            }
            Lp64::Aarch64 => {
                code.extend_from_slice(&0x5800_0050u32.to_le_bytes());
                code.extend_from_slice(&0xd61f_0200u32.to_le_bytes());
                code.extend_from_slice(&slot.to_le_bytes());
            }
        }
    }
    let syms: Vec<(&str, usize, usize)> = lib
        .functions
        .iter()
        .enumerate()
        .map(|(i, f)| (f.as_str(), 16 * i, 16))
        .collect();
    shared_object64(&lib.stub_soname(), arch.machine(), &syms, &code)
}

fn put64(v: &mut [u8], at: usize, x: u64) {
    v[at..at + 8].copy_from_slice(&x.to_le_bytes());
}

/// The 64-bit shared object `soname` of machine code `machine` whose text
/// holds `code` and exports the functions `syms` (name, offset in `code`,
/// size): two segments (text read and execute, `.dynamic` read and write),
/// a SysV hash table and no section headers.
pub fn shared_object64(
    soname: &str,
    machine: u16,
    syms: &[(&str, usize, usize)],
    code: &[u8],
) -> Vec<u8> {
    let n = syms.len();
    let mut strtab = vec![0u8];
    let soname_off = strtab.len();
    strtab.extend_from_slice(soname.as_bytes());
    strtab.push(0);
    let mut name_off = Vec::with_capacity(n);
    for (f, _, _) in syms {
        name_off.push(strtab.len());
        strtab.extend_from_slice(f.as_bytes());
        strtab.push(0);
    }
    let nsyms = n + 1;
    let nbucket = (nsyms / 2).max(1);
    let hash_off = 64 + 4 * 56;
    let hash_len = 4 * (2 + nbucket + nsyms);
    let sym_off = (hash_off + hash_len + 7) & !7;
    let str_off = sym_off + 24 * nsyms;
    let code_off = (str_off + strtab.len() + 15) & !15;
    let text_end = code_off + code.len();
    let data_off = (text_end + PAGE as usize - 1) & !(PAGE as usize - 1);
    let dyn_len = 16 * 7;
    let mut f = vec![0u8; data_off + dyn_len];
    f[..4].copy_from_slice(b"\x7fELF");
    f[4] = 2;
    f[5] = 1;
    f[6] = 1;
    put16(&mut f, 16, 3);
    put16(&mut f, 18, machine);
    put32(&mut f, 20, 1);
    put64(&mut f, 32, 64);
    put16(&mut f, 52, 64);
    put16(&mut f, 54, 56);
    put16(&mut f, 56, 4);
    put16(&mut f, 58, 64);
    let phdr =
        |f: &mut Vec<u8>, i: usize, kind: u32, off: usize, size: usize, flags: u32, align: u64| {
            let at = 64 + 56 * i;
            put32(f, at, kind);
            put32(f, at + 4, flags);
            put64(f, at + 8, off as u64);
            put64(f, at + 16, off as u64);
            put64(f, at + 24, off as u64);
            put64(f, at + 32, size as u64);
            put64(f, at + 40, size as u64);
            put64(f, at + 48, align);
        };
    phdr(&mut f, 0, 1, 0, text_end, 5, PAGE);
    phdr(&mut f, 1, 1, data_off, dyn_len, 6, PAGE);
    phdr(&mut f, 2, 2, data_off, dyn_len, 6, 8);
    phdr(&mut f, 3, PT_GNU_STACK, 0, 0, 6, 16);
    assert!(hash_off + hash_len <= sym_off);
    put32(&mut f, hash_off, nbucket as u32);
    put32(&mut f, hash_off + 4, nsyms as u32);
    let mut buckets = vec![0u32; nbucket];
    let mut chains = vec![0u32; nsyms];
    for (i, (name, _, _)) in syms.iter().enumerate() {
        let sym = (i + 1) as u32;
        let b = elf_hash(name) as usize % nbucket;
        chains[sym as usize] = buckets[b];
        buckets[b] = sym;
    }
    for (i, b) in buckets.iter().enumerate() {
        put32(&mut f, hash_off + 8 + 4 * i, *b);
    }
    for (i, c) in chains.iter().enumerate() {
        put32(&mut f, hash_off + 8 + 4 * nbucket + 4 * i, *c);
    }
    for (i, off) in name_off.iter().enumerate() {
        let at = sym_off + 24 * (i + 1);
        put32(&mut f, at, *off as u32);
        f[at + 4] = 0x12;
        put16(&mut f, at + 6, 1);
        put64(&mut f, at + 8, (code_off + syms[i].1) as u64);
        put64(&mut f, at + 16, syms[i].2 as u64);
    }
    f[str_off..str_off + strtab.len()].copy_from_slice(&strtab);
    f[code_off..code_off + code.len()].copy_from_slice(code);
    let dynamic = [
        (4u64, hash_off as u64),
        (5, str_off as u64),
        (6, sym_off as u64),
        (10, strtab.len() as u64),
        (11, 24),
        (14, soname_off as u64),
        (0, 0),
    ];
    for (i, (tag, val)) in dynamic.iter().enumerate() {
        put64(&mut f, data_off + 16 * i, *tag);
        put64(&mut f, data_off + 16 * i + 8, *val);
    }
    f
}

/// The i386 shared object `soname` whose text holds `code` and exports the
/// functions `syms` (name, offset in `code`, size): two segments (text
/// read and execute, `.dynamic` read and write), a SysV hash table and no
/// section headers.
pub fn shared_object(soname: &str, syms: &[(&str, usize, usize)], code: &[u8]) -> Vec<u8> {
    let n = syms.len();
    let mut strtab = vec![0u8];
    let soname_off = strtab.len();
    strtab.extend_from_slice(soname.as_bytes());
    strtab.push(0);
    let mut name_off = Vec::with_capacity(n);
    for (f, _, _) in syms {
        name_off.push(strtab.len());
        strtab.extend_from_slice(f.as_bytes());
        strtab.push(0);
    }
    let nsyms = n + 1;
    let nbucket = (nsyms / 2).max(1);
    let hash_off = 52 + 4 * 32;
    let hash_len = 4 * (2 + nbucket + nsyms);
    let sym_off = (hash_off + hash_len + 3) & !3;
    let str_off = sym_off + 16 * nsyms;
    let code_off = (str_off + strtab.len() + 15) & !15;
    let text_end = code_off + code.len();
    let data_off = (text_end + PAGE as usize - 1) & !(PAGE as usize - 1);
    let dyn_len = 8 * 7;
    let total = data_off + dyn_len;
    let mut f = vec![0u8; total];
    f[..4].copy_from_slice(b"\x7fELF");
    f[4] = 1;
    f[5] = 1;
    f[6] = 1;
    put16(&mut f, 16, 3);
    put16(&mut f, 18, 3);
    put32(&mut f, 20, 1);
    put32(&mut f, 28, 52);
    put16(&mut f, 40, 52);
    put16(&mut f, 42, 32);
    put16(&mut f, 44, 4);
    put16(&mut f, 46, 40);
    let phdr =
        |f: &mut Vec<u8>, i: usize, kind: u32, off: usize, size: usize, flags: u32, align: u32| {
            let at = 52 + 32 * i;
            put32(f, at, kind);
            put32(f, at + 4, off as u32);
            put32(f, at + 8, off as u32);
            put32(f, at + 12, off as u32);
            put32(f, at + 16, size as u32);
            put32(f, at + 20, size as u32);
            put32(f, at + 24, flags);
            put32(f, at + 28, align);
        };
    phdr(&mut f, 0, 1, 0, text_end, 5, PAGE as u32);
    phdr(&mut f, 1, 1, data_off, dyn_len, 6, PAGE as u32);
    phdr(&mut f, 2, 2, data_off, dyn_len, 6, 4);
    // A non-executable stack: without PT_GNU_STACK glibc's loader takes the
    // object to need an executable one and fails to load it.
    phdr(&mut f, 3, PT_GNU_STACK, 0, 0, 6, 16);
    let sym_end = sym_off + 16 * nsyms;
    assert!(hash_off + hash_len <= sym_off && sym_end <= str_off);
    put32(&mut f, hash_off, nbucket as u32);
    put32(&mut f, hash_off + 4, nsyms as u32);
    let mut buckets = vec![0u32; nbucket];
    let mut chains = vec![0u32; nsyms];
    for (i, (name, _, _)) in syms.iter().enumerate() {
        let sym = (i + 1) as u32;
        let b = elf_hash(name) as usize % nbucket;
        chains[sym as usize] = buckets[b];
        buckets[b] = sym;
    }
    for (i, b) in buckets.iter().enumerate() {
        put32(&mut f, hash_off + 8 + 4 * i, *b);
    }
    for (i, c) in chains.iter().enumerate() {
        put32(&mut f, hash_off + 8 + 4 * nbucket + 4 * i, *c);
    }
    for (i, off) in name_off.iter().enumerate() {
        let at = sym_off + 16 * (i + 1);
        put32(&mut f, at, *off as u32);
        put32(&mut f, at + 4, (code_off + syms[i].1) as u32);
        put32(&mut f, at + 8, syms[i].2 as u32);
        f[at + 12] = 0x12;
        put16(&mut f, at + 14, 1);
    }
    f[str_off..str_off + strtab.len()].copy_from_slice(&strtab);
    f[code_off..code_off + code.len()].copy_from_slice(code);
    let dynamic = [
        (4u32, hash_off as u32),
        (5, str_off as u32),
        (6, sym_off as u32),
        (10, strtab.len() as u32),
        (11, 16),
        (14, soname_off as u32),
        (0, 0),
    ];
    for (i, (tag, val)) in dynamic.iter().enumerate() {
        put32(&mut f, data_off + 8 * i, *tag);
        put32(&mut f, data_off + 8 * i + 4, *val);
    }
    f
}

/// The code of the i386 vDSO page (`runtime/guests/linux/vdso_i386.c` holds
/// the same bytes for the run-time mapping; a test compares them).
pub const VDSO_CODE: [u8; 0x40] = [
    0x51, 0x52, 0x55, 0x89, 0xe5, 0x0f, 0x34, 0x5d, 0x5a, 0x59, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x58, 0xb8, 0x77, 0x00, 0x00, 0x00, 0xcd, 0x80, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xb8, 0xad, 0x00, 0x00, 0x00, 0xcd, 0x80, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
];

/// The soname of the vDSO module.
pub const VDSO_SONAME: &str = "linux-gate.so.1";

/// The soname of the x86-64 vDSO module.
pub const VDSO_X64_SONAME: &str = "linux-vdso.so.1";

/// The x86-64 vDSO: an ELF shared object that exports the clock calls at
/// version `LINUX_2.6` (`runtime/guests/linux/vdso_x64/vdso.S`; `vdso_x64.c`
/// holds the same bytes for the run-time mapping, and a test compares them).
pub fn vdso_so_x64() -> Vec<u8> {
    include_bytes!("../../../../runtime/guests/linux/vdso_x64/vdso_x64.so").to_vec()
}

/// The vDSO as a shared object: the page the build lifts as a unit, with
/// `__kernel_vsyscall`, the return the sysenter path comes back through,
/// and the two signal return trampolines as its functions.
pub fn vdso_so() -> Vec<u8> {
    shared_object(
        VDSO_SONAME,
        &[
            ("__kernel_vsyscall", 0x00, 7),
            ("__kernel_sysenter_return", 0x07, 4),
            ("__kernel_sigreturn", 0x20, 8),
            ("__kernel_rt_sigreturn", 0x30, 8),
        ],
        &VDSO_CODE,
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_objfile::{Machine, elf};

    #[test]
    fn libopengl_is_the_wrapped_libgl_under_another_name() {
        let gl = Wrapped {
            name: "gl".into(),
            soname: "libGL.so.1".into(),
            functions: vec!["glClear".into()],
            lifted: Vec::new(),
            guest_calls: Vec::new(),
        };
        let all = [gl];
        let needs = |n: &[&str]| n.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(canonical("libOpenGL.so.0"), "libGL.so.1");
        assert_eq!(canonical("libz.so.1"), "libz.so.1");
        assert_eq!(wanted(&all, &needs(&["libOpenGL.so.0"])).len(), 1);
        assert_eq!(
            wanted(&all, &needs(&["libOpenGL.so.0", "libGL.so.1"])).len(),
            1
        );
        assert!(wanted(&all, &needs(&["libEGL.so.1"])).is_empty());
        let paths = stub_paths64("libGL.so.1");
        assert!(paths.contains(&"/usr/lib/x86_64-linux-gnu/libGL.so.1".to_string()));
        assert!(paths.contains(&"/usr/lib/x86_64-linux-gnu/libOpenGL.so.0".to_string()));
        assert!(
            !stub_paths64("libEGL.so.1")
                .iter()
                .any(|p| p.ends_with("libOpenGL.so.0"))
        );
    }

    fn zlib() -> Wrapped {
        Wrapped {
            name: "z".into(),
            soname: "libz.so.1".into(),
            functions: ["adler32", "compress", "crc32", "inflate"]
                .map(String::from)
                .into(),
            lifted: Vec::new(),
            guest_calls: Vec::new(),
        }
    }

    fn runtime() -> std::path::PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime")
    }

    #[test]
    fn i386_manifests_export_generated_egl_glx_and_vulkan() {
        let libs = manifests(&runtime()).expect("reads the i386 libraries");
        for (soname, function) in [
            ("libEGL.so.1", "eglGetError"),
            ("libGL.so.1", "glXQueryExtension"),
            ("libvulkan.so.1", "vkEnumerateInstanceVersion"),
        ] {
            let lib = libs
                .iter()
                .find(|l| l.soname == soname)
                .unwrap_or_else(|| panic!("missing {soname}"));
            assert!(
                lib.functions.iter().any(|f| f == function),
                "missing {function}"
            );
        }
    }

    #[test]
    fn a_manifest_names_the_soname_and_the_functions_and_checks_the_count() {
        let w = parse_manifest(
            "z",
            "libz.so.1: 2 wrapped\n  adler32\n  crc32\nleft out: 1\n  gzdopen: skipped\n",
        )
        .expect("parses");
        assert_eq!(w.soname, "libz.so.1");
        assert_eq!(w.functions, ["adler32", "crc32"]);
        assert!(parse_manifest("z", "libz.so.1: 3 wrapped\n  adler32\n").is_err());
        assert!(parse_manifest("z", "nonsense\n").is_err());
    }

    #[test]
    fn the_generated_manifests_list_the_functions_in_the_order_of_the_c_tables() {
        let libs = manifests(&runtime()).expect("reads");
        assert!(libs.iter().all(|l| FORWARDED.contains(&l.name.as_str())));
        assert!(!libs.iter().any(|l| l.soname == "libz.so.1"));
        assert!(libs.windows(2).all(|w| w[0].soname < w[1].soname));
        for l in &libs {
            let c = std::fs::read_to_string(runtime().join(i386_table_source(&l.name)))
                .expect("table source");
            let table: Vec<String> = c
                .lines()
                .filter_map(|x| x.trim().strip_prefix("{\""))
                .filter_map(|x| x.split_once('"').map(|(n, _)| n.to_string()))
                .collect();
            assert_eq!(table, l.functions, "{}", l.soname);
            let mut sorted = l.functions.clone();
            sorted.sort();
            assert_eq!(sorted, l.functions, "{} is sorted by byte", l.soname);
            assert!(c.contains(&format!(
                "const tg_lib tg_lib_{} = {{\"{}\", {}, ",
                l.name,
                l.soname,
                l.functions.len()
            )));
        }
    }

    #[test]
    fn a_manifest_with_a_lifted_section_reads_the_lifted_names_and_checks_their_count() {
        let t =
            "libx.so.1: 1 wrapped\n  a\nlifted from the guest library: 2\n  b\n  c\nleft out: 0\n";
        let w = parse_manifest("x", t).expect("parses");
        assert_eq!(w.functions, ["a"]);
        assert_eq!(w.lifted, ["b", "c"]);
        assert!(w.split());
        assert_eq!(w.stub_soname(), "relift-thunks-x.so");
        assert!(parse_manifest("x", &t.replace(": 2", ": 3")).is_err());
        let all = parse_manifest(
            "z",
            "libz.so.1: 1 wrapped\n  a\nlifted from the guest library: 0\n",
        )
        .unwrap();
        assert!(!all.split());
        assert_eq!(all.stub_soname(), "libz.so.1");
    }

    #[test]
    fn the_generated_sdl2_manifest_is_split_and_its_lifted_names_match_the_c_table() {
        let sdl = parse_manifest(
            "sdl2",
            &std::fs::read_to_string(runtime().join("guests/linux/thunks/gen/sdl2/tg_sdl2.txt"))
                .unwrap(),
        )
        .unwrap();
        assert!(sdl.split());
        let c = std::fs::read_to_string(runtime().join("guests/linux/thunks/gen/sdl2/tg_sdl2.c"))
            .unwrap();
        for n in &sdl.lifted {
            assert!(c.contains(&format!("\"{n}\"")), "{n}");
        }
        assert!(c.contains(&format!("{}, tg_sdl2_lifted", sdl.lifted.len())));
    }

    #[test]
    fn only_the_wrapped_libraries_a_program_needs_are_wanted_in_table_order() {
        let all = [
            zlib(),
            Wrapped {
                name: "gl".into(),
                soname: "libGL.so.1".into(),
                functions: Vec::new(),
                lifted: Vec::new(),
                guest_calls: Vec::new(),
            },
        ];
        let need = ["libz.so.1".to_string(), "libc.so.6".to_string()];
        let w = wanted(&all, &need);
        assert_eq!(w.len(), 1);
        assert_eq!(w[0].soname, "libz.so.1");
        assert_eq!(slot_address(0x1000, 3), 0x1030);
    }

    #[test]
    fn the_stub_is_an_i386_shared_object_exporting_every_function_with_its_jump() {
        let lib = zlib();
        let slots = [0x2000u32, 0x2010, 0x2020, 0x2030];
        let bytes = stub_so(&lib, &slots);
        let o = elf::parse(&bytes).expect("parses");
        assert_eq!(o.machine, Machine::X86);
        assert_eq!(
            o.dynamic.as_ref().and_then(|d| d.soname.clone()).as_deref(),
            Some("libz.so.1")
        );
        let exports: Vec<_> = o.exports().collect();
        assert_eq!(exports.len(), 4);
        for (i, name) in lib.functions.iter().enumerate() {
            let s = exports.iter().find(|e| &e.name == name).expect("exported");
            assert_eq!(s.size, 8);
            let at = s.value as usize;
            assert_eq!(bytes[at], 0xb8);
            assert_eq!(
                u32::from_le_bytes(bytes[at + 1..at + 5].try_into().unwrap()),
                slots[i]
            );
            assert_eq!(&bytes[at + 5..at + 7], &[0xff, 0xe0]);
        }
        assert!(o.segments.iter().any(|s| s.perm.exec && !s.perm.write));
        assert!(!o.segments.iter().any(|s| s.perm.exec && s.perm.write));
    }

    /// The flags of each program header of the ELF file `b` (32 or 64 bit), by type.
    fn phdr_flags(b: &[u8]) -> Vec<(u32, u32)> {
        let rd16 = |at: usize| u16::from_le_bytes(b[at..at + 2].try_into().unwrap()) as usize;
        let rd32 = |at: usize| u32::from_le_bytes(b[at..at + 4].try_into().unwrap());
        let wide = b[4] == 2;
        let (phoff, size, n) = if wide {
            (
                u64::from_le_bytes(b[32..40].try_into().unwrap()) as usize,
                rd16(54),
                rd16(56),
            )
        } else {
            (rd32(28) as usize, rd16(42), rd16(44))
        };
        (0..n)
            .map(|i| {
                let at = phoff + size * i;
                (rd32(at), rd32(at + if wide { 4 } else { 24 }))
            })
            .collect()
    }

    #[test]
    fn every_stub_declares_a_non_executable_stack() {
        let lib = zlib();
        for bytes in [
            stub_so(&lib, &[0x2000, 0x2010, 0x2020, 0x2030]),
            stub_so64(Lp64::X86_64, &lib, &[0x2000, 0x2010, 0x2020, 0x2030]),
            stub_so64(Lp64::Aarch64, &lib, &[0x2000, 0x2010, 0x2020, 0x2030]),
        ] {
            let stack: Vec<u32> = phdr_flags(&bytes)
                .into_iter()
                .filter(|(t, _)| *t == PT_GNU_STACK)
                .map(|(_, f)| f)
                .collect();
            assert_eq!(stack, [6], "one PT_GNU_STACK, read and write, no execute");
            assert!(elf::parse(&bytes).is_ok());
        }
    }

    #[test]
    fn the_stub_hash_table_finds_every_symbol_the_way_a_loader_walks_it() {
        let lib = zlib();
        let bytes = stub_so(&lib, &[0; 4]);
        let rd = |at: usize| u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap()) as usize;
        let dynamic = bytes.len() - 56;
        let find = |tag: usize| {
            (0..7)
                .map(|i| (rd(dynamic + 8 * i), rd(dynamic + 8 * i + 4)))
                .find(|(t, _)| *t == tag)
                .map(|(_, v)| v)
                .expect("tag")
        };
        let (hash, sym, strs) = (find(4), find(6), find(5));
        let nbucket = rd(hash);
        for name in &lib.functions {
            let mut i = rd(hash + 8 + 4 * (elf_hash(name) as usize % nbucket));
            let mut found = false;
            while i != 0 {
                let at = rd(sym + 16 * i);
                let end = bytes[strs + at..].iter().position(|b| *b == 0).unwrap();
                if &bytes[strs + at..strs + at + end] == name.as_bytes() {
                    found = true;
                    break;
                }
                i = rd(hash + 8 + 4 * nbucket + 4 * i);
            }
            assert!(found, "{name}");
        }
    }

    #[test]
    fn the_vdso_bytes_equal_the_runtimes() {
        let c = std::fs::read_to_string(runtime().join("guests/linux/vdso_i386.c")).unwrap();
        let body = &c[c.find("code[LX_I386_VDSO_BYTES] = {").unwrap()..];
        let body = &body[..body.find("};").unwrap()];
        let mut bytes = Vec::new();
        for line in body.lines().skip(1) {
            let line = line.split("/*").next().unwrap_or("");
            for t in line.split(',') {
                if let Some(h) = t.trim().strip_prefix("0x") {
                    bytes.push(u8::from_str_radix(h, 16).unwrap());
                }
            }
        }
        assert_eq!(bytes, VDSO_CODE);
    }

    #[test]
    fn the_x86_64_vdso_bytes_equal_the_runtimes() {
        let c = std::fs::read_to_string(runtime().join("guests/linux/vdso_x64.c")).unwrap();
        let body = &c[c.find("image[] = {").unwrap()..];
        let body = &body[..body.find("};").unwrap()];
        let mut bytes = Vec::new();
        for line in body.lines().skip(1) {
            for t in line.split(',') {
                if let Some(h) = t.trim().strip_prefix("0x") {
                    bytes.push(u8::from_str_radix(h, 16).unwrap());
                }
            }
        }
        assert_eq!(bytes, vdso_so_x64());
    }

    #[test]
    fn every_wrapped_library_can_reach_the_guests_errno() {
        let text = "libz.so.1: 1 wrapped\n  adler32\n";
        let w = parse_manifest("z", text).expect("parses");
        assert!(
            w.guest_calls
                .contains(&("libc.so.6".to_string(), "__errno_location".to_string()))
        );
        let rt = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
        for arch in [Lp64::X86_64, Lp64::Aarch64] {
            for lib in manifests64(&rt, arch).expect("reads the tables") {
                assert!(
                    lib.guest_calls
                        .contains(&("libc.so.6".to_string(), "__errno_location".to_string())),
                    "{}",
                    lib.soname
                );
            }
        }
    }
}
