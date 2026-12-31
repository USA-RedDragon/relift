//! A program as relift sees it: where it loads, the guest-neutral
//! [`Module`] analysis reads, and the C that hands the loaded image to the
//! runtime (`runtime/guests/linux/linux.h`).

use std::collections::BTreeMap;
use std::fmt::Write as _;

use relift_guest::{Module, Pad, Root, RootKind, Section, SectionKind};
use relift_objfile::{Image, Kind, Object, SeedKind, elf, unwind};

use crate::cpu::Arch;
use crate::thunks::{self, Wrapped};

/// The page size of the guest.
pub const PAGE: u64 = 0x1000;

/// Where an aarch64 position-independent executable loads: its lowest
/// address ([`Arch::pie_base`] gives the architecture's).
pub const PIE_BASE: u64 = 0x4000_0000;

/// A symbol of a split library that stays lifted.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LiftedSym {
    /// The library's soname.
    pub soname: String,
    /// The symbol.
    pub name: String,
    /// Its guest address in the guest's copy of the library.
    pub addr: u64,
}

/// The slots of the thunk window of an i386 program: one 16-byte slot per
/// wrapped library function.
pub const THUNK_SLOTS: u64 = 8192;

/// The size the main stack gets when the file does not say.
pub const DEFAULT_STACK: u64 = 8 << 20;

/// The alignment of a library's base: what the loader gives a file whose
/// segments ask for less.
pub const LIBRARY_ALIGN: u64 = 0x1_0000;

/// What a file is to the process.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Role {
    /// The executable the kernel starts.
    Main,
    /// The program interpreter: the kernel maps it and enters it.
    Interpreter,
    /// A library the interpreter maps from the file system.
    Library,
    /// The vDSO (i386): the kernel maps it into every process; the build
    /// makes it from [`crate::thunks::vdso_so`] and lifts it with the rest.
    Vdso,
}

/// A file of the program placed at its load address.
#[derive(Clone, Debug)]
pub struct Placed {
    /// The file's name.
    pub name: String,
    /// What the file is to the process.
    pub role: Role,
    /// The guest paths the file answers to when opened.
    pub paths: Vec<String>,
    /// The file as it is on disk.
    pub file: Vec<u8>,
    /// The file's size; stays when [`spill_files`] takes `file`.
    pub file_len: usize,
    /// The alignment of the load address.
    pub align: u64,
    /// The object, moved to its load address.
    pub object: Object,
    /// The loaded bytes in one block from [`Image::base`].
    pub image: Image,
}

/// A file the program reads that is not code (the configuration of a
/// plugin directory), served to the program's reads by path.
#[derive(Clone, Debug)]
pub struct Data {
    /// The guest paths the file answers to when opened.
    pub paths: Vec<String>,
    /// The file.
    pub bytes: Vec<u8>,
    /// The file's size; stays when [`spill_files`] takes `bytes`.
    pub size: usize,
}

/// The files of a program placed: the code, and the data it reads.
#[derive(Clone, Debug)]
pub struct Program {
    /// The instruction set of the executable, which every file shares.
    pub arch: Arch,
    /// Where the vDSO page sits (i386 only): the page after the last file,
    /// inside the range the program's units cover.
    pub vdso_base: Option<u64>,
    /// Where the thunk slot window for wrapped host libraries sits (i386
    /// only): the pages after the vDSO page, [`THUNK_SLOTS`] slots.
    pub thunk_base: Option<u64>,
    /// The wrapped libraries in slot order: their tables are linked into
    /// the program, and each has a stub among the modules.
    pub wrapped: Vec<Wrapped>,
    /// The names of split libraries that stay lifted, with the guest
    /// address of each in the guest's own copy: what `tg_guest_symbol`
    /// answers for them.
    pub lifted: Vec<LiftedSym>,
    /// The stub files the guest's loader preloads (`LD_PRELOAD`), ahead of
    /// the real copies of the split libraries they override.
    pub preload: Vec<String>,
    /// The kernel's `READ_IMPLIES_EXEC` personality (i386 only): the
    /// executable asks for an executable stack.
    pub read_implies_exec: bool,
    /// The executable, the interpreter and the libraries, placed.
    pub modules: Vec<Placed>,
    /// The data files.
    pub data: Vec<Data>,
    /// The host directory that is the guest's root file system (the
    /// import's sysroot), for `rl_linux_program.root`; `None` lets the
    /// program see the host's paths as they are.
    pub root: Option<Vec<u8>>,
    /// Whether the host program links a bundled-mod table.
    pub bundled_mods: bool,
}

/// A file to place.
#[derive(Clone, Debug)]
pub struct Input {
    /// The file's name.
    pub name: String,
    /// What the file is to the process.
    pub role: Role,
    /// The guest paths the file answers to when opened.
    pub paths: Vec<String>,
    /// The file.
    pub bytes: Vec<u8>,
}

fn round_up(v: u64, to: u64) -> u64 {
    v.div_ceil(to) * to
}

/// Places the files of a program: the executable (the first input) where
/// it is linked or at [`PIE_BASE`], then the others one after another from
/// the end of the executable, each aligned to [`LIBRARY_ALIGN`] or its
/// segments' alignment. The layout depends on the files and their order
/// only, so lifted code and the run agree on every address.
///
/// # Errors
///
/// A file is not aarch64 or i386 code, or not the executable's, has nothing to load, loads where the guest
/// has no memory, cannot fit in host memory, or is a fixed-address
/// file placed after the executable; or the executable is dynamically
/// linked and no other file was given.
pub fn place(inputs: Vec<Input>, data: Vec<Data>) -> Result<Program, String> {
    place_with(inputs, data, &[])
}

