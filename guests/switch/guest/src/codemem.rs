//! Whether a Horizon program can rewrite its own code (docs/abi.md section
//! 6.1, the entry guard). A process's text is mapped read and execute, and
//! nothing but the kernel's code memory calls changes it: a program
//! rewrites code only through `svcCreateCodeMemory` (0x4B) and
//! `svcControlCodeMemory` (0x4C), the process code memory calls
//! `svcMapProcessCodeMemory` (0x77) and `svcUnmapProcessCodeMemory` (0x78),
//! or the `jit:u` service, which works on code memory those calls made. A
//! program none of whose modules holds such a call or names the service
//! gets no entry guard; any other gets it on every lifted function.
//!
//! The scan is a superset of discovery: every aligned word of every code
//! section, discovered or not, and every byte of every module for the
//! service name. A false hit (data in a code section that encodes such an
//! `svc`) only adds the guard.

use relift_guest::{Module, SectionKind};

/// The code memory supervisor calls, with their names.
pub const CODE_SVCS: [(u32, &str); 4] = [
    (0x4B, "svcCreateCodeMemory"),
    (0x4C, "svcControlCodeMemory"),
    (0x77, "svcMapProcessCodeMemory"),
    (0x78, "svcUnmapProcessCodeMemory"),
];

/// The JIT service's name.
pub const JIT_SERVICE: &[u8] = b"jit:u";

/// The `SVC #imm` encoding of A64.
fn svc_word(imm: u32) -> u32 {
    0xD400_0001 | imm << 5
}

/// Why the modules can rewrite code: the first code memory call or service
/// name found, with its module and address; `None` when no module can.
pub fn rewrites_code(modules: &[Module]) -> Option<String> {
    for m in modules {
        for s in m.sections.iter().filter(|s| s.kind == SectionKind::Code) {
            let Some(bytes) = m.bytes_at(s.addr) else {
                continue;
            };
            let n = (s.size as usize).min(bytes.len()) / 4 * 4;
            for (k, w) in bytes[..n].as_chunks::<4>().0.iter().enumerate() {
                let word = u32::from_le_bytes(*w);
                if let Some((_, name)) = CODE_SVCS.iter().find(|(imm, _)| svc_word(*imm) == word) {
                    return Some(format!(
                        "{} calls {name} at {:#x}",
                        m.name,
                        s.addr + 4 * k as u64
                    ));
                }
            }
        }
        if let Some(at) = m
            .image
            .windows(JIT_SERVICE.len())
            .position(|w| w == JIT_SERVICE)
        {
            return Some(format!(
                "{} names the JIT service jit:u at {:#x}",
                m.name,
                m.base + at as u64
            ));
        }
    }
    None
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
        }
    }

    #[test]
    fn plain_programs_cannot_rewrite_code() {
        let svc_sleep = svc_word(0x0B);
        let m = module(&[0xd503_201f, svc_sleep, 0xd65f_03c0], b"fs:\0sm:\0");
        assert_eq!(rewrites_code(&[m]), None);
    }

    #[test]
    fn each_code_memory_call_and_the_jit_service_make_it_rewrite() {
        for (imm, name) in CODE_SVCS {
            let m = module(&[0xd503_201f, svc_word(imm)], b"");
            let why = rewrites_code(&[module(&[0xd65f_03c0], b""), m]).expect("found");
            assert_eq!(why, format!("main calls {name} at 0x80000004"));
        }
        let m = module(&[0xd65f_03c0], b"\0jit:u\0");
        assert_eq!(
            rewrites_code(&[m]).as_deref(),
            Some("main names the JIT service jit:u at 0x80000005")
        );
    }

    #[test]
    fn a_code_memory_svc_in_data_is_not_a_call() {
        let mut data = svc_word(0x4B).to_le_bytes().to_vec();
        data.extend_from_slice(b"pad");
        assert_eq!(rewrites_code(&[module(&[0xd65f_03c0], &data)]), None);
    }
}
