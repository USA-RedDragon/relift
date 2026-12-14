//! Native execution's build-time patch table, for any guest whose instructions a host CPU runs as they are.
//!
//! A module's own machine code runs on the host, at guest address equal to host address. Every instruction that
//! must not reach the host as it is (a system call, a register the host reads differently, an instruction the guest
//! CPU lacks) becomes a branch to a stub in an island laid out right after the module's bss. The ISA crate decides
//! which words are sites and encodes the stubs ([`Island`] collects them); this crate holds what every ISA shares:
//! the site table the runtime searches by return address, the island layout with its slot page, the coverage
//! ranges a sweep may patch, the report, and the C a build links (`runtime/cpus/<isa>/native.h`,
//! `rl_switch_native_module`).

use std::fmt::Write as _;
use std::ops::Range;

/// What a trap site does; the values are the runtime's site kinds (the CPU's native header).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum SiteKind {
    /// A system call: the guest layer's handler with the call's immediate.
    Svc = 1,
    /// A read of the guest's counter into the register in `arg`.
    Counter = 2,
    /// A read of the guest's counter frequency into the register in `arg`.
    CounterFrequency = 3,
    /// A read of the guest CPU's cache type register into the register in `arg`.
    CacheType = 4,
    /// An instruction the guest CPU lacks or that must not reach the host; `arg` is the word.
    Undefined = 5,
    /// The exit stub: the guest returned to the address its host entry gave it.
    Exit = 6,
    /// A patched function entry (a replaced export or an entry hook): the host runs hook `arg` of the build's
    /// hook table, then the stub returns to the caller (replacement) or runs the displaced first word.
    Entry = 7,
    /// A guest thread register move on hosts without a fixed TLS offset; `arg` is the word.
    ThreadRegister = 8,
}

/// One trap site: offsets from the module base.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Site {
    /// What the trap does.
    pub kind: SiteKind,
    /// The system call immediate, the destination register, or the instruction word.
    pub arg: u32,
    /// The patched instruction (the exit stub itself for [`SiteKind::Exit`]).
    pub pc: u64,
    /// The stub's return label, which the runtime finds the site by.
    pub ret: u64,
}

/// Bytes of the island's slot page and the alignment of the island start: 16 KiB, the largest host page.
pub const ISLAND_PAGE: u64 = 0x4000;

/// Where a module's island starts: the first [`ISLAND_PAGE`] boundary at or after `end`, the end of its bss.
pub fn island_offset(end: u64) -> u64 {
    end.div_ceil(ISLAND_PAGE) * ISLAND_PAGE
}

/// Sorted, merged ranges of a module's code (offsets from the module base) that a sweep may patch.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Coverage {
    ranges: Vec<Range<u64>>,
}

impl Coverage {
    /// The union of `ranges`; empty ranges are dropped.
    pub fn new(ranges: impl IntoIterator<Item = Range<u64>>) -> Self {
        let mut v: Vec<Range<u64>> = ranges.into_iter().filter(|r| r.start < r.end).collect();
        v.sort_by_key(|r| (r.start, r.end));
        let mut out: Vec<Range<u64>> = Vec::with_capacity(v.len());
        for r in v {
            match out.last_mut() {
                Some(last) if r.start <= last.end => last.end = last.end.max(r.end),
                _ => out.push(r),
            }
        }
        Self { ranges: out }
    }

    /// True when `off` lies in a range.
    pub fn contains(&self, off: u64) -> bool {
        let i = self.ranges.partition_point(|r| r.start <= off);
        i > 0 && off < self.ranges[i - 1].end
    }

    /// The merged ranges.
    pub fn ranges(&self) -> &[Range<u64>] {
        &self.ranges
    }
}

/// A stub's place in the island, by index into the island's labels.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Label(usize);

/// The island under construction: instruction words at known offsets, labels, the sites and the patches.
///
/// The ISA crate appends words; offsets are from the island start, and [`Island::module_offset`] gives an
/// offset from the module base, which is what a PC-relative encoding needs.
#[derive(Debug)]
pub struct Island {
    start: u64,
    words: Vec<u32>,
    labels: Vec<Option<u64>>,
    sites: Vec<(SiteKind, u32, Option<u64>, Label)>,
    patches: Vec<(u64, Label)>,
    exit: Option<Label>,
    fixups: Vec<(usize, Label, Fixup)>,
}

/// A word whose encoding needs a label's final offset; the ISA crate's encoder fills it in [`Island::finish`].
pub type Fixup = fn(word: u32, at: u64, target: u64) -> u32;

