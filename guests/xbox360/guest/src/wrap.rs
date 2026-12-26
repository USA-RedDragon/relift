//! Wraps a test program built by an ELF toolchain (clang for big-endian
//! ppc64, no libc) as a XEX with [`relift_xbox360_formats::synth`]: the
//! loadable segments become the PE sections, the function symbols the
//! `.pdata` table, and the symbols the caller names become thunk imports in
//! place (the program links each 16-byte stub with its record word itself).
//! The program's TOC (`.got` plus 0x8000 in the 64-bit ELF ABI) is given
//! back for [`crate::program::Program::toc`].

use relift_xbox360_formats::synth::{self, ImportSpec};

/// A wrapped program.
#[derive(Debug, Clone)]
pub struct Wrapped {
    /// The XEX2 file.
    pub xex: Vec<u8>,
    /// The program's TOC, when it has a `.got`.
    pub toc: Option<u32>,
}

/// Wraps `elf`, binding each `(symbol, import)` of `imports` as a thunk
/// import at the symbol's address.
///
/// # Errors
///
/// The ELF is malformed, a named symbol is missing, or the XEX cannot be
/// written.
pub fn wrap_elf(
    elf: &[u8],
    imports: &[(&str, ImportSpec)],
) -> Result<Wrapped, relift_xbox360_formats::Error> {
    let mut spec = synth::from_elf(elf, false)?;
    let symbols = synth::elf_symbols(elf)?;
    for (name, import) in imports {
        let at = symbols
            .iter()
            .find(|s| s.name == *name && s.value != 0)
            .ok_or_else(|| {
                relift_xbox360_formats::Error::Format(format!("no symbol {name} for an import"))
            })?
            .value as u32;
        spec.placed.push((import.clone(), at));
    }
    let thunks: Vec<u32> = spec.placed.iter().map(|(_, a)| *a).collect();
    spec.functions = synth::elf_functions(elf, &thunks)?;
    let toc = synth::elf_section_addr(elf, ".got")?.map(|g| (g + 0x8000) as u32);
    Ok(Wrapped {
        xex: synth::build(&spec)?.bytes,
        toc,
    })
}