/// [`place`] for a program that links the wrapped libraries `wrapped` (in
/// slot order): an i386 program gets its vDSO page and thunk slot window
/// right after the executable, then the other files, then one stub shared
/// object per wrapped library ([`crate::thunks::stub_so`]) whose functions
/// jump to the library's slots.
///
/// # Errors
///
/// As [`place`]; or wrapped libraries for a program that is not i386, or
/// more functions than the window has slots.
pub fn place_with(
    inputs: Vec<Input>,
    data: Vec<Data>,
    wrapped: &[Wrapped],
) -> Result<Program, String> {
    let mut out: Vec<Placed> = Vec::new();
    let mut cursor = 0;
    let count = inputs.len();
    let mut arch = None;
    let mut windows: Option<u64> = None;
    let mut queue: std::collections::VecDeque<Input> = inputs.into();
    while let Some(input) = queue.pop_front() {
        let name = input.name.clone();
        let mut object = elf::parse(&input.bytes).map_err(|e| format!("{name}: {e}"))?;
        let this = Arch::of(object.machine).ok_or_else(|| {
            format!(
                "{name}: not an aarch64 or i386 program ({:?})",
                object.machine
            )
        })?;
        if matches!(this, Arch::Riscv64 | Arch::Riscv32)
            && (object.flags != 0 || object.kind != Kind::Fixed || object.interpreter.is_some())
        {
            return Err(format!(
                "{name}: RISC-V currently requires a fixed-address {}IM soft-float executable",
                this.name()
            ));
        }
        if object.machine.is_mips() {
            crate::mips::validate_executable(&object).map_err(|e| format!("{name}: {e}"))?;
        }
        let arch = *arch.get_or_insert(this);
        if this != arch {
            return Err(format!(
                "{name}: an {} file in an {} program",
                this.name(),
                arch.name()
            ));
        }
        if out.is_empty()
            && count == 1
            && (object.interpreter.is_some()
                || object
                    .dynamic
                    .as_ref()
                    .is_some_and(|d| !d.needed.is_empty()))
        {
            return Err(format!(
                "{name}: a dynamically linked program needs its interpreter and libraries; import it with --sysroot"
            ));
        }
        let low = object
            .low()
            .ok_or_else(|| format!("{name}: no loadable segment"))?;
        let align = object
            .segments
            .iter()
            .map(|s| s.align)
            .max()
            .unwrap_or(1)
            .clamp(LIBRARY_ALIGN, 1 << 21);
        let want = if out.is_empty() {
            (object.kind == Kind::Relocatable).then_some(arch.pie_base())
        } else {
            if object.kind != Kind::Relocatable {
                return Err(format!(
                    "{name}: linked for fixed addresses, but loaded after the executable"
                ));
            }
            Some(round_up(cursor, align))
        };
        if let Some(base) = want {
            object
                .rebase(base.wrapping_sub(low & !(align - 1)))
                .map_err(|e| format!("{name}: {e}"))?;
        }
        let high = object.high().unwrap_or(0);
        if high > arch.address_limit() {
            return Err(format!(
                "{name}: loads up to {high:#x}, past the guest's address space ({:#x})",
                arch.address_limit()
            ));
        }
        cursor = high + LIBRARY_ALIGN;
        if out.is_empty() && arch == Arch::I386 {
            let thunk = round_up(cursor.max(PAGE), PAGE);
            cursor = thunk + THUNK_SLOTS * thunks::SLOT_BYTES + LIBRARY_ALIGN;
            windows = Some(thunk);
            queue.push_front(Input {
                name: thunks::VDSO_SONAME.into(),
                role: Role::Vdso,
                paths: Vec::new(),
                bytes: thunks::vdso_so(),
            });
            let mut index = 0;
            for lib in wrapped {
                let slots: Vec<u32> = (0..lib.functions.len())
                    .map(|i| u32::try_from(thunks::slot_address(thunk, index + i)).unwrap_or(0))
                    .collect();
                index += lib.functions.len();
                let stub = lib.stub_soname();
                queue.push_back(Input {
                    name: stub.clone(),
                    role: Role::Library,
                    paths: thunks::stub_paths(&stub),
                    bytes: thunks::stub_so(lib, &slots),
                });
            }
            if index as u64 > THUNK_SLOTS {
                return Err(format!(
                    "the wrapped libraries have {index} functions; the thunk window has {THUNK_SLOTS} slots"
                ));
            }
        }
        if out.is_empty() && arch != Arch::I386 && !wrapped.is_empty() {
            let lp64 = if arch == Arch::X64 {
                thunks::Lp64::X86_64
            } else {
                thunks::Lp64::Aarch64
            };
            let thunk = round_up(cursor.max(PAGE), PAGE);
            cursor = thunk + THUNK_SLOTS * thunks::SLOT_BYTES + LIBRARY_ALIGN;
            windows = Some(thunk);
            let mut index = 0;
            for lib in wrapped {
                let slots: Vec<u64> = (0..lib.functions.len())
                    .map(|i| thunks::slot_address(thunk, index + i))
                    .collect();
                index += lib.functions.len();
                let stub = lib.stub_soname();
                queue.push_back(Input {
                    name: stub.clone(),
                    role: Role::Library,
                    paths: thunks::stub_paths64(&stub),
                    bytes: thunks::stub_so64(lp64, lib, &slots),
                });
            }
            if index as u64 > THUNK_SLOTS {
                return Err(format!(
                    "the wrapped libraries have {index} functions; the thunk window has {THUNK_SLOTS} slots"
                ));
            }
        }
        if out.is_empty() && arch == Arch::X64 {
            queue.push_front(Input {
                name: thunks::VDSO_X64_SONAME.into(),
                role: Role::Vdso,
                paths: Vec::new(),
                bytes: thunks::vdso_so_x64(),
            });
        }
        let image = object.image(u64::MAX).map_err(|e| format!("{name}: {e}"))?;
        out.push(Placed {
            name: input.name,
            role: input.role,
            paths: input.paths,
            file_len: input.bytes.len(),
            file: input.bytes,
            align,
            object,
            image,
        });
    }
    let arch = arch.ok_or("no program to place")?;
    let mut lifted = Vec::new();
    let mut preload = Vec::new();
    for lib in wrapped.iter().filter(|l| l.split()) {
        let real = out.iter().find(|m| m.name == lib.soname).ok_or_else(|| {
            format!(
                "{}: the guest's own copy is not among the files",
                lib.soname
            )
        })?;
        for name in &lib.lifted {
            let sym = real
                .object
                .exports()
                .find(|e| &e.name == name)
                .ok_or_else(|| {
                    format!("{}: the guest's copy does not export {name}", lib.soname)
                })?;
            lifted.push(LiftedSym {
                soname: lib.soname.clone(),
                name: name.clone(),
                addr: sym.value,
            });
        }
        preload.push(thunks::stub_paths(&lib.stub_soname()).remove(0));
    }
    for (soname, name) in wrapped.iter().flat_map(|l| &l.guest_calls) {
        let Some(m) = out.iter().find(|m| &m.name == soname) else {
            continue;
        };
        if lifted
            .iter()
            .any(|l| &l.soname == soname && &l.name == name)
        {
            continue;
        }
        if let Some(sym) = m.object.exports().find(|e| &e.name == name) {
            lifted.push(LiftedSym {
                soname: soname.clone(),
                name: name.clone(),
                addr: sym.value,
            });
        }
    }
    let thunk_base = windows;
    let vdso = out.iter().find(|m| m.role == Role::Vdso);
    let vdso_base = match arch {
        Arch::X64 => vdso.map(|m| m.image.base),
        _ => vdso
            .and_then(|m| m.object.exports().find(|e| e.name == "__kernel_vsyscall"))
            .map(|e| e.value),
    };
    let read_implies_exec = arch == Arch::I386
        && out
            .first()
            .is_some_and(|m| implies_exec(arch, m.object.gnu_stack));
    Ok(Program {
        arch,
        vdso_base,
        thunk_base,
        wrapped: wrapped.to_vec(),
        lifted,
        preload,
        read_implies_exec,
        modules: out,
        data,
        root: None,
        bundled_mods: false,
    })
}

/// The kernel's `elf_read_implies_exec`: an i386 executable gets
/// `READ_IMPLIES_EXEC` when its `PT_GNU_STACK` header asks for an executable
/// stack or when it has no such header (an old toolchain's output).
pub fn implies_exec(arch: Arch, gnu_stack: Option<bool>) -> bool {
    arch == Arch::I386 && gnu_stack.unwrap_or(true)
}

/// The analysis view of `p`: its sections and the entries its symbols,
/// unwind table and relocations name.
pub fn module(p: &Placed) -> Module {
    module_with(p, p.image.bytes.clone())
}