impl Island {
    /// An empty island that starts at `start` (an offset from the module base, [`island_offset`]).
    pub fn new(start: u64) -> Self {
        Self {
            start,
            words: Vec::new(),
            labels: Vec::new(),
            sites: Vec::new(),
            patches: Vec::new(),
            exit: None,
            fixups: Vec::new(),
        }
    }

    /// Island start, from the module base.
    pub fn start(&self) -> u64 {
        self.start
    }

    /// Module offset of the next word.
    pub fn here(&self) -> u64 {
        self.start + 4 * self.words.len() as u64
    }

    /// Module offset of a word placed at island offset `off`.
    pub fn module_offset(&self, off: u64) -> u64 {
        self.start + off
    }

    /// A label at module offset `off`, outside the island (the instruction after a patched site).
    pub fn label_at(&mut self, off: u64) -> Label {
        self.labels.push(Some(off));
        Label(self.labels.len() - 1)
    }

    /// Places `l` at module offset `off`.
    pub fn place_at(&mut self, l: Label, off: u64) {
        self.labels[l.0] = Some(off);
    }

    /// A label not yet placed.
    pub fn label(&mut self) -> Label {
        self.labels.push(None);
        Label(self.labels.len() - 1)
    }

    /// Places `l` at the next word.
    pub fn place(&mut self, l: Label) {
        self.labels[l.0] = Some(self.here());
    }

    /// Appends a word.
    pub fn word(&mut self, w: u32) {
        self.words.push(w);
    }

    /// Appends a word that `fix` completes with `l`'s offset once every label is placed.
    pub fn word_to(&mut self, w: u32, l: Label, fix: Fixup) {
        self.fixups.push((self.words.len(), l, fix));
        self.words.push(w);
    }

    /// Records a trap site: `pc` is the patched instruction (None for the exit stub), `ret` the stub's return label.
    pub fn site(&mut self, kind: SiteKind, arg: u32, pc: Option<u64>, ret: Label) {
        self.sites.push((kind, arg, pc, ret));
    }

    /// Records that the word at module offset `pc` becomes a branch to `stub`.
    pub fn patch(&mut self, pc: u64, stub: Label) {
        self.patches.push((pc, stub));
    }

    /// Marks `l` as the exit stub, whose address the loader hands to host entries as the guest's return address.
    pub fn set_exit(&mut self, l: Label) {
        self.exit = Some(l);
    }

    /// Module offset of a placed label.
    pub fn offset_of(&self, l: Label) -> u64 {
        self.labels[l.0].expect("label placed")
    }

    /// Module offset of the slot block: the first [`ISLAND_PAGE`] boundary after the stubs.
    pub fn slots(&self) -> u64 {
        self.start + (4 * self.words.len() as u64).div_ceil(ISLAND_PAGE).max(1) * ISLAND_PAGE
    }

    /// Ends the island: fills every fixup, then returns the island bytes (stubs, `pad` words up to the slot page,
    /// a zeroed slot page), the patches as (module offset, branch target), and the layout. Panics on a label never
    /// placed.
    pub fn finish(mut self, pad: u32) -> (Vec<u8>, Vec<(u64, u64)>, Layout) {
        let slots = self.slots();
        for (i, l, fix) in std::mem::take(&mut self.fixups) {
            let at = self.start + 4 * i as u64;
            self.words[i] = fix(self.words[i], at, self.offset_of(l));
        }
        let code = slots - self.start;
        let mut bytes = Vec::with_capacity((code + ISLAND_PAGE) as usize);
        for w in &self.words {
            bytes.extend_from_slice(&w.to_le_bytes());
        }
        while (bytes.len() as u64) < code {
            bytes.extend_from_slice(&pad.to_le_bytes());
        }
        bytes.resize((code + ISLAND_PAGE) as usize, 0);
        let exit = self.exit.map(|l| self.offset_of(l)).expect("an exit stub");
        let mut sites: Vec<Site> = self
            .sites
            .iter()
            .map(|&(kind, arg, pc, ret)| Site {
                kind,
                arg,
                pc: pc.unwrap_or(exit),
                ret: self.offset_of(ret),
            })
            .collect();
        sites.sort();
        let patches = self
            .patches
            .iter()
            .map(|&(pc, l)| (pc, self.offset_of(l)))
            .collect();
        let layout = Layout {
            island_off: self.start,
            code_size: code,
            size: code + ISLAND_PAGE,
            slots_off: code,
            exit_off: exit - self.start,
            sites,
        };
        (bytes, patches, layout)
    }
}

