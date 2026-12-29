//! Closed straight-line native regions for x86-64.

mod closed;
pub use closed::{Closed, ImportFlow, closed};
mod outline;
mod unit;

pub use outline::{outlined, outlined_data, outlined_leaves, register_leaf};

/// A boundary proven by the guest to return or to terminate execution.
#[derive(Debug, PartialEq, Eq)]
pub enum Boundary {
    /// Execution continues at the next instruction.
    Resume,
    /// No return is possible.
    Exit,
}

/// A guest transition requiring a build-time patch.
#[derive(Debug, PartialEq, Eq)]
pub enum Transfer {
    /// A raw system call with a statically known number.
    Syscall(u32),
    /// A call through a RIP-relative data slot.
    Import(u64),
}

/// A trap and its original instruction extent, relative to the entry.
#[derive(Debug, PartialEq, Eq)]
pub struct Site {
    /// Offset of the trap.
    pub pc: usize,
    /// Offset of the continuation.
    pub next: usize,
    /// Zero for a syscall, a low guest import slot, or a tagged FS load.
    pub arg: u64,
}

impl Site {
    /// The proven lifted target of a direct call, not an address from guest memory.
    pub fn lifted_target(&self) -> Option<u64> {
        (self.arg >> 62 == 1).then_some(self.arg & !(1 << 62))
    }

    /// Destination GPR and TCB offset for a build-time FS load.
    pub fn fs_read(&self) -> Option<(u8, u8)> {
        (self.arg >> 63 != 0).then_some((((self.arg >> 32) & 15) as u8, self.arg as u8))
    }
}

/// An immutable executable copy. A direct view replaces the corresponding text pages.
#[derive(Debug)]
pub struct Plan {
    /// Original guest entry address.
    pub entry: u64,
    /// Patched instructions up to the proven exit, excluding trailing data.
    pub code: Vec<u8>,
    /// Boundaries sorted by their guest addresses.
    pub sites: Vec<Site>,
    /// Native calls push one return address below the entry stack pointer.
    pub stack_slot: bool,
}