/// [`module`] with `image` for the module's bytes, `p`'s own image bytes.
pub fn module_with(p: &Placed, image: Vec<u8>) -> Module {
    let o = &p.object;
    let mut sections = Vec::new();
    let code: Vec<(u64, u64)> = if o.sections.is_empty() {
        o.segments
            .iter()
            .filter(|s| s.perm.exec)
            .map(|s| (s.addr, s.mem_size))
            .collect()
    } else {
        o.sections
            .iter()
            .filter(|s| s.exec)
            .map(|s| (s.addr, s.size))
            .collect()
    };
    for (addr, size) in code {
        sections.push(Section {
            addr,
            size,
            kind: SectionKind::Code,
        });
    }
    for s in o.segments.iter().filter(|s| !s.perm.exec) {
        sections.push(Section {
            addr: s.addr,
            size: s.mem_size,
            kind: if s.perm.write {
                SectionKind::Data
            } else {
                SectionKind::ReadOnly
            },
        });
    }
    let mut roots: Vec<_> = o
        .seeds()
        .into_iter()
        .map(|s| Root {
            addr: s.addr,
            kind: match s.kind {
                SeedKind::Entry => RootKind::Entry,
                SeedKind::Symbol => RootKind::Symbol,
                SeedKind::Unwind => RootKind::Unwind,
                SeedKind::Table => RootKind::Table,
                SeedKind::Relocation | SeedKind::Initializer | SeedKind::Pointer => {
                    RootKind::Pointer
                }
            },
            name: s.name,
        })
        .collect();
    if o.machine == relift_objfile::Machine::X86_64 {
        relative_cases(o, &mut roots);
    } else if o.machine == relift_objfile::Machine::X86 {
        got_cases(o, &mut roots);
    }
    let arm_pads = arm_exidx(o, p.image.base, &image, &mut roots);
    let pads = o
        .unwind
        .and_then(|(hdr, _)| usize::try_from(hdr.checked_sub(p.image.base)?).ok())
        .map(|hdr| {
            unwind::landing_pads(
                &image,
                hdr,
                p.image.base,
                p.object.unwind_format(p.image.base),
            )
        })
        .unwrap_or_default()
        .into_iter()
        .chain(arm_pads)
        .map(|l| Pad {
            site: l.site,
            len: l.len,
            addr: l.addr,
        })
        .collect();
    Module {
        name: p.name.clone(),
        base: p.image.base,
        image,
        sections,
        roots,
        pads,
        entry_regs: Default::default(),
    }
}

/// The function starts of a 32-bit Arm file's EHABI index (`.ARM.exidx`)
/// as roots, and the landing pads of its `.ARM.extab` entries: Arm C++
/// unwinds through these, not `.eh_frame`.
fn arm_exidx(
    o: &Object,
    base: u64,
    image: &[u8],
    roots: &mut Vec<Root>,
) -> Vec<unwind::LandingPad> {
    if o.machine != relift_objfile::Machine::Arm {
        return Vec::new();
    }
    let Some(s) = o.sections.iter().find(|s| s.name == ".ARM.exidx") else {
        return Vec::new();
    };
    let (Some(at), Ok(size)) = (
        s.addr
            .checked_sub(base)
            .and_then(|a| usize::try_from(a).ok()),
        usize::try_from(s.size),
    ) else {
        return Vec::new();
    };
    let (fns, pads) = unwind::arm_exidx(image, at, size, base);
    roots.extend(fns.into_iter().filter(|&a| o.is_code(a)).map(|addr| Root {
        addr,
        kind: RootKind::Unwind,
        name: None,
    }));
    pads
}

/// Seed GCC relative switch cases even when several paths feed the index.
/// Keep the indirect jump: these are possible entries, not a proven bound.
fn relative_cases(o: &Object, roots: &mut Vec<Root>) {
    let mut tables = BTreeMap::new();
    for s in o.segments.iter().filter(|s| s.perm.exec) {
        for (i, w) in s.data.windows(7).enumerate() {
            if !matches!(w[0], 0x48 | 0x4c) || w[1] != 0x8d || w[2] & 0xc7 != 5 {
                continue;
            }
            let base = (w[2] >> 3) & 7;
            let pc = s.addr + i as u64;
            let disp = i32::from_le_bytes([w[3], w[4], w[5], w[6]]);
            let table = (pc + 7).wrapping_add_signed(i64::from(disp));
            let entry = tables.entry(table).or_insert(None);
            // A LEA into r8-r15 marks the end of the preceding table too.
            // The dispatch pattern below only matches low registers.
            if w[0] == 0x4c {
                continue;
            }
            if s.data[i + 7..].windows(9).take(25).any(|op| {
                let delta = (op[2] >> 3) & 7;
                op[..2] == [0x48, 0x63]
                    && op[2] & 0xc7 == 4
                    && op[3] & 0xc7 == (0x80 | base)
                    && op[4..6] == [0x48, 1]
                    && op[7] == 0xff
                    && [(base, delta), (delta, base)].iter().any(|&(dst, src)| {
                        op[6] == (0xc0 | (src << 3) | dst) && op[8] == (0xe0 | dst)
                    })
            }) {
                *entry = Some(pc);
            }
        }
    }
    let mut targets = std::collections::BTreeSet::new();
    for (&table, &site) in &tables {
        let Some(pc) = site else { continue };
        let mut cases = Vec::new();
        for j in 0..4096 {
            let at = table.wrapping_add(4 * j);
            if j != 0 && tables.contains_key(&at) {
                break;
            }
            let Some(&[a, b, c, d]) = o.read(at, 4) else {
                break;
            };
            let target = table.wrapping_add_signed(i64::from(i32::from_le_bytes([a, b, c, d])));
            if target.abs_diff(pc) > 65536 || !o.is_code(target) {
                break;
            }
            cases.push(target);
        }
        if cases.len() >= 2 {
            targets.extend(cases);
        }
    }
    roots.extend(targets.into_iter().map(|addr| Root {
        addr,
        kind: RootKind::Pointer,
        name: None,
    }));
}

/// An i386 PIC load of a signed word followed by addition of the GOT base.
/// Return the address, and whether the destination is jumped to directly.
fn got_load(bytes: &[u8], got: u64) -> Option<(u64, bool)> {
    let &[0x8b, mode, sib, a, b, c, d, 0x01, add, ..] = bytes else {
        return None;
    };
    let dest = (mode >> 3) & 7;
    let base = sib & 7;
    let index = (sib >> 3) & 7;
    if mode & 0xc7 != 0x84
        || sib >> 6 != 2
        || index == 4
        || index == base
        || base == dest
        || add != (0xc0 | (base << 3) | dest)
    {
        return None;
    }
    let at = got.checked_add_signed(i64::from(i32::from_le_bytes([a, b, c, d])))?;
    Some((at, bytes.get(9..11) == Some(&[0xff, 0xe0 | dest])))
}

/// A call between a guard and an indexed jump can obscure both the index
/// and the GOT register. Seed possible destinations, never a closed table:
/// neither the register values nor an index bound follow from these bytes.
/// Require an adjacent independently referenced table and decoded starts
/// inside the same sized function for the entire read-only interval.
fn got_cases(o: &Object, roots: &mut Vec<Root>) {
    use relift_guest::Frontend;
    use relift_ir::{Flow, Next};
    use std::collections::BTreeSet;

    let mut bases = o
        .symbols
        .iter()
        .filter(|s| s.defined && s.name == "_GLOBAL_OFFSET_TABLE_")
        .map(|s| s.value);
    let Some(got) = bases.next() else { return };
    if bases.any(|at| at != got) {
        return;
    }
    let mut targets = BTreeSet::new();
    let fe = crate::lift::frontend_i386();
    for sym in o.symbols.iter().filter(|s| {
        s.defined
            && s.kind == relift_objfile::SymbolKind::Function
            && (11..=65536).contains(&s.size)
    }) {
        if !o.is_code(sym.value) || sym.value.checked_add(sym.size).is_none() {
            continue;
        }
        let Some(bytes) = o.read(sym.value, sym.size as usize) else {
            continue;
        };
        if !bytes
            .windows(11)
            .any(|w| got_load(w, got).is_some_and(|(_, jump)| jump))
        {
            continue;
        }
        let mut tables = BTreeMap::new();
        let mut starts = BTreeSet::new();
        let mut after_call = false;
        let mut offset = 0;
        while offset < bytes.len() {
            let pc = sym.value + offset as u64;
            let tail = &bytes[offset..];
            let Ok(block) = fe.lift(tail, pc) else { break };
            if block.len == 0 || block.len as usize > tail.len() {
                break;
            }
            starts.insert(pc);
            if let Some((at, jump)) = got_load(tail, got) {
                *tables.entry(at).or_insert(false) |= jump && after_call;
            }
            offset += block.len as usize;
            if matches!(block.exit.flow, Flow::Call { .. }) {
                after_call = true;
            } else if block.exit.next != Next::Const(sym.value + offset as u64) {
                after_call = false;
            }
        }
        for ((&start, &crossed), &end) in tables.iter().zip(tables.keys().skip(1)) {
            let size = end - start;
            if !crossed
                || !start.is_multiple_of(4)
                || !(8..=16384).contains(&size)
                || !size.is_multiple_of(4)
                || !o.segment_at(start).is_some_and(|s| {
                    s.perm.read && !s.perm.exec && !s.perm.write && s.contains(end)
                })
            {
                continue;
            }
            let Some(data) = o.read(start, size as usize) else {
                continue;
            };
            let cases: Option<Vec<_>> = data
                .as_chunks::<4>()
                .0
                .iter()
                .map(|&word| {
                    let delta = i32::from_le_bytes(word);
                    let target = got.checked_add_signed(i64::from(delta))?;
                    (starts.contains(&target) && o.is_code(target)).then_some(target)
                })
                .collect();
            if let Some(cases) = cases {
                targets.extend(cases);
            }
        }
    }
    roots.extend(targets.into_iter().map(|addr| Root {
        addr,
        kind: RootKind::Computed,
        name: None,
    }));
}

