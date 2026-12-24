//! What a Horizon program can do to code at run time (docs/abi.md section
//! 6.1): whether it can make new code, which the run-time code engine runs,
//! and whether it can rewrite the text the build lifted, which needs the
//! entry guard.
//!
//! The kernel decides both, as Atmosphere's mesosphere implements it
//! (libraries/libmesosphere, checked at Atmosphere 3e89150):
//! - A module's text is in `KMemoryState_Code`, whose flags
//!   (`KMemoryState_FlagsCode`, include/mesosphere/kern_k_memory_block.hpp)
//!   lack `FlagCanReprotect` and `FlagCanCodeMemory`.
//! - `svcSetMemoryPermission` (0x01) checks `FlagCanReprotect`
//!   (`KPageTableBase::SetMemoryPermission`, source/kern_k_page_table_base.cpp),
//!   so it never touches text.
//! - `svcCreateCodeMemory` (0x4B) and `svcControlCodeMemory` (0x4C) lock
//!   their source with `FlagCanCodeMemory` and `UserReadWrite`
//!   (`KPageTableBase::LockForCodeMemory`), which text has not: they alias
//!   heap memory as code at new addresses.
//! - `svcMapProcessCodeMemory` (0x77) and `svcUnmapProcessCodeMemory` (0x78)
//!   map a loaded module's code at new addresses.
//! - The `jit:u` service works on code memory those calls made.
//!
//! None of these makes existing text writable; they make new code, so a
//! program that holds one links the engine for the pages it creates. The
//! one call that can make text writable is `svcSetProcessMemoryPermission`
//! (0x73), which turns `KMemoryState_Code` into `CodeData`
//! (`KPageTableBase::SetProcessMemoryPermission`); it is the loader's, so a
//! program that holds it gets the entry guard, and every other program gets
//! none: no text of it is ever rewritten.
//!
//! The scan is a superset of discovery: every aligned word of every code
//! section, discovered or not, and every byte of every module for the
//! service name. A false hit (data in a code section that encodes such an
//! `svc`) only adds the engine or the guard.

use relift_guest::{Module, SectionKind};

/// The supervisor calls that make new code, with their names.
pub const CODE_SVCS: [(u32, &str); 4] = [
    (0x4B, "svcCreateCodeMemory"),
    (0x4C, "svcControlCodeMemory"),
    (0x77, "svcMapProcessCodeMemory"),
    (0x78, "svcUnmapProcessCodeMemory"),
];

/// The supervisor call that can make text writable.
pub const TEXT_SVC: (u32, &str) = (0x73, "svcSetProcessMemoryPermission");

/// The JIT service's name.
pub const JIT_SERVICE: &[u8] = b"jit:u";

/// The `SVC #imm` encoding of A64.
fn svc_word(imm: u32) -> u32 {
    0xD400_0001 | imm << 5
}

/// The first site of any of `svcs` in a code section of `modules`.
fn first_svc(modules: &[Module], svcs: &[(u32, &str)]) -> Option<String> {
    for m in modules {
        for s in m.sections.iter().filter(|s| s.kind == SectionKind::Code) {
            let Some(bytes) = m.bytes_at(s.addr) else {
                continue;
            };
            let n = (s.size as usize).min(bytes.len()) / 4 * 4;
            for (k, w) in bytes[..n].as_chunks::<4>().0.iter().enumerate() {
                let word = u32::from_le_bytes(*w);
                if let Some((_, name)) = svcs.iter().find(|(imm, _)| svc_word(*imm) == word) {
                    return Some(format!(
                        "{} calls {name} at {:#x}",
                        m.name,
                        s.addr + 4 * k as u64
                    ));
                }
            }
        }
    }
    None
}

/// Why the modules can make new code at run time: the first code memory
/// call or JIT service name found, with its module and address; `None`
/// when no module can.
pub fn makes_code(modules: &[Module]) -> Option<String> {
    first_svc(modules, &CODE_SVCS).or_else(|| {
        modules.iter().find_map(|m| {
            let at = m
                .image
                .windows(JIT_SERVICE.len())
                .position(|w| w == JIT_SERVICE)?;
            Some(format!(
                "{} names the JIT service jit:u at {:#x}",
                m.name,
                m.base + at as u64
            ))
        })
    })
}

/// Why the modules can rewrite their own text: the first
/// `svcSetProcessMemoryPermission` site; `None` proves no text is ever
/// rewritten.
pub fn rewrites_text(modules: &[Module]) -> Option<String> {
    first_svc(modules, &[TEXT_SVC])
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_guest::Section;

    fn module(code: &[u32], data: &[u8]) -> Module {
        let mut image: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
        let code_len = image.len() as u64;
        image.extend_from_slice(data);
        Module {
            name: "main".into(),
            base: 0x8000_0000,
            image,
            sections: vec![
                Section {
                    addr: 0x8000_0000,
                    size: code_len,
                    kind: SectionKind::Code,
                },
                Section {
                    addr: 0x8000_0000 + code_len,
                    size: data.len() as u64,
                    kind: SectionKind::ReadOnly,
                },
            ],
            roots: Vec::new(),
            pads: Vec::new(),
            entry_regs: Default::default(),
        }
    }

    #[test]
    fn plain_programs_make_no_code_and_rewrite_no_text() {
        let m = module(
            &[0xd503_201f, svc_word(0x0B), svc_word(0x01)],
            b"fs:\0sm:\0",
        );
        assert_eq!(makes_code(std::slice::from_ref(&m)), None);
        assert_eq!(rewrites_text(&[m]), None);
    }

    #[test]
    fn code_memory_calls_and_the_jit_service_make_code_but_rewrite_no_text() {
        for (imm, name) in CODE_SVCS {
            let mods = [
                module(&[0xd65f_03c0], b""),
                module(&[0xd503_201f, svc_word(imm)], b""),
            ];
            assert_eq!(
                makes_code(&mods),
                Some(format!("main calls {name} at 0x80000004"))
            );
            assert_eq!(rewrites_text(&mods), None);
        }
        let m = module(&[0xd65f_03c0], b"\0jit:u\0");
        assert_eq!(
            makes_code(&[m]).as_deref(),
            Some("main names the JIT service jit:u at 0x80000005")
        );
    }

    #[test]
    fn only_set_process_memory_permission_rewrites_text() {
        let m = module(&[svc_word(0x73)], b"");
        assert_eq!(
            rewrites_text(&[m]).as_deref(),
            Some("main calls svcSetProcessMemoryPermission at 0x80000000")
        );
    }

    #[test]
    fn a_code_memory_svc_in_data_is_not_a_call() {
        let mut data = svc_word(0x4B).to_le_bytes().to_vec();
        data.extend_from_slice(b"pad");
        assert_eq!(makes_code(&[module(&[0xd65f_03c0], &data)]), None);
    }
}