/// A finished island's layout, as `rl_switch_native_module` carries it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Layout {
    /// Island start, from the module base.
    pub island_off: u64,
    /// Executable bytes at the island start, a multiple of [`ISLAND_PAGE`].
    pub code_size: u64,
    /// Island bytes, the slot page included.
    pub size: u64,
    /// Slot block offset from the island start.
    pub slots_off: u64,
    /// Exit stub offset from the island start.
    pub exit_off: u64,
    /// Sites sorted by kind, argument, pc and return label.
    pub sites: Vec<Site>,
}

/// One module's native code: its text with every site patched, its island and its layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Module {
    /// The text segment, patched.
    pub text: Vec<u8>,
    /// The island bytes.
    pub island: Vec<u8>,
    /// Where the island goes and what it holds.
    pub layout: Layout,
    /// What the sweep found.
    pub report: Report,
}

/// What a sweep found in one module.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Report {
    /// Text words swept.
    pub words: u64,
    /// Words inside the coverage.
    pub covered: u64,
    /// Sites patched, by class name (the ISA's names: `svc`, `tpidr`, `counter`, ...).
    pub patched: Vec<(String, u64)>,
    /// Site words outside the coverage, left as they are: (module offset, class name).
    pub uncovered: Vec<(u64, String)>,
}

impl Report {
    /// Counts one patched site of `class`.
    pub fn count(&mut self, class: &str) {
        match self.patched.iter_mut().find(|(c, _)| c == class) {
            Some((_, n)) => *n += 1,
            None => self.patched.push((class.to_string(), 1)),
        }
    }

    /// Patched sites of `class`.
    pub fn patched_of(&self, class: &str) -> u64 {
        self.patched
            .iter()
            .find(|(c, _)| c == class)
            .map_or(0, |(_, n)| *n)
    }
}

/// A C array of `data` padded with zeros to whole [`ISLAND_PAGE`]s and aligned to one, so the runtime can map its
/// file pages straight to the guest address (the zeros keep the rest of the last guest page as the console has it).
fn blob(out: &mut String, name: &str, section: &str, data: &[u8]) {
    let _ = writeln!(
        out,
        "static const uint8_t {name}[] __attribute__((RL_NATIVE_SECTION(\"{section}\") aligned({ISLAND_PAGE}))) = {{"
    );
    let mut data = data.to_vec();
    data.resize(
        (data.len() as u64).div_ceil(ISLAND_PAGE).max(1) as usize * ISLAND_PAGE as usize,
        0,
    );
    for (i, chunk) in data.chunks(32).enumerate() {
        let row: Vec<String> = chunk.iter().map(u8::to_string).collect();
        let _ = writeln!(
            out,
            "{}{}",
            row.join(", "),
            if (i + 1) * 32 < data.len() { "," } else { "" }
        );
    }
    out.push_str("};\n");
}

/// What a build carries (`relift build --exec`, setting `[build] exec`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Exec {
    /// Lifted C only.
    #[default]
    Lifted,
    /// Native modules only (no lifted C).
    Native,
    /// Both; the `cpu.exec` setting picks at start.
    Both,
}

impl Exec {
    /// The setting's value.
    ///
    /// # Errors
    ///
    /// The value is none of `lifted`, `native`, `both`.
    pub fn parse(s: &str) -> Result<Exec, String> {
        match s {
            "lifted" => Ok(Exec::Lifted),
            "native" => Ok(Exec::Native),
            "both" => Ok(Exec::Both),
            other => Err(format!("exec: {other:?} is not lifted, native or both")),
        }
    }

    /// Whether the build emits lifted C.
    #[must_use]
    pub fn lifted(self) -> bool {
        self != Exec::Native
    }

    /// Whether the build emits native modules.
    #[must_use]
    pub fn native(self) -> bool {
        self != Exec::Lifted
    }
}

/// The C names [`emit_c`] writes: the CPU's site type and the guest's module type, both declared by headers the
/// including file pulls in first.
#[derive(Clone, Copy, Debug)]
pub struct CTypes<'a> {
    /// The site struct (kind, arg, pc, ret).
    pub site: &'a str,
    /// The module struct (text, island, island offset, code size, size, slots offset, exit offset, sites, count).
    pub module: &'a str,
}