/// Discover one region from its actual entry. Stop at the first unproved edge.
pub fn plan(
    entry: u64,
    text: &[u8],
    classify: impl Fn(Transfer) -> Option<Boundary>,
) -> Result<Plan, String> {
    let mut code = Vec::new();
    let mut sites = Vec::new();
    let mut eax = None;
    let mut leaves = std::collections::BTreeSet::new();
    loop {
        let pc = code.len();
        let stop = || format!("native-x64-unproved-edge: entry {entry:#x} + {pc:#x}");
        let rip = entry.checked_add(pc as u64).ok_or_else(stop)?;
        let relative = |size, disp| {
            rip.checked_add(size)
                .and_then(|n| n.checked_add_signed(i64::from(i32::from_le_bytes(disp))))
                .ok_or_else(stop)
        };
        let (len, arg, boundary) = match &text[pc..] {
            [op @ (0xb8..=0xbb | 0xbd..=0xbf), a, b, c, d, ..] => {
                if *op == 0xb8 {
                    eax = Some(u32::from_le_bytes([*a, *b, *c, *d]));
                }
                code.extend_from_slice(&text[pc..pc + 5]);
                continue;
            }
            [0x48, 0x8d, reg, a, b, c, d, ..] if reg & 0xc7 == 5 && *reg != 0x25 => {
                let addr = u32::try_from(relative(7, [*a, *b, *c, *d])?).map_err(|_| stop())?;
                let dst = reg >> 3;
                if dst == 0 {
                    eax = Some(addr);
                }
                code.push(0xb8 + dst);
                code.extend_from_slice(&addr.to_le_bytes());
                code.extend_from_slice(&[0x90, 0x90]);
                continue;
            }
            [0x31, 0xff | 0xf6 | 0xd2, ..] => {
                code.extend_from_slice(&text[pc..pc + 2]);
                continue;
            }
            [0x48, 0x83, 0xf8, _, ..] | [0x40, 0x0f, 0x95, 0xc7, ..] => {
                code.extend_from_slice(&text[pc..pc + 4]);
                continue;
            }
            [0xe8, a, b, c, d, ..] => {
                let to = relative(5, [*a, *b, *c, *d])?
                    .checked_sub(entry)
                    .ok_or_else(stop)?;
                leaves.insert(usize::try_from(to).map_err(|_| stop())?);
                eax = None;
                code.extend_from_slice(&text[pc..pc + 5]);
                continue;
            }
            [0x0f, 5, ..] => (2, 0, classify(Transfer::Syscall(eax.ok_or_else(stop)?))),
            [0xff, 0x15, a, b, c, d, ..] => {
                let slot = relative(6, [*a, *b, *c, *d])?;
                if slot == 0 {
                    return Err(stop());
                }
                (6, slot, classify(Transfer::Import(slot)))
            }
            _ => return Err(stop()),
        };
        let boundary = boundary.ok_or_else(stop)?;
        eax = None;
        code.extend_from_slice(&[0x0f, 0x0b]);
        code.resize(pc + len, 0xcc);
        sites.push(Site {
            pc,
            next: code.len(),
            arg,
        });
        if boundary == Boundary::Exit {
            let stack_slot = !leaves.is_empty();
            for target in leaves {
                if target < code.len() || target >= text.len() {
                    return Err(stop());
                }
                let mut end = target;
                loop {
                    end += match &text[end..] {
                        [0xc3, ..] => break,
                        [0xb8..=0xbb | 0xbd..=0xbf, _, _, _, _, ..] => 5,
                        [0x48, 0x8b, reg, 0x24, ..] if reg & 0xc7 == 4 && *reg != 0x24 => 4,
                        _ => return Err(stop()),
                    };
                }
                code.resize(target, 0xcc);
                code.extend_from_slice(&text[target..=end]);
            }
            return Ok(Plan {
                entry,
                code,
                sites,
                stack_slot,
            });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn syscall_inside_an_immediate_and_data_after_exit_are_not_sites() {
        let bytes = [0xb8, 0x0f, 5, 0, 0, 0x0f, 5, 0x0f, 5];
        let p = plan(0, &bytes, |t| {
            (t == Transfer::Syscall(0x50f)).then_some(Boundary::Exit)
        })
        .unwrap();
        assert_eq!(p.code, [0xb8, 0x0f, 5, 0, 0, 0x0f, 0x0b]);
        assert_eq!(
            p.sites,
            [Site {
                pc: 5,
                next: 7,
                arg: 0
            }]
        );
    }

    #[test]
    fn direct_leaf_observes_the_original_return_slot() {
        let mut text = [
            0xe8, 8, 0, 0, 0, 0xb8, 60, 0, 0, 0, 15, 5, 0xcc, 0x48, 0x8b, 0x3c, 0x24, 0xc3,
        ];
        let make = |input: &[u8]| {
            plan(0x400000, input, |t| {
                (t == Transfer::Syscall(60)).then_some(Boundary::Exit)
            })
        };
        let p = make(&text).unwrap();
        assert_eq!(&p.code[13..], &text[13..]);
        assert_eq!(&p.code[..5], &text[..5]);
        assert!(make(&text[..17]).is_err());
        text[1] = 1;
        assert!(make(&text).is_err());
        text[1] = 8;
        text[14] = 0x89;
        assert!(make(&text).is_err());
    }

    #[test]
    fn fixed_slot_and_guest_address_do_not_need_identity_memory() {
        let bytes = [
            0x48, 0x8d, 0x35, 0xf9, 0xff, 0xff, 0xff, 0xff, 0x15, 3, 0, 0, 0,
        ];
        let p = plan(0x4000, &bytes, |t| {
            (t == Transfer::Import(0x4010)).then_some(Boundary::Exit)
        })
        .unwrap();
        assert_eq!(&p.code[..7], &[0xbe, 0, 0x40, 0, 0, 0x90, 0x90]);
        assert_eq!(p.sites[0].arg, 0x4010);
        assert!(plan(0x4000, &bytes, |_| Some(Boundary::Resume)).is_err());
    }

    #[test]
    fn mixed_requires_contiguous_register_leaves_and_a_straight_caller() {
        let proof = |code: &[u8], pcs: &[u64]| register_leaf(code, 16, pcs.iter().copied());
        assert!(proof(&[0x8d, 0x3c, 0x3f, 0xc3], &[16, 19]));
        assert!(!proof(&[0x8d, 0x3c, 0x3f, 0xc3], &[16, 18]));
        assert!(!proof(&[0x8d, 0x24, 0x3f, 0xc3], &[16, 19]));
        assert!(!proof(&[0x8b, 0x07, 0xc3], &[16, 18]));
        assert!(!proof(&[0xe8, 0xfb, 0xff, 0xff, 0xff, 0xc3], &[16, 21]));
        assert!(!proof(&[0x89, 0xc0, 0xc2, 8, 0], &[16, 18]));
        let plan = |target, branch| {
            let text = [0xe8, target, 0, 0, 0, branch, 0xf9, 0xff, 0x15, 1, 0, 0, 0];
            outlined_leaves(
                0,
                &text,
                [(0, 0), (5, 0), (7, 0)],
                |_| Some(Boundary::Exit),
                |_, _, _| false,
                &[16].into(),
            )
        };
        assert!(plan(11, 0x75).is_err());
        assert!(plan(12, 0x89).is_err());
        let p = plan(11, 0x89).unwrap();
        assert_eq!(p.sites[0].lifted_target(), Some(16));
        assert_eq!(&p.code[..5], &[15, 11, 0xcc, 0xcc, 0xcc]);
    }

    #[test]
    fn repeated_calls_and_nested_returns_use_only_known_starts() {
        let text = [
            0xb9, 2, 0, 0, 0, 0xe8, 10, 0, 0, 0, 0xff, 0xc9, 0x75, 0xf7, 0xff, 0x15, 1, 0, 0, 0,
            0xe8, 1, 0, 0, 0, 0xc3, 0x83, 0xc0, 1, 0xc3,
        ];
        let starts = [
            (0, 0),
            (5, 0),
            (10, 0),
            (12, 0),
            (14, 0),
            (20, 20),
            (25, 20),
            (26, 26),
            (29, 26),
        ];
        let make = |input: &[u8]| {
            outlined(0, input, starts, |slot| {
                (slot == 21).then_some(Boundary::Exit)
            })
        };
        let p = make(&text).unwrap();
        assert_eq!(&p.code[..14], &text[..14]);
        assert_eq!(&p.code[20..], &text[20..]);
        assert_eq!(p.sites[0].pc, 14);
        let mut bad = text;
        bad[13] = 0xf8;
        assert!(make(&bad).is_err());
        assert!(
            outlined(0, &text, starts[1..].iter().copied(), |_| Some(
                Boundary::Exit
            ))
            .is_err()
        );
        bad = text;
        bad[26] = 0xc3;
        bad[27] = 0x0f;
        bad[28] = 5;
        let gap = make(&bad).unwrap();
        assert_eq!(&gap.code[27..29], &[0xcc, 0xcc]);
    }

    #[test]
    fn thread_pointer_reads_are_patched_without_changing_host_fs() {
        let make = |seg, reg| {
            let text = [
                seg, 0x48, 0x8b, reg, 0x25, 8, 0, 0, 0, 0xff, 0x15, 1, 0, 0, 0,
            ];
            outlined(0, &text, [(0, 0), (9, 0)], |_| Some(Boundary::Exit))
        };
        let p = make(0x64, 0x3c).unwrap();
        assert_eq!(&p.code[..2], &[15, 11]);
        assert_eq!(p.sites[0].next, 9);
        assert_eq!(p.sites[0].fs_read(), Some((7, 8)));
        assert!(make(0x65, 0x3c).is_err());
        assert!(make(0x64, 0x24).is_err());
    }

    #[test]
    fn only_register_sse2_integer_forms_can_run_unconditionally() {
        let make = |opcode, operands| {
            let text = [0x66, 0x0f, opcode, operands, 0xff, 0x15, 1, 0, 0, 0];
            outlined(0, &text, [(0, 0), (4, 0)], |_| Some(Boundary::Exit))
        };
        for opcode in [0x6e, 0x7e, 0xd4, 0xef, 0xfe] {
            assert!(make(opcode, 0xc7).is_ok());
            assert!(make(opcode, 0x07).is_err());
        }
        assert!(make(0x7e, 0xc4).is_err());
        assert!(make(0x53, 0xc7).is_err());
    }

    #[test]
    fn rip_relative_data_needs_explicit_permission() {
        let text = [
            0xc6, 5, 93, 0, 0, 0, b'p', 0x8b, 5, 87, 0, 0, 0, 0xff, 0x15, 1, 0, 0, 0,
        ];
        let starts = [(0, 0), (7, 0), (13, 0)];
        let make = |tracked: bool| {
            outlined_data(
                0,
                &text,
                starts,
                |_| Some(Boundary::Exit),
                |addr, size, store| {
                    addr == 100
                        && if store {
                            size == 1 && !tracked
                        } else {
                            size == 4
                        }
                },
            )
        };
        assert!(make(true).is_err());
        let result = make(false);
        assert_eq!(&result.unwrap().code[..13], &text[..13]);
    }

    #[test]
    fn unknown_transfers_and_state_are_not_native() {
        for bytes in [
            &[0xc3][..],
            &[0xff, 0xd0],
            &[0xeb, 1],
            &[0x0f, 5],
            &[0x64, 0x90],
            &[0x0f, 0x53, 0xc1],
            &[0xb8, 1],
            &[0x0f, 0x31],
        ] {
            assert!(
                plan(0, bytes, |_| Some(Boundary::Exit))
                    .unwrap_err()
                    .contains("native-x64-unproved-edge")
            );
        }
    }
}
