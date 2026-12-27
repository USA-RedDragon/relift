//! The code addresses of a Go program's function table (`.gopclntab`, Go 1.18 and later): every
//! function's entry and the address its recovery resumes at.
//!
//! A panic that a deferred call recovers resumes the function at its `deferreturn` address, the
//! table's offset from the entry: the runtime computes it from the table and jumps there, so no
//! instruction of the program names it. It lies after the function's `ret`, nothing falls into it,
//! and discovery from the entry never reaches it.

use crate::{Machine, Object};

const MAGIC_118: u32 = 0xffff_fff0;
const MAGIC_120: u32 = 0xffff_fff1;

/// The function entries and `deferreturn` addresses the table of `o` names that lie in code,
/// sorted, without duplicates; none when the file has no Go function table.
pub fn targets(o: &Object) -> Vec<u64> {
    let Some(s) = o.sections.iter().find(|s| s.name.ends_with("gopclntab")) else {
        return Vec::new();
    };
    let Some(table) = usize::try_from(s.size).ok().and_then(|n| o.read(s.addr, n)) else {
        return Vec::new();
    };
    let first = o
        .sections
        .iter()
        .filter(|s| s.exec)
        .map(|s| s.addr)
        .min()
        .unwrap_or(0);
    let mut out = parse(table, o.word_size.bytes() as usize, o.bias, first);
    let step = code_alignment(o.machine);
    out.retain(|&a| o.is_code(a) && a % step == 0);
    out.sort_unstable();
    out.dedup();
    out
}

/// The alignment of an instruction address: x86 code has none, the others' instructions are words.
fn code_alignment(machine: Machine) -> u64 {
    match machine {
        Machine::X86 | Machine::X86_64 => 1,
        Machine::Aarch64
        | Machine::Ppc
        | Machine::Ppc64
        | Machine::Arm
        | Machine::Riscv64
        | Machine::Riscv32
        | Machine::Mips32
        | Machine::Mips32El
        | Machine::MipsN32
        | Machine::MipsN32El
        | Machine::Mips64
        | Machine::Mips64El
        | Machine::Other(_) => 4,
    }
}

fn word(b: &[u8], at: usize, n: usize) -> Option<u64> {
    let w = b.get(at..at.checked_add(n)?)?;
    Some(if n == 8 {
        u64::from_le_bytes(w.try_into().ok()?)
    } else {
        u64::from(u32::from_le_bytes(w.try_into().ok()?))
    })
}

/// The addresses `table`, the bytes of a `.gopclntab`, names. The table's text start is a pointer the
/// file holds as linked, so `bias` moves it; a linker that leaves it zero means `first_code`, the address of
/// the first code section, where `runtime.text` is.
fn parse(table: &[u8], ptr: usize, bias: u64, first_code: u64) -> Vec<u64> {
    let magic = word(table, 0, 4).and_then(|m| u32::try_from(m).ok());
    if !matches!(magic, Some(MAGIC_118 | MAGIC_120))
        || table.get(7).map(|&p| usize::from(p)) != Some(ptr)
    {
        return Vec::new();
    }
    let field = |i: usize| word(table, 8 + i * ptr, ptr);
    let (Some(nfunc), Some(text), Some(pcln)) = (field(0), field(2), field(7)) else {
        return Vec::new();
    };
    let (Ok(nfunc), Ok(pcln)) = (usize::try_from(nfunc), usize::try_from(pcln)) else {
        return Vec::new();
    };
    let text = if text == 0 {
        first_code
    } else {
        text.wrapping_add(bias)
    };
    let mut out = Vec::new();
    for i in 0..nfunc {
        let Some(pair) = pcln.checked_add(i * 8) else {
            break;
        };
        let (Some(entry), Some(func)) = (word(table, pair, 4), word(table, pair + 4, 4)) else {
            break;
        };
        let entry = text.wrapping_add(entry);
        out.push(entry);
        let record = usize::try_from(func).ok().and_then(|f| pcln.checked_add(f));
        if let Some(record) = record
            && let Some(defer) = word(table, record + 12, 4).filter(|&d| d != 0)
        {
            out.push(entry.wrapping_add(defer));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn table(ptr: usize, text: u64, funcs: &[(u32, u32)]) -> Vec<u8> {
        let mut t = vec![0u8; 8 + 8 * ptr];
        t[..4].copy_from_slice(&MAGIC_120.to_le_bytes());
        t[6] = 1;
        t[7] = ptr as u8;
        let put = |t: &mut Vec<u8>, i: usize, v: u64| {
            t[8 + i * ptr..8 + (i + 1) * ptr].copy_from_slice(&v.to_le_bytes()[..ptr]);
        };
        put(&mut t, 0, funcs.len() as u64);
        put(&mut t, 2, text);
        let pcln = t.len();
        put(&mut t, 7, pcln as u64);
        let records = pcln + 8 * (funcs.len() + 1);
        for (i, (entry, _)) in funcs.iter().enumerate() {
            t.extend_from_slice(&entry.to_le_bytes());
            t.extend_from_slice(&((records - pcln + i * 32) as u32).to_le_bytes());
        }
        t.extend_from_slice(&[0u8; 8]);
        for (entry, defer) in funcs {
            let mut r = [0u8; 32];
            r[..4].copy_from_slice(&entry.to_le_bytes());
            r[12..16].copy_from_slice(&defer.to_le_bytes());
            t.extend_from_slice(&r);
        }
        t
    }

    #[test]
    fn names_entries_and_the_address_a_recovery_resumes_at() {
        let t = table(8, 0x11000, &[(0, 0), (0x40, 0x74), (0x100, 0)]);
        assert_eq!(parse(&t, 8, 0, 0), [0x11000, 0x11040, 0x110b4, 0x11100]);
        assert_eq!(
            parse(&t, 8, 0x1000, 0),
            [0x12000, 0x12040, 0x120b4, 0x12100]
        );
    }

    #[test]
    fn x86_code_addresses_need_no_alignment() {
        assert_eq!(code_alignment(Machine::X86_64), 1);
        assert_eq!(code_alignment(Machine::X86), 1);
        assert_eq!(code_alignment(Machine::Aarch64), 4);
    }

    #[test]
    fn a_zero_text_start_means_the_first_code_section() {
        let t = table(8, 0, &[(0x40, 0x74)]);
        assert_eq!(parse(&t, 8, 0x1000, 0x11000), [0x11040, 0x110b4]);
    }

    #[test]
    fn reads_a_32_bit_table() {
        let t = table(4, 0x8000, &[(0x20, 0x10)]);
        assert_eq!(parse(&t, 4, 0, 0), [0x8020, 0x8030]);
    }

    #[test]
    fn ignores_another_pointer_size_or_a_bad_magic_or_a_cut_table() {
        let t = table(8, 0x11000, &[(0, 0)]);
        assert!(parse(&t, 4, 0, 0).is_empty());
        let mut bad = t.clone();
        bad[0] = 0x42;
        assert!(parse(&bad, 8, 0, 0).is_empty());
        assert_eq!(parse(&t[..t.len() - 20], 8, 0, 0), [0x11000]);
        assert!(parse(&t[..12], 8, 0, 0).is_empty());
    }
}