/// The C a build links for a program's native modules (in module order): text, island and site arrays and the
/// module table named `table`, of the types `types` names.
pub fn emit_c(modules: &[Module], table: &str, types: CTypes<'_>) -> String {
    let mut out = String::new();
    // ELF: each blob gets a section of its own that is read-only and executable (the C attribute alone makes a
    // read-only data section), so the linker puts the file pages the runtime maps at the guest address into the
    // library's R+X load segment, 16 KiB aligned, never writable.
    out.push_str("#if defined(__ELF__)\n#define RL_NATIVE_SECTION(name) section(name),\n");
    for i in 0..modules.len() {
        for kind in ["text", "island"] {
            let _ = writeln!(
                out,
                "__asm__(\".pushsection .rl_native.{kind}{i},\\\"ax\\\",@progbits\\n.popsection\");"
            );
        }
    }
    out.push_str("#else\n#define RL_NATIVE_SECTION(name)\n#endif\n");
    for (i, m) in modules.iter().enumerate() {
        blob(
            &mut out,
            &format!("native_text{i}"),
            &format!(".rl_native.text{i}"),
            &m.text,
        );
        blob(
            &mut out,
            &format!("native_island{i}"),
            &format!(".rl_native.island{i}"),
            &m.island,
        );
        let _ = writeln!(out, "static const {} native_sites{i}[] = {{", types.site);
        for s in &m.layout.sites {
            let _ = writeln!(
                out,
                "    {{ {}u, 0x{:x}u, UINT64_C(0x{:x}), UINT64_C(0x{:x}) }},",
                s.kind as u32, s.arg, s.pc, s.ret
            );
        }
        out.push_str("};\n");
    }
    let _ = writeln!(out, "const {} {table}[] = {{", types.module);
    for (i, m) in modules.iter().enumerate() {
        let l = &m.layout;
        let _ = writeln!(
            out,
            "    {{ native_text{i}, native_island{i}, UINT64_C(0x{:x}), UINT64_C(0x{:x}), UINT64_C(0x{:x}), UINT64_C(0x{:x}), UINT64_C(0x{:x}), native_sites{i}, {}u }},",
            l.island_off,
            l.code_size,
            l.size,
            l.slots_off,
            l.exit_off,
            l.sites.len()
        );
    }
    out.push_str("};\n");
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn coverage_merges_overlapping_and_touching_ranges() {
        let c = Coverage::new([8..16, 0..4, 4..6, 12..20, 30..30, 40..44]);
        assert_eq!(c.ranges(), &[0..6, 8..20, 40..44]);
        assert!(c.contains(0) && c.contains(5) && c.contains(19) && c.contains(43));
        assert!(!c.contains(6) && !c.contains(20) && !c.contains(30) && !c.contains(44));
    }

    #[test]
    fn islands_start_on_the_next_16_kib_boundary_after_the_bss() {
        assert_eq!(island_offset(0x12_3456), 0x12_4000);
        assert_eq!(island_offset(0x12_4000), 0x12_4000);
    }

    fn fix_low(w: u32, at: u64, target: u64) -> u32 {
        w | ((target - at) as u32)
    }

    #[test]
    fn finish_places_labels_fills_fixups_and_lays_out_the_slot_page() {
        let mut i = Island::new(0x4000);
        let exit = i.label();
        i.place(exit);
        i.set_exit(exit);
        let ret0 = i.label();
        i.word_to(0xAA00_0000, ret0, fix_low);
        i.place(ret0);
        i.word(0xBB);
        i.site(SiteKind::Exit, 0, None, ret0);
        let stub = i.label();
        i.place(stub);
        let ret1 = i.label();
        i.word(0xCC);
        i.place(ret1);
        i.word(0xDD);
        i.site(SiteKind::Svc, 0x27, Some(0x100), ret1);
        i.patch(0x100, stub);
        let (bytes, patches, l) = i.finish(0x1234_5678);
        assert_eq!(bytes.len(), 0x8000);
        assert_eq!(
            &bytes[0x3FFC..0x4004],
            &[0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0]
        );
        assert_eq!(
            u32::from_le_bytes(bytes[0..4].try_into().unwrap()),
            0xAA00_0004
        );
        assert_eq!(patches, vec![(0x100, 0x4008)]);
        assert_eq!(
            l,
            Layout {
                island_off: 0x4000,
                code_size: 0x4000,
                size: 0x8000,
                slots_off: 0x4000,
                exit_off: 0,
                sites: vec![
                    Site {
                        kind: SiteKind::Svc,
                        arg: 0x27,
                        pc: 0x100,
                        ret: 0x400c
                    },
                    Site {
                        kind: SiteKind::Exit,
                        arg: 0,
                        pc: 0x4000,
                        ret: 0x4004
                    },
                ],
            }
        );
    }

    #[test]
    fn emit_c_writes_the_module_table_the_loader_reads() {
        let m = Module {
            text: vec![1, 2, 3, 4],
            island: vec![0; 4],
            layout: Layout {
                island_off: 0x4000,
                code_size: 0x4000,
                size: 0x8000,
                slots_off: 0x4000,
                exit_off: 0,
                sites: vec![Site {
                    kind: SiteKind::Exit,
                    arg: 0,
                    pc: 0x4000,
                    ret: 0x4004,
                }],
            },
            report: Report::default(),
        };
        let c = emit_c(
            &[m],
            "native_modules",
            CTypes {
                site: "site_t",
                module: "module_t",
            },
        );
        assert!(
            c.contains(
                "static const uint8_t native_text0[] __attribute__((RL_NATIVE_SECTION(\".rl_native.text0\") aligned(16384))) = {\n1, 2, 3, 4, 0, 0,"
            ),
            "{c}"
        );
        let text = &c[c.find("native_text0[]").unwrap()..c.find("};").unwrap()];
        assert_eq!(text.matches(',').count() + 1, 0x4000);
        assert!(
            c.contains("    { 6u, 0x0u, UINT64_C(0x4000), UINT64_C(0x4004) },"),
            "{c}"
        );
        assert!(
            c.contains("static const site_t native_sites0[] = {\n"),
            "{c}"
        );
        assert!(c.contains("const module_t native_modules[] = {\n    { native_text0, native_island0, UINT64_C(0x4000), UINT64_C(0x4000), UINT64_C(0x8000), UINT64_C(0x4000), UINT64_C(0x0), native_sites0, 1u },\n};"), "{c}");
    }

    #[test]
    fn emit_c_puts_each_blob_in_an_executable_library_section_on_elf() {
        let m = Module {
            text: vec![1, 2, 3, 4],
            island: vec![0; 4],
            layout: Layout {
                island_off: 0x4000,
                code_size: 0x4000,
                size: 0x8000,
                slots_off: 0x4000,
                exit_off: 0,
                sites: Vec::new(),
            },
            report: Report::default(),
        };
        let c = emit_c(
            &[m.clone(), m],
            "native_modules",
            CTypes {
                site: "site_t",
                module: "module_t",
            },
        );
        // The section is declared read-only + executable before the arrays use it, ELF only.
        for (kind, i) in [("text", 0), ("island", 0), ("text", 1), ("island", 1)] {
            let decl = format!(
                "__asm__(\".pushsection .rl_native.{kind}{i},\\\"ax\\\",@progbits\\n.popsection\");"
            );
            let at = c.find(&decl).unwrap_or_else(|| panic!("no {decl}\n{c}"));
            assert!(c.starts_with("#if defined(__ELF__)\n"), "{c}");
            assert!(at < c.find("#else\n").unwrap(), "{c}");
            assert!(at < c.find("native_text0[]").unwrap(), "{c}");
            let arr = format!(
                "native_{kind}{i}[] __attribute__((RL_NATIVE_SECTION(\".rl_native.{kind}{i}\") aligned(16384)))"
            );
            assert!(c.contains(&arr), "no {arr}\n{c}");
        }
        // Off ELF the macro is empty (Mach-O names its sections segment,section).
        assert!(
            c.contains("#else\n#define RL_NATIVE_SECTION(name)\n#endif\n"),
            "{c}"
        );
        // No other section: sites and the table stay in ordinary read-only data.
        assert_eq!(c.matches("RL_NATIVE_SECTION(\"").count(), 4, "{c}");
    }

    #[test]
    fn the_exec_mode_is_one_of_three_words_and_says_what_a_build_carries() {
        assert_eq!(Exec::parse("lifted"), Ok(Exec::Lifted));
        assert_eq!(Exec::parse("native"), Ok(Exec::Native));
        assert_eq!(Exec::parse("both"), Ok(Exec::Both));
        assert!(Exec::parse("auto").is_err());
        assert!(Exec::Lifted.lifted() && !Exec::Lifted.native());
        assert!(!Exec::Native.lifted() && Exec::Native.native());
        assert!(Exec::Both.lifted() && Exec::Both.native());
        assert_eq!(Exec::default(), Exec::Lifted);
    }
}