/// The C identifier of the lifted function at `addr`: its address, which
/// is unique where symbol names are not (local symbols, aliases).
pub fn host_name(addr: u64) -> String {
    format!("linux_{addr:08x}")
}

/// One file of the program description: its name in the C directory and
/// its bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProgramFile {
    /// The file name, relative to the C directory.
    pub name: String,
    /// The contents.
    pub bytes: Vec<u8>,
}

/// The files that describe the program `modules` to the runtime and hold
/// its files: per module `module<N>.bin` and `module<N>.c`, and
/// `program.c`, which lists the lifted units `units` (C symbols of
/// `const rl_unit`), the guest path of the executable and `image_id`;
/// `trampoline` says the units were emitted in trampoline mode and
/// `code_maps` lists the cold copies' maps.
pub fn program_files(
    program: &Program,
    cpu: crate::cpu::GuestCpu,
    exec_path: impl AsRef<[u8]>,
    (units, code_maps): (&[String], &[String]),
    image_id: [u8; 32],
    trampoline: bool,
) -> Vec<ProgramFile> {
    let mut out = Vec::new();
    let files = program
        .modules
        .iter()
        .map(|m| &m.file)
        .chain(program.data.iter().map(|d| &d.bytes));
    for (i, bytes) in files.enumerate() {
        // A file taken by `spill_files` is already out.
        if bytes.is_empty() && file_size(program, i) > 0 {
            continue;
        }
        out.extend(file_pair(i, bytes));
    }
    out.push(ProgramFile {
        name: "program.c".into(),
        bytes: program_c(
            program,
            cpu,
            exec_path,
            (units, code_maps),
            image_id,
            trampoline,
        )
        .into_bytes(),
    });
    out
}

fn file_size(program: &Program, i: usize) -> usize {
    match program.modules.get(i) {
        Some(m) => m.file_len,
        None => program.data[i - program.modules.len()].size,
    }
}

/// `module<i>.bin`, the file `bytes`, and `module<i>.c`, which embeds it.
fn file_pair(i: usize, bytes: &[u8]) -> [ProgramFile; 2] {
    [
        ProgramFile {
            name: format!("module{i}.bin"),
            bytes: bytes.to_vec(),
        },
        ProgramFile {
            name: format!("module{i}.c"),
            bytes: relift_guest::blob::blob_c(
                &format!("rl_linux_file_{i}"),
                &format!("c/module{i}.bin"),
                bytes,
            )
            .into_bytes(),
        },
    ]
}

/// Hands `put` the `module<N>.bin` and `module<N>.c` of each file of the
/// program, one at a time, and drops the file's bytes from `program`: the
/// build keeps no copy of its inputs while it lifts, and [`program_files`]
/// then leaves those files out. Sizes stay in the program.
///
/// # Errors
///
/// `put` failed.
pub fn spill_files<E>(
    program: &mut Program,
    mut put: impl FnMut(ProgramFile) -> Result<(), E>,
) -> Result<(), E> {
    let n = program.modules.len();
    for i in 0..n + program.data.len() {
        let bytes = if i < n {
            std::mem::take(&mut program.modules[i].file)
        } else {
            std::mem::take(&mut program.data[i - n].bytes)
        };
        for f in file_pair(i, &bytes) {
            put(f)?;
        }
    }
    Ok(())
}

fn perm_c(s: &relift_objfile::Segment) -> &'static str {
    match (s.perm.write, s.perm.exec) {
        (true, true) => "RL_LINUX_RWX",
        (true, false) => "RL_LINUX_RW",
        (false, true) => "RL_LINUX_RX",
        (false, false) => "RL_LINUX_R",
    }
}

use relift_guest::c_string;

fn role_c(r: Role) -> &'static str {
    match r {
        Role::Main => "RL_LINUX_MAIN",
        Role::Interpreter => "RL_LINUX_INTERPRETER",
        Role::Library => "RL_LINUX_LIBRARY",
        Role::Vdso => "RL_LINUX_VDSO",
    }
}

fn c_path(bytes: &[u8]) -> String {
    if let Ok(text) = std::str::from_utf8(bytes) {
        return c_string(text);
    }
    let mut text = String::from("\"");
    for &byte in bytes {
        let _ = write!(text, "\\{byte:03o}");
    }
    text.push('"');
    text
}

