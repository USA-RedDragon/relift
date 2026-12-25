//! EXOS files: modules, each led by a 16-byte header whose first byte is
//! zero and whose second is the module type; the last byte is the header
//! version, zero.

use crate::error::{Error, Result};
use crate::reloc;

/// Bytes in a module header.
pub const HEADER: usize = 16;
/// Where EXOS loads and starts a new application program.
pub const APP_LOAD: u16 = 0x0100;
/// Where EXOS loads an absolute system extension; it is also its entry.
pub const XABS_LOAD: u16 = 0xc00a;

/// A module type, the second byte of the header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ModuleType {
    /// 0: an ASCII file, not a module.
    Ascii,
    /// 2: a user relocatable module.
    UserRelocatable,
    /// 3: several BASIC programs.
    MultiBasic,
    /// 4: one BASIC program.
    Basic,
    /// 5: a new applications program, loaded at 0x0100 and started there.
    Application,
    /// 6: an absolute system extension, loaded at 0xC00A.
    AbsoluteExtension,
    /// 7: a relocatable system extension.
    RelocatableExtension,
    /// 8: an editor document.
    Editor,
    /// 9: a Lisp memory image.
    Lisp,
    /// 10: the end of the file.
    EndOfFile,
    /// 1 or 11 to 255: unused or reserved.
    Other(u8),
}

impl ModuleType {
    /// The type of byte `b`.
    pub fn from_byte(b: u8) -> ModuleType {
        match b {
            0 => ModuleType::Ascii,
            2 => ModuleType::UserRelocatable,
            3 => ModuleType::MultiBasic,
            4 => ModuleType::Basic,
            5 => ModuleType::Application,
            6 => ModuleType::AbsoluteExtension,
            7 => ModuleType::RelocatableExtension,
            8 => ModuleType::Editor,
            9 => ModuleType::Lisp,
            10 => ModuleType::EndOfFile,
            n => ModuleType::Other(n),
        }
    }

    /// The name used in reports, after the EXOS symbol.
    pub fn name(self) -> String {
        match self {
            ModuleType::Ascii => "ascii".into(),
            ModuleType::UserRelocatable => "rel".into(),
            ModuleType::MultiBasic => "xbas".into(),
            ModuleType::Basic => "bas".into(),
            ModuleType::Application => "app".into(),
            ModuleType::AbsoluteExtension => "xabs".into(),
            ModuleType::RelocatableExtension => "xrel".into(),
            ModuleType::Editor => "edit".into(),
            ModuleType::Lisp => "lisp".into(),
            ModuleType::EndOfFile => "eof".into(),
            ModuleType::Other(n) => format!("type-{n}"),
        }
    }
}

/// One module of a file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Module {
    /// Where its header starts in the file.
    pub offset: usize,
    /// The type.
    pub module_type: ModuleType,
    /// Header bytes 2-3: the size of the code once loaded (types 2, 5, 6, 7).
    pub size: u16,
    /// Header bytes 4-5 of a user relocatable module: the initialisation
    /// offset, none for 0xFFFF.
    pub init: Option<u16>,
    /// The bytes after the header that belong to this module.
    pub body: std::ops::Range<usize>,
    /// Relocatable types: the image the bit stream decodes to, loaded at
    /// offset 0, with the offsets of its relocated words.
    pub relocatable: Option<reloc::Decoded>,
}

impl Module {
    /// Where the module's code is loaded and entered, when that is fixed.
    pub fn load(&self) -> Option<u16> {
        match self.module_type {
            ModuleType::Application => Some(APP_LOAD),
            ModuleType::AbsoluteExtension => Some(XABS_LOAD),
            _ => None,
        }
    }
}

/// Whether `bytes` start like a module header.
pub fn is_module(bytes: &[u8]) -> bool {
    bytes.len() >= HEADER && bytes[0] == 0 && bytes[1] != 0
}

/// Read the modules of a file in order, up to and including the end of file
/// module, or up to a module after which EXOS reads no more (an application
/// program starts at once; BASIC, editor and Lisp bodies are not sized by
/// the header and run to the end of the file).
///
/// # Errors
///
/// The file is empty, is ASCII, or a module is cut short.
pub fn modules(bytes: &[u8]) -> Result<Vec<Module>> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    if !is_module(bytes) {
        return Err(Error::Unsupported(
            "an ASCII file, not an EXOS module".into(),
        ));
    }
    let mut out = Vec::new();
    let mut at = 0;
    while at < bytes.len() {
        let h = bytes
            .get(at..at + HEADER)
            .ok_or(Error::Truncated("module header"))?;
        if h[0] != 0 {
            return Err(Error::Unsupported(format!("no module header at {at:#x}")));
        }
        let module_type = ModuleType::from_byte(h[1]);
        let size = u16::from_le_bytes([h[2], h[3]]);
        let init = u16::from_le_bytes([h[4], h[5]]);
        let start = at + HEADER;
        let (end, relocatable, last) = match module_type {
            ModuleType::Application | ModuleType::AbsoluteExtension => {
                let end = start + usize::from(size);
                if end > bytes.len() {
                    return Err(Error::Truncated("module body"));
                }
                (end, None, module_type == ModuleType::Application)
            }
            ModuleType::UserRelocatable | ModuleType::RelocatableExtension => {
                let d = reloc::decode(&bytes[start..])?;
                (start + d.consumed, Some(d), false)
            }
            ModuleType::EndOfFile => (start, None, true),
            _ => (bytes.len(), None, true),
        };
        out.push(Module {
            offset: at,
            module_type,
            size,
            init: (module_type == ModuleType::UserRelocatable && init != 0xffff).then_some(init),
            body: start..end,
            relocatable,
        });
        if last {
            break;
        }
        at = end;
    }
    Ok(out)
}