/// `program.c`: per module its segments, paths, entry, program headers and
/// file, then the stack size, the units and `main`.
pub fn program_c(
    program: &Program,
    cpu: crate::cpu::GuestCpu,
    exec_path: impl AsRef<[u8]>,
    (units, code_maps): (&[String], &[String]),
    image_id: [u8; 32],
    trampoline: bool,
) -> String {
    let dual = units.len() > 1 && units[0] == "rl_unit_native";
    let mut t = String::from(
        "#include <stdint.h>\n#include <relift/finish.h>\n#include \"linux.h\"\n#include \"core.h\"\nvoid rl_rtcode_program(void);\n",
    );
    if program.bundled_mods {
        t.push_str("#include <relift/mods.h>\nextern const rl_mods RL_MODS_BUNDLED;\n");
    }
    if trampoline {
        t.push_str(match program.arch {
            Arch::Aarch64 => "#include \"arm64.h\"\n",
            Arch::I386 => "#include \"x86.h\"\n",
            Arch::X64 => "#include \"x64.h\"\n",
            Arch::Ppc => "#include \"ppc.h\"\n",
            Arch::Arm => "#include \"abi_arm.h\"\n",
            Arch::Riscv64 | Arch::Riscv32 => "#include \"abi_riscv.h\"\n",
            Arch::MipsO32 | Arch::MipsO32El => "#include \"abi_mips.h\"\n",
            Arch::MipsN32 | Arch::MipsN32El | Arch::MipsN64 | Arch::MipsN64El => {
                "#include \"abi_mips64.h\"\n"
            }
        });
    }
    if !program.wrapped.is_empty() {
        if program.arch == Arch::I386 {
            t.push_str("typedef struct tg_lib tg_lib;\n");
        }
        for w in &program.wrapped {
            if program.arch == Arch::I386 {
                let _ = writeln!(t, "extern const tg_lib tg_lib_{};", w.name);
            } else {
                let _ = writeln!(t, "extern const struct tg64_lib tg_lib_{};", w.name);
            }
        }
        t.push_str("static const void *const thunk_libs[] = {");
        for w in &program.wrapped {
            let _ = write!(t, " &tg_lib_{},", w.name);
        }
        t.push_str(" };\n");
    }
    if !program.lifted.is_empty() {
        t.push_str("static const rl_linux_sym lifted_syms[] = {\n");
        for s in &program.lifted {
            let _ = writeln!(
                t,
                "    {{ {}, {}, UINT64_C({:#x}) }},",
                c_string(&s.soname),
                c_string(&s.name),
                s.addr
            );
        }
        t.push_str("};\n");
    }
    if dual {
        t.push_str("#include <stdlib.h>\n#include <string.h>\n");
    }
    for u in units {
        let _ = writeln!(t, "extern const rl_unit {u};");
    }
    for m in code_maps {
        let _ = writeln!(t, "extern const rl_code_map {m};");
    }
    t.push_str("static const rl_code_map *const code_maps[] = {");
    for m in code_maps {
        let _ = write!(t, " &{m},");
    }
    if code_maps.is_empty() {
        t.push_str(" 0");
    }
    t.push_str(" };\n");
    t.push_str("static const rl_unit *const static_units[] = {");
    for u in units {
        let _ = write!(t, " &{u},");
    }
    if units.is_empty() {
        t.push_str(" 0");
    }
    t.push_str(" };\n");
    let modules = &program.modules;
    for (i, p) in modules.iter().enumerate() {
        let o = &p.object;
        let _ = writeln!(t, "extern const uint8_t rl_linux_file_{i}[];");
        let _ = writeln!(t, "static const rl_linux_segment segments_{i}[] = {{");
        for s in &o.segments {
            let _ = writeln!(
                t,
                "    {{ UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#x}), {} }},",
                s.addr,
                s.mem_size,
                s.offset,
                s.data.len(),
                perm_c(s)
            );
        }
        let _ = writeln!(t, "}};");
        let _ = write!(t, "static const char *const paths_{i}[] = {{");
        for path in &p.paths {
            let _ = write!(t, " {},", c_string(path));
        }
        if p.paths.is_empty() {
            t.push_str(" 0");
        }
        t.push_str(" };\n");
    }
    for (k, d) in program.data.iter().enumerate() {
        let i = modules.len() + k;
        let _ = writeln!(t, "extern const uint8_t rl_linux_file_{i}[];");
        let _ = write!(t, "static const char *const paths_{i}[] = {{");
        for path in &d.paths {
            let _ = write!(t, " {},", c_string(path));
        }
        t.push_str(" };\n");
    }
    t.push_str("static const rl_linux_module modules[] = {\n");
    for (i, p) in modules.iter().enumerate() {
        let o = &p.object;
        let ph = o
            .program_headers
            .map_or((0, 0, 0), |h| (h.addr, h.count, h.entry_size));
        let _ = writeln!(
            t,
            "    {{ .name = {}, .role = {}, .paths = paths_{i}, .path_count = {}u, .file = rl_linux_file_{i}, .file_size = UINT64_C({:#x}), .segments = segments_{i}, .segment_count = {}u, .base = UINT64_C({:#x}), .span = UINT64_C({:#x}), .align = UINT64_C({:#x}), .entry = UINT64_C({:#x}), .phdr = UINT64_C({:#x}), .phent = {}u, .phnum = {}u, .bti = {} }},",
            c_string(&p.name),
            role_c(p.role),
            p.paths.len(),
            p.file_len,
            o.segments.len(),
            o.low().unwrap_or(0) & !(PAGE - 1),
            o.high().unwrap_or(0).div_ceil(PAGE) * PAGE - (o.low().unwrap_or(0) & !(PAGE - 1)),
            p.align,
            o.entry,
            ph.0,
            ph.2,
            ph.1,
            u8::from(o.bti),
        );
    }
    for (k, d) in program.data.iter().enumerate() {
        let i = modules.len() + k;
        let _ = writeln!(
            t,
            "    {{ .name = \"data\", .role = RL_LINUX_DATA, .paths = paths_{i}, .path_count = {}u, .file = rl_linux_file_{i}, .file_size = UINT64_C({:#x}) }},",
            d.paths.len(),
            d.size,
        );
    }
    let stack = match modules.first().map_or(0, |m| m.object.stack_size) {
        0 => DEFAULT_STACK,
        n => n,
    };
    let id: Vec<String> = image_id.iter().map(|b| format!("0x{b:02x}")).collect();
    let low = modules
        .iter()
        .filter_map(|m| m.object.low())
        .min()
        .unwrap_or(0);
    let high = modules
        .iter()
        .filter_map(|m| m.object.high())
        .max()
        .unwrap_or(0);
    let run = if dual {
        r#"    rl_linux_program selected = rl_program;
    const char *mode = getenv("RELIFT_CPU_EXEC");
    if (mode && strcmp(mode, "native") == 0) {
        selected.unit_count = 1;
        selected.code_map_count = 0;
    } else {
        ++selected.units;
        --selected.unit_count;
    }
    return rl_finish_main(rl_linux_main(&selected, argc, argv));"#
    } else {
        "    return rl_finish_main(rl_linux_main(&rl_program, argc, argv));"
    };
    let vdso = program.vdso_base.unwrap_or(0);
    let thunk = program.thunk_base.unwrap_or(0);
    let high = if vdso == 0 && thunk == 0 {
        high
    } else {
        high.max(thunk + THUNK_SLOTS * 16)
    };
    let _ = write!(
        t,
        "}};\nstatic const uint8_t image_id[32] = {{ {} }};\nconst rl_linux_program rl_program = {{\n    .name = {},\n    .exec_path = {},\n    .modules = modules,\n    .module_count = {}u,\n    .code_lo = UINT64_C({:#x}),\n    .code_hi = UINT64_C({:#x}),\n    .stack_size = UINT64_C({:#x}),\n    .hwcap = UINT64_C({:#x}),\n    .hwcap2 = UINT64_C({:#x}),\n    .units = static_units,\n    .unit_count = {}u,\n    .image_id = image_id,\n    .code_maps = code_maps,\n    .code_map_count = {}u,\n    .root = {},\n    .vdso_base = UINT64_C({:#x}),\n    .thunk_base = UINT64_C({:#x}),\n    .thunk_slots = {}u,\n{}{}    .read_implies_exec = {},\n}};\nRL_TEXT_BOUNDS_DEFINE()\nint main(int argc, char **argv)\n{{\n{}{}{run}\n}}\n",
        id.join(", "),
        c_string(modules.first().map_or("program", |m| m.name.as_str())),
        c_path(exec_path.as_ref()),
        modules.len() + program.data.len(),
        low & !(PAGE - 1),
        high.div_ceil(PAGE) * PAGE,
        stack,
        program.arch.hwcap(cpu),
        if program.arch == Arch::Aarch64 {
            cpu.hwcap2()
        } else {
            0
        },
        units.len(),
        code_maps.len(),
        program
            .root
            .as_deref()
            .map_or_else(|| "NULL".to_string(), c_path),
        vdso,
        thunk,
        if thunk == 0 { 0 } else { THUNK_SLOTS },
        if program.lifted.is_empty() {
            String::new()
        } else {
            format!(
                "    .syms = lifted_syms,\n    .sym_count = {}u,\n",
                program.lifted.len()
            )
        } + &if program.preload.is_empty() {
            String::new()
        } else {
            format!("    .preload = {},\n", c_string(&program.preload.join(" ")))
        },
        if program.wrapped.is_empty() {
            String::new()
        } else {
            format!(
                "    .thunk_libs = thunk_libs,\n    .thunk_lib_count = {}u,\n",
                program.wrapped.len()
            )
        },
        u8::from(program.read_implies_exec),
        match (trampoline, program.arch) {
            (false, Arch::Aarch64) => "    rl_rtcode_program();\n",
            (
                false,
                Arch::I386
                | Arch::X64
                | Arch::Ppc
                | Arch::Arm
                | Arch::Riscv64
                | Arch::Riscv32
                | Arch::MipsO32
                | Arch::MipsO32El
                | Arch::MipsN32
                | Arch::MipsN32El
                | Arch::MipsN64
                | Arch::MipsN64El,
            ) => "",
            (true, Arch::Aarch64) => {
                "    rl_arm64_set_trampoline(1);\n    rl_rtcode_program();\n"
            }
            (true, Arch::I386) => "    rl_x86_set_trampoline(1);\n",
            (true, Arch::X64) => "    rl_x64_set_trampoline(1);\n",
            (true, Arch::Ppc) => "    rl_ppc_set_trampoline(1);\n",
            (true, Arch::Arm) => "    rl_lx_arm_set_trampoline(1);\n",
            (true, Arch::Riscv64 | Arch::Riscv32) => "    rl_riscv_set_trampoline();\n",
            (
                true,
                Arch::MipsO32
                | Arch::MipsO32El
                | Arch::MipsN32
                | Arch::MipsN32El
                | Arch::MipsN64
                | Arch::MipsN64El,
            ) => "    rl_mips_set_trampoline();\n",
        },
        if program.bundled_mods {
            "    if (rl_mods_choose(&RL_MODS_BUNDLED, NULL) != 0) return 1;\n"
        } else {
            ""
        },
    );
    t
}

/// Per module of `placed` (in the order the loader searches them), each
/// loader-filled slot (a global offset table or procedure linkage word)
/// with the function the loader binds it to when its symbol is defined in
/// the program: the first definition in search order. A function defined
/// by an indirect-function resolver is left out (the loader binds what the
/// resolver returns, which is not known before the run).
pub fn bound_slots(placed: &[Placed]) -> Vec<BTreeMap<u64, u64>> {
    let mut defs: BTreeMap<&str, u64> = BTreeMap::new();
    for p in placed {
        for s in p.object.exports() {
            if s.kind == relift_objfile::SymbolKind::Function && p.object.is_code(s.value) {
                defs.entry(s.name.as_str()).or_insert(s.value);
            }
        }
    }
    placed
        .iter()
        .map(|p| {
            p.object
                .relocations
                .iter()
                .filter(|r| {
                    matches!(
                        r.kind,
                        relift_objfile::RelocKind::JumpSlot | relift_objfile::RelocKind::GlobalData
                    )
                })
                .filter_map(|r| {
                    let name = &p.object.relocation_symbol(r)?.name;
                    Some((r.offset, *defs.get(name.as_str())?))
                })
                .collect()
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const TINY32: &[u8] = include_bytes!("../../../../core/objfile/tests/fixtures/elf32/tiny32");
    const TINY64: &[u8] = include_bytes!("../../../../core/objfile/tests/fixtures/elf64x/tiny64");
    const DYN32: &[u8] = include_bytes!("../../../../core/objfile/tests/fixtures/elf32/dyn32");

    fn input(name: &str, role: Role, bytes: &[u8]) -> Input {
        Input {
            name: name.into(),
            role,
            paths: vec![format!("/{name}")],
            bytes: bytes.to_vec(),
        }
    }

    #[test]
    fn read_implies_exec_follows_the_gnu_stack_header_on_i386_only() {
        assert!(implies_exec(Arch::I386, None));
        assert!(implies_exec(Arch::I386, Some(true)));
        assert!(!implies_exec(Arch::I386, Some(false)));
        assert!(!implies_exec(Arch::Aarch64, None));
        assert!(!implies_exec(Arch::Aarch64, Some(true)));
    }

    #[test]
    fn a_static_i386_executable_places_a_thunk_window_and_the_vdso_module_after_it() {
        let p = place(vec![input("tiny", Role::Main, TINY32)], Vec::new()).expect("places");
        assert_eq!(p.arch, Arch::I386);
        let o = &p.modules[0].object;
        let thunk = p.thunk_base.expect("an i386 program has a thunk window");
        assert_eq!(thunk % PAGE, 0);
        assert!(thunk >= o.high().expect("loads"));
        assert!(thunk + THUNK_SLOTS * 16 <= Arch::I386.address_limit());
        let vdso = &p.modules[1];
        assert_eq!(vdso.role, Role::Vdso);
        assert_eq!(vdso.name, "linux-gate.so.1");
        assert!(vdso.object.low().expect("loads") >= thunk + THUNK_SLOTS * 16);
        let entry = p.vdso_base.expect("an i386 program has a vDSO");
        let at = (entry - vdso.image.base) as usize;
        assert_eq!(&vdso.image.bytes[at..at + 0x40], &thunks::VDSO_CODE);
        for e in [
            "__kernel_sysenter_return",
            "__kernel_sigreturn",
            "__kernel_rt_sigreturn",
        ] {
            let sym = vdso.object.exports().find(|x| x.name == e).expect(e);
            assert!(sym.value > entry && sym.value < entry + 0x40, "{e}");
        }
        assert_eq!(
            vdso.object
                .exports()
                .find(|x| x.name == "__kernel_sigreturn")
                .unwrap()
                .value,
            entry + 0x20
        );
    }

    fn got_switch() -> Placed {
        use relift_objfile::{Binding, Symbol, SymbolKind};

        let mut p = place(vec![input("tiny", Role::Main, TINY32)], Vec::new())
            .unwrap()
            .modules
            .remove(0);
        let o = &mut p.object;
        o.segments.retain(|s| s.perm.exec);
        o.segments.truncate(1);
        let code = &mut o.segments[0];
        let at = code.addr;
        code.data = vec![
            0x83, 0xff, 8, 0x74, 16, 0xe8, 54, 0, 0, 0, 0x8b, 0x8c, 0xbb, 0x80, 0xff, 0xff, 0xff,
            0x01, 0xd9, 0xff, 0xe1, 0xc3, 0x8b, 0x94, 0x83, 0xa0, 0xff, 0xff, 0xff, 0x01, 0xda,
            0xff, 0xe2,
        ];
        code.data.resize(40, 0x90);
        for _ in 0..8 {
            code.data.extend([0x31, 0xc0, 0xc3]);
        }
        code.data.push(0xc3);
        code.mem_size = code.data.len() as u64;
        let mut table = code.clone();
        table.addr += 128;
        table.perm.exec = false;
        table.perm.write = false;
        table.data = (0..9i32)
            .flat_map(|i| (40 + 3 * i - 256).to_le_bytes())
            .collect();
        table.mem_size = table.data.len() as u64;
        o.segments.push(table);
        o.sections.clear();
        o.unwind = None;
        o.entry = at;
        o.symbols = vec![
            Symbol {
                name: "switch".into(),
                kind: SymbolKind::Function,
                bind: Binding::Local,
                value: at,
                size: 65,
                defined: true,
            },
            Symbol {
                name: "_GLOBAL_OFFSET_TABLE_".into(),
                kind: SymbolKind::Other,
                bind: Binding::Local,
                value: at + 256,
                size: 0,
                defined: true,
            },
        ];
        p.image = o.image(u64::MAX).unwrap();
        p
    }

    #[test]
    fn i386_got_cases_are_entries_not_a_bound() {
        let p = got_switch();
        let at = p.object.entry;
        let cases = |p: &Placed| {
            module(p)
                .roots
                .into_iter()
                .filter(|r| r.kind == RootKind::Computed)
                .map(|r| r.addr - at)
                .collect::<Vec<_>>()
        };
        assert_eq!(cases(&p), [40, 43, 46, 49, 52, 55, 58, 61]);
        let m = module(&p);
        let a = relift_analyze::discover(&crate::lift::frontend_i386(), &m);
        let f = &a.functions[&at];
        assert!(
            relift_analyze::unresolved_transfers(f, &[])
                .iter()
                .any(|t| t.pc == at + 19)
        );
        for callee in [[0x8b, 0x7c, 0x24, 4, 0xc3], [0x89, 0x6c, 0x24, 4, 0xc3]] {
            let mut foreign = p.clone();
            let code = &mut foreign.object.segments[0];
            code.data.splice(64.., callee);
            code.mem_size = code.data.len() as u64;
            foreign.image = foreign.object.image(u64::MAX).unwrap();
            assert_eq!(cases(&foreign), cases(&p));
            let a = relift_analyze::discover(&crate::lift::frontend_i386(), &module(&foreign));
            assert!(!a.functions[&at].tables.contains_key(&(at + 19)));
        }
        let mut broken = p.clone();
        broken.object.segments[0].data[5..10].fill(0x90);
        assert!(cases(&broken).is_empty());
        let mut broken = p.clone();
        broken.object.segments[1].data[28..32].fill(0);
        assert!(cases(&broken).is_empty());
        let mut broken = p.clone();
        broken.object.segments[0].data[12] = 0xfb;
        assert!(cases(&broken).is_empty());
        let mut broken = p.clone();
        broken.object.segments[1].data[0] += 1;
        assert!(cases(&broken).is_empty());
        let mut broken = p.clone();
        broken.object.segments[1].perm.write = true;
        assert!(cases(&broken).is_empty());
        let mut broken = p.clone();
        broken.object.symbols[0].size = 60;
        assert!(cases(&broken).is_empty());
        let mut broken = p;
        broken.object.segments[0].data[22] = 0x90;
        assert!(cases(&broken).is_empty());
    }

    #[test]
    fn adjacent_relative_tables_stop_at_an_extended_register_base() {
        // The second table is 20 bytes past the first. Reading its first
        // offset from the wrong base seeds the JA at 35, splitting the
        // branch from its CMP and hiding the bound from discovery.
        let mut p = place(vec![input("tiny", Role::Main, TINY64)], Vec::new()).unwrap();
        let o = &mut p.modules[0].object;
        o.sections.clear();
        o.segments.retain(|s| s.perm.exec);
        let s = &mut o.segments[0];
        let at = s.addr;
        s.data = vec![0xc3; 128];
        s.data[..16].copy_from_slice(&[
            0x48, 0x8d, 0x0d, 121, 0, 0, 0, // lea rcx, [rip + 121]
            0x48, 0x63, 0x04, 0xb9, // movsxd rax, [rcx + rdi*4]
            0x48, 0x01, 0xc8, 0xff, 0xe0, // add rax, rcx; jmp rax
        ]);
        s.data[32..53].copy_from_slice(&[
            0x83, 0xff, 6, 0x77, 25, // cmp edi, 6; ja default
            0x4c, 0x8d, 0x05, 104, 0, 0, 0, // lea r8, [rip + 104]
            0x49, 0x63, 0x3c, 0xb8, // movsxd rdi, [r8 + rdi*4]
            0x4c, 0x01, 0xc7, 0xff, 0xe7, // add rdi, r8; jmp rdi
        ]);
        for i in 16i32..21 {
            s.data.extend((i - 128).to_le_bytes());
        }
        for i in 55i32..62 {
            s.data.extend((i - 148).to_le_bytes());
        }
        s.mem_size = s.data.len() as u64;
        let mut roots = Vec::new();
        relative_cases(o, &mut roots);
        assert!(roots.iter().any(|r| r.addr == at + 16));
        assert!(!roots.iter().any(|r| r.addr == at + 35));
    }

    #[test]
    fn a_module_with_taken_image_bytes_is_the_module() {
        let mut p = place(vec![input("tiny", Role::Main, TINY64)], Vec::new()).expect("places");
        let whole = module(&p.modules[0]);
        let bytes = std::mem::take(&mut p.modules[0].image.bytes);
        assert_eq!(module_with(&p.modules[0], bytes), whole);
    }

    #[test]
    fn large_input_sparse_elf_uses_the_program_header_span() {
        let mut elf = input("tiny", Role::Main, TINY64);
        let vaddr = 64 + 2 * 56 + 16;
        let entry = 0x4100_11acu64.to_le_bytes();
        elf.bytes[vaddr..vaddr + 8].copy_from_slice(&entry);
        elf.bytes[24..32].copy_from_slice(&entry);
        let p = place(vec![elf], Vec::new()).expect("places");
        assert_eq!(p.modules[0].image.bytes.len(), 0x4000_11b2);
    }

    #[test]
    fn a_static_x86_64_executable_places_the_vdso_elf_after_it_and_names_its_header() {
        let p = place(vec![input("tiny", Role::Main, TINY64)], Vec::new()).expect("places");
        assert_eq!(p.arch, Arch::X64);
        assert!(p.thunk_base.is_none());
        let vdso = &p.modules[1];
        assert_eq!(vdso.role, Role::Vdso);
        assert_eq!(vdso.name, "linux-vdso.so.1");
        let base = p.vdso_base.expect("an x86-64 program has a vDSO");
        assert_eq!(base, vdso.image.base);
        assert_eq!(base % PAGE, 0);
        assert!(base >= p.modules[0].object.high().expect("loads"));
        assert_eq!(&vdso.image.bytes[..4], b"\x7fELF");
        for name in ["__vdso_clock_gettime", "__vdso_time"] {
            assert!(vdso.object.exports().any(|e| e.name == name), "{name}");
        }
    }

    #[test]
    fn the_x86_64_program_description_includes_the_x64_layer_and_the_hwcap() {
        let p = place(vec![input("tiny", Role::Main, TINY64)], Vec::new()).expect("places");
        let c = program_c(
            &p,
            crate::cpu::GuestCpu::CortexA57,
            "/tiny",
            (&[], &[]),
            [0; 32],
            true,
        );
        assert!(c.contains("#include \"x64.h\""));
        assert!(c.contains("rl_x64_set_trampoline(1)"));
        assert!(c.contains(&format!(
            ".hwcap = UINT64_C({:#x})",
            Arch::X64.hwcap(crate::cpu::GuestCpu::CortexA57)
        )));
        assert!(c.contains(&format!(
            ".vdso_base = UINT64_C({:#x})",
            p.vdso_base.unwrap()
        )));
    }

    #[test]
    fn the_program_description_names_the_vdso_page_and_the_i386_hwcap() {
        let p = place(vec![input("tiny", Role::Main, TINY32)], Vec::new()).expect("places");
        let c = program_c(
            &p,
            crate::cpu::GuestCpu::CortexA57,
            "/tiny",
            (&[], &[]),
            [0; 32],
            true,
        );
        assert!(c.contains("RL_LINUX_VDSO"));
        assert!(c.contains(&format!(
            ".vdso_base = UINT64_C({:#x})",
            p.vdso_base.unwrap_or(0)
        )));
        assert!(c.contains(&format!(
            ".hwcap = UINT64_C({:#x})",
            Arch::I386.hwcap(crate::cpu::GuestCpu::CortexA57)
        )));
        assert!(c.contains("rl_x86_set_trampoline(1)"));
        assert!(c.contains("#include \"x86.h\""));
    }

    #[test]
    fn an_i386_program_refuses_an_aarch64_companion_and_a_lone_dynamic_executable() {
        let e = place(vec![input("dyn", Role::Main, DYN32)], Vec::new()).expect_err("refused");
        assert!(e.contains("dynamically linked"), "{e}");
    }

    fn zlib() -> Wrapped {
        Wrapped {
            name: "z".into(),
            soname: "libz.so.1".into(),
            functions: ["adler32", "crc32"].map(String::from).into(),
            lifted: Vec::new(),
            guest_calls: Vec::new(),
        }
    }

    #[test]
    fn a_wrapped_library_places_as_a_stub_after_the_slot_window_jumping_to_its_slots() {
        let p = place_with(
            vec![input("tiny", Role::Main, TINY32)],
            Vec::new(),
            &[zlib()],
        )
        .expect("places");
        assert_eq!(p.modules.len(), 3);
        let (exe, stub) = (&p.modules[0], &p.modules[2]);
        let thunk = p.thunk_base.expect("window");
        assert!(stub.object.low().expect("loads") >= thunk + THUNK_SLOTS * 16);
        assert!(stub.object.low().expect("loads") > exe.object.high().expect("loads"));
        assert_eq!(stub.role, Role::Library);
        assert_eq!(stub.name, "libz.so.1");
        assert!(stub.paths.contains(&"/lib/libz.so.1".to_string()));
        let crc32 = stub
            .object
            .exports()
            .find(|e| e.name == "crc32")
            .expect("exported");
        let at = (crc32.value - stub.image.base) as usize;
        assert_eq!(stub.image.bytes[at], 0xb8);
        let slot = u32::from_le_bytes(stub.image.bytes[at + 1..at + 5].try_into().unwrap());
        assert_eq!(u64::from(slot), thunk + 16);
    }

    #[test]
    fn the_program_description_links_the_wrapped_tables_in_slot_order() {
        let p = place_with(
            vec![input("tiny", Role::Main, TINY32)],
            Vec::new(),
            &[zlib()],
        )
        .expect("places");
        let c = program_c(
            &p,
            crate::cpu::GuestCpu::CortexA57,
            "/tiny",
            (&[], &[]),
            [0; 32],
            false,
        );
        assert!(c.contains("typedef struct tg_lib tg_lib;"));
        assert!(c.contains("extern const tg_lib tg_lib_z;"));
        assert!(c.contains("thunk_libs[] = { &tg_lib_z, }"));
        assert!(c.contains(".thunk_libs = thunk_libs"));
        assert!(c.contains(".thunk_lib_count = 1u"));
        let plain = place(vec![input("tiny", Role::Main, TINY32)], Vec::new()).expect("places");
        assert!(
            !program_c(
                &plain,
                crate::cpu::GuestCpu::CortexA57,
                "/tiny",
                (&[], &[]),
                [0; 32],
                false
            )
            .contains("thunk_libs")
        );
    }

    #[test]
    fn an_oversized_wrapped_set_is_refused() {
        let big = Wrapped {
            name: "big".into(),
            soname: "libbig.so.1".into(),
            functions: (0..=THUNK_SLOTS).map(|i| format!("f{i}")).collect(),
            lifted: Vec::new(),
            guest_calls: Vec::new(),
        };
        let e = place_with(vec![input("tiny", Role::Main, TINY32)], Vec::new(), &[big])
            .expect_err("too many");
        assert!(e.contains("slots"), "{e}");
    }

    fn split() -> Wrapped {
        Wrapped {
            name: "d".into(),
            soname: "dso32.so".into(),
            functions: vec!["wrapped_fn".into()],
            lifted: vec!["api".into()],
            guest_calls: Vec::new(),
        }
    }

    fn split_program() -> Program {
        let dso = include_bytes!("../../../../core/objfile/tests/fixtures/elf32/dso32.so");
        place_with(
            vec![
                input("tiny", Role::Main, TINY32),
                input("dso32.so", Role::Library, dso),
            ],
            Vec::new(),
            &[split()],
        )
        .expect("places")
    }

    #[test]
    fn a_split_library_keeps_its_own_copy_and_gets_a_preloaded_stub_of_the_wrapped_names() {
        let p = split_program();
        let names: Vec<_> = p.modules.iter().map(|m| m.name.as_str()).collect();
        assert_eq!(
            names,
            ["tiny", "linux-gate.so.1", "dso32.so", "relift-thunks-d.so"]
        );
        let stub = &p.modules[3];
        let exported: Vec<_> = stub.object.exports().map(|e| e.name.clone()).collect();
        assert_eq!(exported, ["wrapped_fn"]);
        assert_eq!(
            stub.object
                .dynamic
                .as_ref()
                .and_then(|d| d.soname.clone())
                .as_deref(),
            Some("relift-thunks-d.so")
        );
        assert_eq!(p.preload, ["/lib/relift-thunks-d.so"]);
        let api = p.modules[2]
            .object
            .exports()
            .find(|e| e.name == "api")
            .expect("exported");
        assert_eq!(p.lifted.len(), 1);
        assert_eq!(p.lifted[0].name, "api");
        assert_eq!(p.lifted[0].addr, api.value);
    }

    #[test]
    fn a_guest_function_the_thunks_call_is_in_the_symbol_table_when_its_library_is_there() {
        let dso = include_bytes!("../../../../core/objfile/tests/fixtures/elf32/dso32.so");
        let w = Wrapped {
            name: "w".into(),
            soname: "libw.so.1".into(),
            functions: vec!["wrapped_fn".into()],
            lifted: Vec::new(),
            guest_calls: vec![
                ("dso32.so".into(), "api".into()),
                ("libnone.so.1".into(), "gone".into()),
            ],
        };
        let p = place_with(
            vec![
                input("tiny", Role::Main, TINY32),
                input("dso32.so", Role::Library, dso),
            ],
            Vec::new(),
            &[w],
        )
        .expect("places");
        let dso_m = p
            .modules
            .iter()
            .find(|m| m.name == "dso32.so")
            .expect("dso");
        let api = dso_m
            .object
            .exports()
            .find(|e| e.name == "api")
            .expect("exported");
        assert_eq!(p.lifted.len(), 1, "the missing library's call is skipped");
        assert_eq!(
            (p.lifted[0].soname.as_str(), p.lifted[0].name.as_str()),
            ("dso32.so", "api")
        );
        assert_eq!(p.lifted[0].addr, api.value);
        assert!(
            p.preload.is_empty(),
            "a guest call does not split the library"
        );
    }

    #[test]
    fn a_split_library_whose_copy_lacks_a_lifted_name_is_refused() {
        let dso = include_bytes!("../../../../core/objfile/tests/fixtures/elf32/dso32.so");
        let mut w = split();
        w.lifted = vec!["nonexistent".into()];
        let e = place_with(
            vec![
                input("tiny", Role::Main, TINY32),
                input("dso32.so", Role::Library, dso),
            ],
            Vec::new(),
            &[w],
        )
        .expect_err("refused");
        assert!(e.contains("nonexistent"), "{e}");
    }

    #[test]
    fn the_program_description_lists_the_lifted_symbols_and_the_preload() {
        let p = split_program();
        let c = program_c(
            &p,
            crate::cpu::GuestCpu::CortexA57,
            "/tiny",
            (&[], &[]),
            [0; 32],
            false,
        );
        assert!(c.contains("static const rl_linux_sym lifted_syms[]"));
        assert!(c.contains(&format!(
            "\"dso32.so\", \"api\", UINT64_C({:#x})",
            p.lifted[0].addr
        )));
        assert!(c.contains(".syms = lifted_syms"));
        assert!(c.contains(".sym_count = 1u"));
        assert!(c.contains(".preload = \"/lib/relift-thunks-d.so\""));
    }
}
#[test]
fn c_paths_keep_utf8_and_disable_trigraphs() {
    let value = c_string("éA??/x\n\"\\");
    assert_eq!(value, r#""\303\251A\077\077/x\012\"\\""#);
}
