//! PE32 and PE32+ images (Windows executables and DLLs) as their loader
//! sees them: headers, sections at their relative virtual addresses, and
//! the data directories a lifter or an image writer needs (imports, delay
//! imports, exports, base relocations, TLS, the exception table, the
//! `/SAFESEH` handler table, resources).
//!
//! A 32-bit (PE32) image's pointer-sized fields (the image base, import
//! thunks, TLS addresses, the stack and heap sizes) are read as 32-bit
//! values and widened. Addresses are relative to the image base (RVAs)
//! unless a field says it is a virtual address.

use crate::{Error, err};

/// `IMAGE_FILE_MACHINE_AMD64`.
pub const MACHINE_AMD64: u16 = 0x8664;
/// `IMAGE_FILE_MACHINE_ARM64`.
pub const MACHINE_ARM64: u16 = 0xAA64;
/// `IMAGE_FILE_MACHINE_I386`.
pub const MACHINE_I386: u16 = 0x014C;
/// `IMAGE_REL_BASED_HIGHLOW`: a 32-bit address.
pub const REL_HIGHLOW: u8 = 3;
/// `IMAGE_REL_BASED_DIR64`: a 64-bit address.
pub const REL_DIR64: u8 = 10;
/// `IMAGE_FILE_DLL` in the file header's characteristics.
pub const FILE_DLL: u16 = 0x2000;
/// `IMAGE_SCN_CNT_CODE`.
pub const SCN_CODE: u32 = 0x20;
/// `IMAGE_SCN_CNT_UNINITIALIZED_DATA`.
pub const SCN_BSS: u32 = 0x80;
/// `IMAGE_SCN_MEM_EXECUTE`.
pub const SCN_EXEC: u32 = 0x2000_0000;
/// `IMAGE_SCN_MEM_READ`.
pub const SCN_READ: u32 = 0x4000_0000;
/// `IMAGE_SCN_MEM_WRITE`.
pub const SCN_WRITE: u32 = 0x8000_0000;

/// The data directory indexes.
pub mod dir {
    /// Exports.
    pub const EXPORT: usize = 0;
    /// Imports.
    pub const IMPORT: usize = 1;
    /// Resources.
    pub const RESOURCE: usize = 2;
    /// The exception table (`.pdata`).
    pub const EXCEPTION: usize = 3;
    /// The certificate table (a file offset, not an RVA).
    pub const SECURITY: usize = 4;
    /// Base relocations.
    pub const BASERELOC: usize = 5;
    /// The debug directory.
    pub const DEBUG: usize = 6;
    /// Thread-local storage.
    pub const TLS: usize = 9;
    /// The load configuration.
    pub const LOAD_CONFIG: usize = 10;
    /// Bound imports.
    pub const BOUND_IMPORT: usize = 11;
    /// The import address table.
    pub const IAT: usize = 12;
    /// Delay-load imports.
    pub const DELAY_IMPORT: usize = 13;
    /// The CLR header of a managed image.
    pub const CLR: usize = 14;
}

/// One section header and its bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Section {
    /// The name (up to eight bytes).
    pub name: String,
    /// The RVA.
    pub rva: u32,
    /// The size in memory.
    pub vsize: u32,
    /// The bytes in the file (may be shorter or longer than `vsize`).
    pub raw: Vec<u8>,
    /// `IMAGE_SCN_*` flags.
    pub characteristics: u32,
}

impl Section {
    /// Whether the section is executable.
    pub fn exec(&self) -> bool {
        self.characteristics & SCN_EXEC != 0
    }

    /// Whether the section is writable.
    pub fn write(&self) -> bool {
        self.characteristics & SCN_WRITE != 0
    }

    /// The size the section takes in memory: `vsize`, or the raw size when
    /// a linker left `vsize` zero.
    pub fn mem_size(&self) -> u32 {
        if self.vsize == 0 {
            u32::try_from(self.raw.len()).unwrap_or(u32::MAX)
        } else {
            self.vsize
        }
    }
}

/// What an import names.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ImportName {
    /// By name, with the hint.
    Name(u16, String),
    /// By ordinal.
    Ordinal(u16),
}

/// One imported function or variable.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ImportEntry {
    /// The RVA of its slot in the import address table.
    pub iat: u32,
    /// What it names.
    pub name: ImportName,
}

/// The imports from one DLL.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The DLL name as the image spells it.
    pub dll: String,
    /// The entries in table order.
    pub entries: Vec<ImportEntry>,
}

/// One export.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Export {
    /// The ordinal (biased).
    pub ordinal: u32,
    /// The name, when the export has one.
    pub name: Option<String>,
    /// The RVA, or 0 for a forwarder.
    pub rva: u32,
    /// The forwarder string (`DLL.name`), for a forwarded export.
    pub forward: Option<String>,
}

/// The TLS directory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Tls {
    /// The template's first byte (VA).
    pub start: u64,
    /// The template's end (VA).
    pub end: u64,
    /// The VA of the module's `_tls_index` variable.
    pub index: u64,
    /// The VA of the zero-terminated callback array.
    pub callbacks_va: u64,
    /// The callbacks (VAs) the array holds.
    pub callbacks: Vec<u64>,
    /// Zero bytes after the template.
    pub zero_fill: u32,
    /// The characteristics word (alignment).
    pub characteristics: u32,
}

/// One entry of the exception table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RuntimeFunction {
    /// The function's first byte (RVA).
    pub begin: u32,
    /// Its end (RVA).
    pub end: u32,
    /// Its `UNWIND_INFO` (RVA); bit 0 set for chained entries in some images.
    pub unwind: u32,
}

/// What an `UNWIND_INFO` names besides the unwind codes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UnwindInfo {
    /// `UNW_FLAG_EHANDLER` or `UNW_FLAG_UHANDLER`: a language handler.
    pub handler: Option<u32>,
    /// The RVA of the handler data that follows the handler RVA.
    pub handler_data: Option<u32>,
    /// The parent entry of a chained `UNWIND_INFO`.
    pub chained: Option<RuntimeFunction>,
}

/// The packed unwind data of an ARM64 `.pdata` entry (flag 1 or 2).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PackedUnwind {
    /// 1: one canonical prolog and epilog; 2: a fragment without prolog or
    /// epilog.
    pub flag: u8,
    /// `RegF`: 0 for no saved FP register, else `RegF + 1` of `d8`..`d15`.
    pub reg_f: u8,
    /// `RegI`: the count of saved `x19`..`x28`.
    pub reg_i: u8,
    /// `H`: the integer argument registers are homed.
    pub h: bool,
    /// `CR`: 0 unchained, 1 unchained with `lr` saved, 2 chained with a
    /// `pacibsp`-signed `lr`, 3 chained.
    pub cr: u8,
    /// The stack the function allocates, in bytes.
    pub frame_size: u32,
}

/// Where an ARM64 `.pdata` entry keeps its unwind description.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Arm64Unwind {
    /// Packed in the entry itself.
    Packed(PackedUnwind),
    /// An `.xdata` record at this RVA.
    Xdata(u32),
    /// A jump island that unwinds like the `.pdata` record at this RVA.
    Link(u32),
}

/// One entry of an ARM64 exception table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Arm64Function {
    /// The first byte of the function or fragment (RVA).
    pub begin: u32,
    /// Its length in bytes (0 for a link record, which gives none).
    pub length: u32,
    /// The unwind description.
    pub unwind: Arm64Unwind,
    /// The entry's raw unwind word.
    pub word: u32,
}

/// One epilog scope of an ARM64 `.xdata` record.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EpilogScope {
    /// The epilog's first byte, relative to the function start.
    pub offset: u32,
    /// The index of the epilog's first unwind code byte.
    pub start_index: u16,
}

/// An ARM64 `.xdata` record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Xdata {
    /// The function length in bytes.
    pub length: u32,
    /// The `X` bit: an exception handler follows the codes.
    pub has_handler: bool,
    /// With the `E` bit, the code index of the one epilog the header packs.
    pub single_epilog: Option<u16>,
    /// The epilog scopes, when the header does not pack a single one.
    pub epilogs: Vec<EpilogScope>,
    /// The unwind code bytes, padding included.
    pub codes: Vec<u8>,
    /// The exception handler (RVA).
    pub handler: Option<u32>,
    /// The RVA of the handler data that follows the handler RVA.
    pub handler_data: Option<u32>,
}

/// The register class a `save_any_reg` code saves.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AnyRegKind {
    /// General registers `x0`..`x30`.
    X,
    /// The low 64 bits of FP registers.
    D,
    /// Full 128-bit FP registers.
    Q,
}

/// One decoded ARM64 unwind code. Offsets and sizes are in bytes; the
/// `_x` forms save with a pre-indexed store at `sp - offset`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Arm64UnwindCode {
    /// `alloc_s`: `sub sp, sp, #size`.
    AllocS(u32),
    /// `save_r19r20_x`: `stp x19, x20, [sp, #-offset]!`.
    SaveR19R20X(u32),
    /// `save_fplr`: `stp x29, lr, [sp, #offset]`.
    SaveFpLr(u32),
    /// `save_fplr_x`: `stp x29, lr, [sp, #-offset]!`.
    SaveFpLrX(u32),
    /// `alloc_m`: `sub sp, sp, #size`.
    AllocM(u32),
    /// `save_regp`: `stp x(reg), x(reg+1), [sp, #offset]`.
    SaveRegP {
        /// The first register number.
        reg: u8,
        /// The offset.
        offset: u32,
    },
    /// `save_regp_x`: `stp x(reg), x(reg+1), [sp, #-offset]!`.
    SaveRegPX {
        /// The first register number.
        reg: u8,
        /// The pre-decrement.
        offset: u32,
    },
    /// `save_reg`: `str x(reg), [sp, #offset]`.
    SaveReg {
        /// The register number.
        reg: u8,
        /// The offset.
        offset: u32,
    },
    /// `save_reg_x`: `str x(reg), [sp, #-offset]!`.
    SaveRegX {
        /// The register number.
        reg: u8,
        /// The pre-decrement.
        offset: u32,
    },
    /// `save_lrpair`: `stp x(reg), lr, [sp, #offset]`.
    SaveLrPair {
        /// The register number.
        reg: u8,
        /// The offset.
        offset: u32,
    },
    /// `save_fregp`: `stp d(reg), d(reg+1), [sp, #offset]`.
    SaveFRegP {
        /// The first register number.
        reg: u8,
        /// The offset.
        offset: u32,
    },
    /// `save_fregp_x`: `stp d(reg), d(reg+1), [sp, #-offset]!`.
    SaveFRegPX {
        /// The first register number.
        reg: u8,
        /// The pre-decrement.
        offset: u32,
    },
    /// `save_freg`: `str d(reg), [sp, #offset]`.
    SaveFReg {
        /// The register number.
        reg: u8,
        /// The offset.
        offset: u32,
    },
    /// `save_freg_x`: `str d(reg), [sp, #-offset]!`.
    SaveFRegX {
        /// The register number.
        reg: u8,
        /// The pre-decrement.
        offset: u32,
    },
    /// `alloc_z`: allocate this many SVE vector lengths.
    AllocZ(u8),
    /// `alloc_l`: `sub sp, sp, #size`.
    AllocL(u32),
    /// `set_fp`: `mov x29, sp`.
    SetFp,
    /// `add_fp`: `add x29, sp, #offset`.
    AddFp(u32),
    /// `nop`: an instruction with no unwind effect.
    Nop,
    /// `end`: the end of the codes (a `ret` in an epilog).
    End,
    /// `end_c`: the end of the codes of the current chained scope.
    EndC,
    /// `save_next`: save the next register pair.
    SaveNext,
    /// `save_any_xreg`, `save_any_dreg`, `save_any_qreg`.
    SaveAnyReg {
        /// The register class.
        kind: AnyRegKind,
        /// The (first) register number.
        reg: u8,
        /// A pair `reg`, `reg + 1`.
        pair: bool,
        /// A pre-indexed store at `sp - offset`.
        writeback: bool,
        /// The offset.
        offset: u32,
    },
    /// `save_zreg`: `z(reg)` at `sp + slot * VL`.
    SaveZReg {
        /// The register number (8..23).
        reg: u8,
        /// The slot in vector lengths.
        slot: u8,
    },
    /// `save_preg`: `p(reg)` at `sp + slot * VL / 8`.
    SavePReg {
        /// The register number.
        reg: u8,
        /// The slot in eighths of a vector length.
        slot: u8,
    },
    /// `save_vg_sm`: `VG` and `SM` at `sp + offset`.
    SaveVgSm(u32),
    /// `MSFT_OP_TRAP_FRAME`.
    TrapFrame,
    /// `MSFT_OP_MACHINE_FRAME`.
    MachineFrame,
    /// `MSFT_OP_CONTEXT`.
    Context,
    /// `MSFT_OP_EC_CONTEXT`.
    EcContext,
    /// `MSFT_OP_CLEAR_UNWOUND_TO_CALL`.
    ClearUnwoundToCall,
    /// `pac_sign_lr`: `pacibsp`.
    PacSignLr,
    /// A reserved code, by its first byte.
    Reserved(u8),
}

/// The byte length of the ARM64 unwind code that starts with `op`.
fn arm64_code_len(op: u8) -> usize {
    match op {
        0x00..=0xBF | 0xE1 | 0xE3..=0xE6 | 0xE8..=0xF7 | 0xFC..=0xFF => 1,
        0xC0..=0xDF | 0xE2 | 0xF8 => 2,
        0xE7 | 0xF9 => 3,
        0xE0 | 0xFA => 4,
        0xFB => 5,
    }
}

/// Decodes an ARM64 unwind code array, stopping at a code cut short.
pub fn arm64_unwind_codes(codes: &[u8]) -> Vec<Arm64UnwindCode> {
    use Arm64UnwindCode as C;
    let mut out = Vec::new();
    let mut i = 0;
    while let Some(&op) = codes.get(i) {
        let n = arm64_code_len(op);
        let Some(b) = codes.get(i..i + n) else {
            break;
        };
        i += n;
        let w = |k: usize| u32::from(b[k]);
        let hi = w(0);
        let lo = if n > 1 { w(1) } else { 0 };
        let two = (hi << 8) | lo;
        let reg = |base: u32, bits: u32| (base + ((two >> 6) & bits)) as u8;
        let z6 = (two & 0x3F) * 8;
        let z6x = ((two & 0x3F) + 1) * 8;
        out.push(match op {
            0x00..=0x1F => C::AllocS(hi * 16),
            0x20..=0x3F => C::SaveR19R20X((hi & 0x1F) * 8),
            0x40..=0x7F => C::SaveFpLr((hi & 0x3F) * 8),
            0x80..=0xBF => C::SaveFpLrX(((hi & 0x3F) + 1) * 8),
            0xC0..=0xC7 => C::AllocM((two & 0x7FF) * 16),
            0xC8..=0xCB => C::SaveRegP {
                reg: reg(19, 0xF),
                offset: z6,
            },
            0xCC..=0xCF => C::SaveRegPX {
                reg: reg(19, 0xF),
                offset: z6x,
            },
            0xD0..=0xD3 => C::SaveReg {
                reg: reg(19, 0xF),
                offset: z6,
            },
            0xD4 | 0xD5 => C::SaveRegX {
                reg: (19 + ((two >> 5) & 0xF)) as u8,
                offset: ((two & 0x1F) + 1) * 8,
            },
            0xD6 | 0xD7 => C::SaveLrPair {
                reg: (19 + 2 * ((two >> 6) & 7)) as u8,
                offset: z6,
            },
            0xD8 | 0xD9 => C::SaveFRegP {
                reg: reg(8, 7),
                offset: z6,
            },
            0xDA | 0xDB => C::SaveFRegPX {
                reg: reg(8, 7),
                offset: z6x,
            },
            0xDC | 0xDD => C::SaveFReg {
                reg: reg(8, 7),
                offset: z6,
            },
            0xDE => C::SaveFRegX {
                reg: (8 + ((lo >> 5) & 7)) as u8,
                offset: ((lo & 0x1F) + 1) * 8,
            },
            0xDF => C::AllocZ(b[1]),
            0xE0 => C::AllocL(((w(1) << 16) | (w(2) << 8) | w(3)) * 16),
            0xE1 => C::SetFp,
            0xE2 => C::AddFp(lo * 8),
            0xE3 => C::Nop,
            0xE4 => C::End,
            0xE5 => C::EndC,
            0xE6 => C::SaveNext,
            0xE7 => save_any(b[1], b[2]),
            0xE8 => C::TrapFrame,
            0xE9 => C::MachineFrame,
            0xEA => C::Context,
            0xEB => C::EcContext,
            0xEC => C::ClearUnwoundToCall,
            0xFC => C::PacSignLr,
            _ => C::Reserved(op),
        });
    }
    out
}

/// Decodes the two operand bytes of a `save_any_reg` (`0xE7`) code.
fn save_any(b1: u8, b2: u8) -> Arm64UnwindCode {
    use Arm64UnwindCode as C;
    if b1 & 0x80 != 0 {
        return C::Reserved(0xE7);
    }
    let pair = b1 & 0x40 != 0;
    let writeback = b1 & 0x20 != 0;
    let o = u32::from(b2 & 0x3F);
    let kind = match b2 >> 6 {
        0 => AnyRegKind::X,
        1 => AnyRegKind::D,
        2 => AnyRegKind::Q,
        _ => {
            let slot = (((b1 >> 5) & 3) << 6) | (b2 & 0x3F);
            let r = b1 & 0xF;
            return match (b1 & 0x10 != 0, r) {
                (false, _) => C::SaveZReg { reg: r + 8, slot },
                (true, 0) => C::SaveVgSm(u32::from(slot) * 8),
                (true, 1..=3) => C::Reserved(0xE7),
                (true, _) => C::SavePReg { reg: r, slot },
            };
        }
    };
    let scale = if pair || writeback || kind == AnyRegKind::Q {
        16
    } else {
        8
    };
    C::SaveAnyReg {
        kind,
        reg: b1 & 0x1F,
        pair,
        writeback,
        offset: o * scale,
    }
}

/// What an ARM64EC code map range holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CodeKind {
    /// Native ARM64 code.
    Arm64,
    /// ARM64EC code.
    Arm64ec,
    /// x64 code.
    Amd64,
}

/// One range of an ARM64EC code map.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CodeRange {
    /// The first byte (RVA).
    pub start: u32,
    /// The length in bytes.
    pub length: u32,
    /// What the range holds.
    pub kind: CodeKind,
}

/// One entry of the ARM64EC code-ranges-to-entry-points table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EntryRange {
    /// The range's first byte (RVA).
    pub start: u32,
    /// Its end (RVA).
    pub end: u32,
    /// The entry point x64 callers reach for it (RVA).
    pub entry: u32,
}

/// One entry of the ARM64EC redirection metadata.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Redirection {
    /// The redirected function (RVA).
    pub source: u32,
    /// Where it goes (RVA).
    pub destination: u32,
}

/// `IMAGE_ARM64EC_METADATA`, the CHPE metadata of an ARM64EC or ARM64X
/// image. Every field but the version and counts is an RVA.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Arm64ecMetadata {
    /// The structure version.
    pub version: u32,
    /// The code map.
    pub code_map: u32,
    /// The code map's entry count.
    pub code_map_count: u32,
    /// The code-ranges-to-entry-points table.
    pub code_ranges_to_entry_points: u32,
    /// The redirection metadata.
    pub redirection_metadata: u32,
    /// `__os_arm64x_dispatch_call_no_redirect`.
    pub dispatch_call_no_redirect: u32,
    /// `__os_arm64x_dispatch_ret`.
    pub dispatch_ret: u32,
    /// `__os_arm64x_dispatch_call`.
    pub dispatch_call: u32,
    /// `__os_arm64x_dispatch_icall`.
    pub dispatch_icall: u32,
    /// `__os_arm64x_dispatch_icall_cfg`.
    pub dispatch_icall_cfg: u32,
    /// The alternate entry point.
    pub alternate_entry_point: u32,
    /// The auxiliary import address table.
    pub auxiliary_iat: u32,
    /// The code-ranges-to-entry-points entry count.
    pub code_ranges_to_entry_points_count: u32,
    /// The redirection metadata entry count.
    pub redirection_metadata_count: u32,
    /// `GetX64InformationFunctionPointer`.
    pub get_x64_information_function_pointer: u32,
    /// `SetX64InformationFunctionPointer`.
    pub set_x64_information_function_pointer: u32,
    /// The extra exception table of x64 entries.
    pub extra_rfe_table: u32,
    /// Its size in bytes.
    pub extra_rfe_table_size: u32,
    /// `__os_arm64x_dispatch_fptr`.
    pub dispatch_fptr: u32,
    /// The copy of the auxiliary import address table.
    pub auxiliary_iat_copy: u32,
    /// Version 2: the auxiliary delay-load import address table.
    pub auxiliary_delayload_iat: Option<u32>,
    /// Version 2: its copy.
    pub auxiliary_delayload_iat_copy: Option<u32>,
    /// Version 2: `HybridImageInfoBitfield`.
    pub hybrid_image_info_bitfield: Option<u32>,
}

/// What an ARM64X dynamic relocation does to the bytes at its RVA when the
/// loader switches the image to its ARM64EC view.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Arm64xFixup {
    /// Clear this many bytes.
    ZeroFill(u8),
    /// Store these bytes.
    Value(Vec<u8>),
    /// Add this to the 32-bit word.
    Delta(i32),
}

/// One ARM64X dynamic relocation.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Arm64xReloc {
    /// The patched bytes (RVA).
    pub rva: u32,
    /// The patch.
    pub fixup: Arm64xFixup,
}

/// `IMAGE_DYNAMIC_RELOCATION_ARM64X`.
pub const DYNAMIC_RELOCATION_ARM64X: u64 = 6;

/// Reads the ARM64X fixup blocks of one dynamic relocation.
fn arm64x_blocks(b: &[u8], out: &mut Vec<Arm64xReloc>) {
    let mut at = 0usize;
    while at + 8 <= b.len() {
        let (Some(page), Some(size)) = (u32_at(b, at), u32_at(b, at + 4)) else {
            break;
        };
        let size = size as usize;
        let Some(block) = b.get(at..at.saturating_add(size)).filter(|_| size >= 8) else {
            break;
        };
        let e = |i: usize| u16_at(block, 8 + 2 * i);
        let n = (size - 8) / 2;
        let mut i = 0;
        while i < n {
            let Some(r) = e(i) else { break };
            let arg = r >> 14;
            let rva = page.wrapping_add(u32::from(r & 0xFFF));
            let (fixup, len) = match (r >> 12) & 3 {
                0 => (Arm64xFixup::ZeroFill(1 << arg), 1),
                1 => {
                    let sz = 1usize << arg;
                    let Some(v) = block.get(10 + 2 * i..10 + 2 * i + sz) else {
                        break;
                    };
                    (Arm64xFixup::Value(v.to_vec()), 1 + sz.div_ceil(2))
                }
                2 => {
                    let Some(d) = e(i + 1) else { break };
                    let mut d = i32::from(d) * if arg & 2 != 0 { 8 } else { 4 };
                    if arg & 1 != 0 {
                        d = -d;
                    }
                    (Arm64xFixup::Delta(d), 2)
                }
                _ => break,
            };
            out.push(Arm64xReloc { rva, fixup });
            i += len;
            if i < n && e(i) == Some(0) {
                i += 1;
            }
        }
        at += size;
    }
}

/// A PE32 or PE32+ image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Pe {
    /// `IMAGE_FILE_MACHINE_*`.
    pub machine: u16,
    /// Whether the optional header is PE32 (32-bit pointers) rather than
    /// PE32+.
    pub pe32: bool,
    /// The file header's characteristics.
    pub characteristics: u16,
    /// The preferred base.
    pub image_base: u64,
    /// The size of the image in memory.
    pub size_of_image: u32,
    /// The size of the headers.
    pub size_of_headers: u32,
    /// Section alignment.
    pub section_alignment: u32,
    /// File alignment.
    pub file_alignment: u32,
    /// The entry point (RVA, 0 for none).
    pub entry: u32,
    /// The subsystem.
    pub subsystem: u16,
    /// `IMAGE_DLLCHARACTERISTICS_*`.
    pub dll_characteristics: u16,
    /// Stack and heap reserve and commit sizes.
    pub stack_heap: [u64; 4],
    /// The data directories as (RVA, size).
    pub dirs: Vec<(u32, u32)>,
    /// The bytes of the headers.
    pub headers: Vec<u8>,
    /// The sections.
    pub sections: Vec<Section>,
    /// Offset of the optional header in `headers`.
    pub opt_offset: usize,
}

fn u16_at(b: &[u8], o: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(o..o + 2)?.try_into().ok()?))
}

fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(o..o + 4)?.try_into().ok()?))
}

fn u64_at(b: &[u8], o: usize) -> Option<u64> {
    Some(u64::from_le_bytes(b.get(o..o + 8)?.try_into().ok()?))
}

/// Whether `bytes` start like a PE image (an MZ header pointing at `PE\0\0`).
pub fn is_pe(bytes: &[u8]) -> bool {
    bytes.starts_with(b"MZ")
        && u32_at(bytes, 0x3C)
            .and_then(|o| bytes.get(o as usize..o as usize + 4))
            .is_some_and(|s| s == b"PE\0\0")
}

impl Pe {
    /// Reads a PE32 or PE32+ image.
    ///
    /// # Errors
    ///
    /// Not a PE file, neither PE32 nor PE32+, or a header points outside
    /// the file.
    pub fn parse(b: &[u8]) -> Result<Pe, Error> {
        let bad = || Error("truncated PE header".into());
        if !is_pe(b) {
            return err("not a PE image");
        }
        let pe = u32_at(b, 0x3C).ok_or_else(bad)? as usize;
        let fh = pe + 4;
        let machine = u16_at(b, fh).ok_or_else(bad)?;
        let nsec = usize::from(u16_at(b, fh + 2).ok_or_else(bad)?);
        let opt_size = usize::from(u16_at(b, fh + 16).ok_or_else(bad)?);
        let characteristics = u16_at(b, fh + 18).ok_or_else(bad)?;
        let opt = fh + 20;
        let st = opt.checked_add(opt_size).ok_or_else(bad)?;
        let header = b.get(opt..st).ok_or_else(bad)?;
        let pe32 = match u16_at(header, 0) {
            Some(0x20B) => false,
            Some(0x10B) => true,
            _ => return err("neither a PE32 nor a PE32+ image"),
        };
        let word = |o: usize| -> Option<u64> {
            if pe32 {
                u32_at(header, o).map(u64::from)
            } else {
                u64_at(header, o)
            }
        };
        let entry = u32_at(header, 16).ok_or_else(bad)?;
        let image_base = if pe32 { word(28) } else { word(24) }.ok_or_else(bad)?;
        let section_alignment = u32_at(header, 32).ok_or_else(bad)?;
        let file_alignment = u32_at(header, 36).ok_or_else(bad)?;
        let size_of_image = u32_at(header, 56).ok_or_else(bad)?;
        let size_of_headers = u32_at(header, 60).ok_or_else(bad)?;
        let subsystem = u16_at(header, 68).ok_or_else(bad)?;
        let dll_characteristics = u16_at(header, 70).ok_or_else(bad)?;
        let size = if pe32 { 4 } else { 8 };
        let mut stack_heap = [0u64; 4];
        for (i, v) in stack_heap.iter_mut().enumerate() {
            *v = word(72 + size * i).ok_or_else(bad)?;
        }
        let dirs_at = 72 + 4 * size + 8;
        let ndirs = u32_at(header, dirs_at - 4).ok_or_else(bad)? as usize;
        if ndirs > (header.len() - dirs_at) / 8 {
            return Err(bad());
        }
        let mut dirs = Vec::with_capacity(16);
        for i in 0..16 {
            if i < ndirs {
                let o = dirs_at + 8 * i;
                dirs.push((
                    u32_at(header, o).ok_or_else(bad)?,
                    u32_at(header, o + 4).ok_or_else(bad)?,
                ));
            } else {
                dirs.push((0, 0));
            }
        }
        let table_end = st.checked_add(40 * nsec).ok_or_else(bad)?;
        let table = b.get(st..table_end).ok_or_else(bad)?;
        let mut sections = Vec::with_capacity(nsec);
        for s in table.as_chunks::<40>().0 {
            let name_b = &s[..8];
            let end = name_b.iter().position(|&c| c == 0).unwrap_or(8);
            let name = String::from_utf8_lossy(&name_b[..end]).into_owned();
            let vsize = u32_at(s, 8).ok_or_else(bad)?;
            let rva = u32_at(s, 12).ok_or_else(bad)?;
            let raw_size = u32_at(s, 16).ok_or_else(bad)? as usize;
            let raw_off = u32_at(s, 20).ok_or_else(bad)? as usize;
            let chars = u32_at(s, 36).ok_or_else(bad)?;
            let raw = if raw_size == 0 || chars & SCN_BSS != 0 && raw_off == 0 {
                Vec::new()
            } else {
                raw_off
                    .checked_add(raw_size)
                    .and_then(|end| b.get(raw_off..end))
                    .ok_or_else(|| Error(format!("section {name} lies outside the file")))?
                    .to_vec()
            };
            sections.push(Section {
                name,
                rva,
                vsize,
                raw,
                characteristics: chars,
            });
        }
        let hsize = (size_of_headers as usize).min(b.len());
        Ok(Pe {
            machine,
            pe32,
            characteristics,
            image_base,
            size_of_image,
            size_of_headers,
            section_alignment,
            file_alignment,
            entry,
            subsystem,
            dll_characteristics,
            stack_heap,
            dirs,
            headers: b[..hsize].to_vec(),
            sections,
            opt_offset: opt,
        })
    }

    /// Whether the image is a DLL.
    pub fn is_dll(&self) -> bool {
        self.characteristics & FILE_DLL != 0
    }

    /// The image as the loader lays it out: headers and sections at their
    /// RVAs, `size_of_image` bytes, zero elsewhere.
    pub fn image(&self) -> Vec<u8> {
        let mut m = vec![0u8; self.size_of_image as usize];
        let h = self.headers.len().min(m.len());
        m[..h].copy_from_slice(&self.headers[..h]);
        for s in &self.sections {
            let n = s.raw.len().min(s.mem_size() as usize);
            let at = s.rva as usize;
            if at < m.len() {
                let n = n.min(m.len() - at);
                m[at..at + n].copy_from_slice(&s.raw[..n]);
            }
        }
        m
    }

    /// The bytes at `rva` to the end of its section (or of the headers).
    pub fn at(&self, rva: u32) -> Option<&[u8]> {
        if (rva as usize) < self.headers.len() && rva < self.size_of_headers {
            return self.headers.get(rva as usize..);
        }
        self.sections.iter().find_map(|s| {
            let off = rva.checked_sub(s.rva)?;
            (off < s.mem_size()).then(|| s.raw.get(off as usize..).unwrap_or(&[]))
        })
    }

    fn u32_rva(&self, rva: u32) -> Option<u32> {
        u32_at(self.at(rva)?, 0)
    }

    fn u64_rva(&self, rva: u32) -> Option<u64> {
        u64_at(self.at(rva)?, 0)
    }

    /// The size of a pointer in the image: 4 for PE32, 8 for PE32+.
    pub fn ptr_size(&self) -> u32 {
        if self.pe32 { 4 } else { 8 }
    }

    /// The offset of the image base field in [`Pe::headers`].
    pub fn image_base_offset(&self) -> usize {
        self.opt_offset + if self.pe32 { 28 } else { 24 }
    }

    /// The pointer-sized value at `rva`, widened to 64 bits.
    pub fn ptr_rva(&self, rva: u32) -> Option<u64> {
        if self.pe32 {
            self.u32_rva(rva).map(u64::from)
        } else {
            self.u64_rva(rva)
        }
    }

    fn str_rva(&self, rva: u32) -> Option<String> {
        let b = self.at(rva)?;
        let n = b.iter().position(|&c| c == 0)?;
        Some(String::from_utf8_lossy(&b[..n]).into_owned())
    }

    /// The RVA of virtual address `va` (zero when it lies below the base).
    pub fn rva_of(&self, va: u64) -> u32 {
        u32::try_from(va.wrapping_sub(self.image_base)).unwrap_or(0)
    }

    fn thunk_list(&self, lookup: u32, iat: u32) -> Vec<ImportEntry> {
        let mut out = Vec::new();
        let first = if lookup != 0 { lookup } else { iat };
        let step = self.ptr_size();
        let ordinal = 1u64 << (8 * step - 1);
        for i in 0u32.. {
            let Some(v) = self.ptr_rva(first + step * i) else {
                break;
            };
            if v == 0 {
                break;
            }
            let name = if v & ordinal != 0 {
                ImportName::Ordinal((v & 0xFFFF) as u16)
            } else {
                let r = (v & 0x7FFF_FFFF) as u32;
                let hint = self.at(r).and_then(|b| u16_at(b, 0)).unwrap_or(0);
                ImportName::Name(hint, self.str_rva(r + 2).unwrap_or_default())
            };
            out.push(ImportEntry {
                iat: iat + step * i,
                name,
            });
        }
        out
    }

    /// The import directory.
    pub fn imports(&self) -> Vec<Import> {
        let (rva, _) = self.dirs[dir::IMPORT];
        let mut out = Vec::new();
        if rva == 0 {
            return out;
        }
        for i in 0u32.. {
            let d = rva + 20 * i;
            let (Some(lookup), Some(name), Some(iat)) =
                (self.u32_rva(d), self.u32_rva(d + 12), self.u32_rva(d + 16))
            else {
                break;
            };
            if name == 0 && iat == 0 {
                break;
            }
            out.push(Import {
                dll: self.str_rva(name).unwrap_or_default(),
                entries: self.thunk_list(lookup, iat),
            });
        }
        out
    }

    /// The delay-load import directory (RVA-based descriptors).
    pub fn delay_imports(&self) -> Vec<Import> {
        let (rva, _) = self.dirs[dir::DELAY_IMPORT];
        let mut out = Vec::new();
        if rva == 0 {
            return out;
        }
        for i in 0u32.. {
            let d = rva + 32 * i;
            let (Some(name), Some(iat), Some(int)) = (
                self.u32_rva(d + 4),
                self.u32_rva(d + 12),
                self.u32_rva(d + 16),
            ) else {
                break;
            };
            if name == 0 {
                break;
            }
            out.push(Import {
                dll: self.str_rva(name).unwrap_or_default(),
                entries: self.thunk_list(int, iat),
            });
        }
        out
    }

    /// The export directory: its DLL name and exports.
    pub fn exports(&self) -> (Option<String>, Vec<Export>) {
        let (rva, size) = self.dirs[dir::EXPORT];
        if rva == 0 {
            return (None, Vec::new());
        }
        let g = |o| self.u32_rva(rva + o).unwrap_or(0);
        let name = self.str_rva(g(12));
        let base = g(16);
        let (nfun, nnames) = (g(20), g(24));
        let (funs, names, ords) = (g(28), g(32), g(36));
        let mut by_index: Vec<Option<String>> = vec![None; nfun as usize];
        for i in 0..nnames {
            let ord = self
                .at(ords + 2 * i)
                .and_then(|b| u16_at(b, 0))
                .unwrap_or(u16::MAX);
            if let Some(slot) = by_index.get_mut(usize::from(ord)) {
                *slot = self.u32_rva(names + 4 * i).and_then(|r| self.str_rva(r));
            }
        }
        let mut out = Vec::new();
        for (i, n) in by_index.into_iter().enumerate() {
            let f = self.u32_rva(funs + 4 * i as u32).unwrap_or(0);
            if f == 0 {
                continue;
            }
            let fwd = f >= rva && f < rva + size;
            out.push(Export {
                ordinal: base + i as u32,
                name: n,
                rva: if fwd { 0 } else { f },
                forward: if fwd { self.str_rva(f) } else { None },
            });
        }
        (name, out)
    }

    /// The base relocations as (RVA, type).
    pub fn relocations(&self) -> Vec<(u32, u8)> {
        let (rva, size) = self.dirs[dir::BASERELOC];
        let mut out = Vec::new();
        let mut at = 0u32;
        while at + 8 <= size {
            let (Some(page), Some(len)) = (self.u32_rva(rva + at), self.u32_rva(rva + at + 4))
            else {
                break;
            };
            if len < 8 {
                break;
            }
            for k in 0..(len - 8) / 2 {
                let e = self
                    .at(rva + at + 8 + 2 * k)
                    .and_then(|b| u16_at(b, 0))
                    .unwrap_or(0);
                let ty = (e >> 12) as u8;
                if ty != 0 {
                    out.push((page + u32::from(e & 0xFFF), ty));
                }
            }
            at += len;
        }
        out
    }

    /// The TLS directory.
    pub fn tls(&self) -> Option<Tls> {
        let (rva, _) = self.dirs[dir::TLS];
        if rva == 0 {
            return None;
        }
        let p = self.ptr_size();
        let q = |i: u32| self.ptr_rva(rva + p * i).unwrap_or(0);
        let callbacks_va = q(3);
        let mut callbacks = Vec::new();
        if callbacks_va != 0 {
            let r = self.rva_of(callbacks_va);
            for i in 0u32..256 {
                match self.ptr_rva(r + p * i) {
                    Some(0) | None => break,
                    Some(v) => callbacks.push(v),
                }
            }
        }
        Some(Tls {
            start: q(0),
            end: q(1),
            index: q(2),
            callbacks_va,
            callbacks,
            zero_fill: self.u32_rva(rva + 4 * p).unwrap_or(0),
            characteristics: self.u32_rva(rva + 4 * p + 4).unwrap_or(0),
        })
    }

    /// The `/SAFESEH` table of a 32-bit image's load configuration: the
    /// RVAs of the only functions the system's dispatcher accepts as SEH
    /// handlers (`SEHandlerTable`, `SEHandlerCount`). `None` when the image
    /// is not PE32 or its load configuration has no table, which the
    /// dispatcher reads as "any handler in the image".
    pub fn safe_seh_handlers(&self) -> Option<Vec<u32>> {
        let (rva, _) = self.dirs[dir::LOAD_CONFIG];
        if !self.pe32 || rva == 0 {
            return None;
        }
        let size = self.u32_rva(rva)?;
        if size < 0x48 {
            return None;
        }
        let table = self.u32_rva(rva + 0x40)?;
        let count = self.u32_rva(rva + 0x44)?;
        if table == 0 || count > 0x10_0000 {
            return None;
        }
        let at = self.rva_of(u64::from(table));
        (0..count).map(|i| self.u32_rva(at + 4 * i)).collect()
    }

    /// The exception table. For an image whose table holds ARM64 entries
    /// (see [`Pe::pdata_is_arm64`]) the ends come from
    /// [`Pe::arm64_functions`] and `unwind` is the raw unwind word.
    pub fn runtime_functions(&self) -> Vec<RuntimeFunction> {
        if self.pdata_is_arm64() {
            return self
                .arm64_functions()
                .into_iter()
                .map(|f| RuntimeFunction {
                    begin: f.begin,
                    end: f.begin.saturating_add(f.length),
                    unwind: f.word,
                })
                .filter(|f| f.begin != 0 && f.end > f.begin)
                .collect();
        }
        self.x64_functions(self.dirs[dir::EXCEPTION])
    }

    /// Whether the exception table holds 8-byte ARM64 entries: an ARM64 or
    /// ARM64X image, or an ARM64EC image (an x64 header with CHPE metadata).
    pub fn pdata_is_arm64(&self) -> bool {
        match self.machine {
            MACHINE_ARM64 => true,
            MACHINE_AMD64 => self.arm64ec_metadata().is_some(),
            _ => false,
        }
    }

    fn x64_functions(&self, (rva, size): (u32, u32)) -> Vec<RuntimeFunction> {
        (0..size / 12)
            .filter_map(|i| {
                let o = rva + 12 * i;
                Some(RuntimeFunction {
                    begin: self.u32_rva(o)?,
                    end: self.u32_rva(o + 4)?,
                    unwind: self.u32_rva(o + 8)?,
                })
            })
            .filter(|f| f.begin != 0 && f.end > f.begin)
            .collect()
    }

    /// The handler and chain of the `UNWIND_INFO` at `rva`.
    pub fn unwind_info(&self, rva: u32) -> Option<UnwindInfo> {
        let b = self.at(rva & !1)?;
        let flags = b.first()? >> 3;
        let count = u32::from(*b.get(2)?);
        let tail = (rva & !1) + 4 + 2 * (count + (count & 1));
        let mut info = UnwindInfo {
            handler: None,
            handler_data: None,
            chained: None,
        };
        if flags & 4 != 0 {
            info.chained = Some(RuntimeFunction {
                begin: self.u32_rva(tail)?,
                end: self.u32_rva(tail + 4)?,
                unwind: self.u32_rva(tail + 8)?,
            });
        } else if flags & 3 != 0 {
            info.handler = Some(self.u32_rva(tail)?);
            info.handler_data = Some(tail + 4);
        }
        Some(info)
    }

    /// The ARM64 exception table: 8-byte entries of a start RVA and an
    /// unwind word, up to the first entry outside the image. Entries with a
    /// zero start are skipped. The length of an
    /// `.xdata` entry is the record's, or 0 when the record is unreadable.
    pub fn arm64_functions(&self) -> Vec<Arm64Function> {
        let (rva, size) = self.dirs[dir::EXCEPTION];
        (0..size / 8)
            .map_while(|i| {
                let o = rva.checked_add(8 * i)?;
                Some((self.u32_rva(o)?, self.u32_rva(o.checked_add(4)?)?))
            })
            .filter(|&(begin, _)| begin != 0)
            .map(|(begin, word)| {
                let (length, unwind) = match word & 3 {
                    0 => (
                        self.u32_rva(word).map_or(0, |h| (h & 0x3_FFFF) * 4),
                        Arm64Unwind::Xdata(word),
                    ),
                    3 => (0, Arm64Unwind::Link(word & !3)),
                    flag => (
                        ((word >> 2) & 0x7FF) * 4,
                        Arm64Unwind::Packed(PackedUnwind {
                            flag: flag as u8,
                            reg_f: ((word >> 13) & 7) as u8,
                            reg_i: ((word >> 16) & 0xF) as u8,
                            h: (word >> 20) & 1 != 0,
                            cr: ((word >> 21) & 3) as u8,
                            frame_size: (word >> 23) * 16,
                        }),
                    ),
                };
                Arm64Function {
                    begin,
                    length,
                    unwind,
                    word,
                }
            })
            .collect()
    }

    /// The ARM64 `.xdata` record at `rva`; `None` when it is cut short or
    /// its version is not 0.
    pub fn arm64_xdata(&self, rva: u32) -> Option<Xdata> {
        let b = self.at(rva)?;
        let h = u32_at(b, 0)?;
        if (h >> 18) & 3 != 0 {
            return None;
        }
        let has_handler = (h >> 20) & 1 != 0;
        let packed_epilog = (h >> 21) & 1 != 0;
        let (mut epilogs_n, mut words, mut at) = ((h >> 22) & 0x1F, h >> 27, 4usize);
        if h >> 22 == 0 {
            let x = u32_at(b, 4)?;
            epilogs_n = x & 0xFFFF;
            words = (x >> 16) & 0xFF;
            at = 8;
        }
        let mut epilogs = Vec::new();
        let single_epilog = if packed_epilog {
            Some(epilogs_n as u16)
        } else {
            for _ in 0..epilogs_n {
                let s = u32_at(b, at)?;
                epilogs.push(EpilogScope {
                    offset: (s & 0x3_FFFF) * 4,
                    start_index: (s >> 22) as u16,
                });
                at += 4;
            }
            None
        };
        let n = words as usize * 4;
        let codes = b.get(at..at + n)?.to_vec();
        at += n;
        let (handler, handler_data) = if has_handler {
            (
                Some(u32_at(b, at)?),
                Some(rva.checked_add(u32::try_from(at + 4).ok()?)?),
            )
        } else {
            (None, None)
        };
        Some(Xdata {
            length: (h & 0x3_FFFF) * 4,
            has_handler,
            single_epilog,
            epilogs,
            codes,
            handler,
            handler_data,
        })
    }

    /// The load configuration directory's bytes, cut to the `Size` its
    /// first word gives (as the loader reads it).
    fn load_config(&self) -> Option<&[u8]> {
        let (rva, _) = self.dirs[dir::LOAD_CONFIG];
        if rva == 0 {
            return None;
        }
        let b = self.at(rva)?;
        let size = u32_at(b, 0)? as usize;
        Some(&b[..size.min(b.len())])
    }

    /// The ARM64EC CHPE metadata the load configuration points at
    /// (`CHPEMetadataPointer`, a VA at offset `0xC8`).
    pub fn arm64ec_metadata(&self) -> Option<Arm64ecMetadata> {
        let va = u64_at(self.load_config()?, 0xC8)?;
        if va == 0 {
            return None;
        }
        let b = self.at(self.rva_of(va))?;
        let w = |i: usize| u32_at(b, 4 * i);
        let version = w(0)?;
        let v2 = |i| if version >= 2 { w(i) } else { None };
        Some(Arm64ecMetadata {
            version,
            code_map: w(1)?,
            code_map_count: w(2)?,
            code_ranges_to_entry_points: w(3)?,
            redirection_metadata: w(4)?,
            dispatch_call_no_redirect: w(5)?,
            dispatch_ret: w(6)?,
            dispatch_call: w(7)?,
            dispatch_icall: w(8)?,
            dispatch_icall_cfg: w(9)?,
            alternate_entry_point: w(10)?,
            auxiliary_iat: w(11)?,
            code_ranges_to_entry_points_count: w(12)?,
            redirection_metadata_count: w(13)?,
            get_x64_information_function_pointer: w(14)?,
            set_x64_information_function_pointer: w(15)?,
            extra_rfe_table: w(16)?,
            extra_rfe_table_size: w(17)?,
            dispatch_fptr: w(18)?,
            auxiliary_iat_copy: w(19)?,
            auxiliary_delayload_iat: v2(20),
            auxiliary_delayload_iat_copy: v2(21),
            hybrid_image_info_bitfield: v2(22),
        })
    }

    fn pairs(&self, rva: u32, count: u32, stride: u32) -> Vec<[u32; 3]> {
        (0..count)
            .map_while(|i| {
                let o = rva.checked_add(i.checked_mul(stride)?)?;
                let b = self.at(o)?;
                Some([
                    u32_at(b, 0)?,
                    u32_at(b, 4)?,
                    if stride > 8 { u32_at(b, 8)? } else { 0 },
                ])
            })
            .collect()
    }

    /// The ARM64EC code map: which ranges hold ARM64, ARM64EC or x64 code.
    pub fn arm64ec_code_map(&self) -> Vec<CodeRange> {
        let Some(m) = self.arm64ec_metadata() else {
            return Vec::new();
        };
        self.pairs(m.code_map, m.code_map_count, 8)
            .into_iter()
            .filter_map(|[s, length, _]| {
                let kind = match s & 3 {
                    0 => CodeKind::Arm64,
                    1 => CodeKind::Arm64ec,
                    2 => CodeKind::Amd64,
                    _ => return None,
                };
                Some(CodeRange {
                    start: s & !3,
                    length,
                    kind,
                })
            })
            .collect()
    }

    /// The ARM64EC code-ranges-to-entry-points table.
    pub fn arm64ec_entry_ranges(&self) -> Vec<EntryRange> {
        let Some(m) = self.arm64ec_metadata() else {
            return Vec::new();
        };
        self.pairs(
            m.code_ranges_to_entry_points,
            m.code_ranges_to_entry_points_count,
            12,
        )
        .into_iter()
        .map(|[start, end, entry]| EntryRange { start, end, entry })
        .collect()
    }

    /// The ARM64EC redirection metadata.
    pub fn arm64ec_redirections(&self) -> Vec<Redirection> {
        let Some(m) = self.arm64ec_metadata() else {
            return Vec::new();
        };
        self.pairs(m.redirection_metadata, m.redirection_metadata_count, 8)
            .into_iter()
            .map(|[source, destination, _]| Redirection {
                source,
                destination,
            })
            .collect()
    }

    /// The x64 entries of the CHPE metadata's extra exception table.
    pub fn extra_rfe_functions(&self) -> Vec<RuntimeFunction> {
        self.arm64ec_metadata()
            .map(|m| self.x64_functions((m.extra_rfe_table, m.extra_rfe_table_size)))
            .unwrap_or_default()
    }

    /// The dynamic value relocation table: its version and the bytes after
    /// its header, from `DynamicValueRelocTableOffset` (`0xE0`) in section
    /// `DynamicValueRelocTableSection` (`0xE4`, 1-based).
    fn dvrt(&self) -> Option<(u32, &[u8])> {
        let lc = self.load_config()?;
        let off = u32_at(lc, 0xE0)?;
        let sec = usize::from(u16_at(lc, 0xE4)?);
        let s = self.sections.get(sec.checked_sub(1)?)?;
        let b = s.raw.get(off as usize..)?;
        let version = u32_at(b, 0)?;
        let size = u32_at(b, 4)? as usize;
        Some((version, b.get(8..8usize.checked_add(size)?)?))
    }

    /// The ARM64X dynamic relocations: the patches that turn the native
    /// view of an ARM64X image into its ARM64EC view.
    pub fn arm64x_relocations(&self) -> Vec<Arm64xReloc> {
        let mut out = Vec::new();
        let Some((version, b)) = self.dvrt() else {
            return out;
        };
        let mut at = 0usize;
        while at < b.len() {
            let (symbol, body, next) = match version {
                1 => {
                    let (Some(sym), Some(n)) = (u64_at(b, at), u32_at(b, at + 8)) else {
                        break;
                    };
                    let start = at + 12;
                    (sym, start, start.checked_add(n as usize))
                }
                2 => {
                    let (Some(hs), Some(n), Some(sym)) =
                        (u32_at(b, at), u32_at(b, at + 4), u64_at(b, at + 8))
                    else {
                        break;
                    };
                    if hs < 24 {
                        break;
                    }
                    let start = at.saturating_add(hs as usize);
                    (sym, start, start.checked_add(n as usize))
                }
                _ => break,
            };
            let Some(end) = next.filter(|&e| e <= b.len()) else {
                break;
            };
            if symbol == DYNAMIC_RELOCATION_ARM64X {
                arm64x_blocks(&b[body..end], &mut out);
            }
            at = end;
        }
        out
    }

    /// The image as [`Pe::image`] lays it out, with the ARM64X dynamic
    /// relocations applied: the ARM64EC view. `None` when the image has no
    /// ARM64X relocations.
    pub fn arm64x_ec_view(&self) -> Option<Vec<u8>> {
        let relocs = self.arm64x_relocations();
        if relocs.is_empty() {
            return None;
        }
        let mut m = self.image();
        for r in relocs {
            let at = r.rva as usize;
            match r.fixup {
                Arm64xFixup::ZeroFill(n) => {
                    if let Some(d) = m.get_mut(at..at + usize::from(n)) {
                        d.fill(0);
                    }
                }
                Arm64xFixup::Value(v) => {
                    if let Some(d) = m.get_mut(at..at + v.len()) {
                        d.copy_from_slice(&v);
                    }
                }
                Arm64xFixup::Delta(n) => {
                    if let Some(d) = m.get_mut(at..at + 4) {
                        let old = u32::from_le_bytes([d[0], d[1], d[2], d[3]]);
                        d.copy_from_slice(&old.wrapping_add_signed(n).to_le_bytes());
                    }
                }
            }
        }
        Some(m)
    }

    /// The CLR header's directory, when the image is managed.
    pub fn is_managed(&self) -> bool {
        self.dirs[dir::CLR].0 != 0
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A minimal PE32+ image: one code section with `ret`, one import of
    /// `k.dll!F`, an export `E`, a TLS directory with one callback, one
    /// exception entry and one base relocation.
    pub(crate) fn tiny() -> Vec<u8> {
        let mut f = vec![0u8; 0xC00];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        f[fh..fh + 2].copy_from_slice(&MACHINE_AMD64.to_le_bytes());
        f[fh + 2..fh + 4].copy_from_slice(&2u16.to_le_bytes());
        f[fh + 16..fh + 18].copy_from_slice(&240u16.to_le_bytes());
        f[fh + 18..fh + 20].copy_from_slice(&0x22u16.to_le_bytes());
        let o = fh + 20;
        f[o..o + 2].copy_from_slice(&0x20Bu16.to_le_bytes());
        f[o + 16..o + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 24..o + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        f[o + 32..o + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 36..o + 40].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 56..o + 60].copy_from_slice(&0x3000u32.to_le_bytes());
        f[o + 60..o + 64].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 68..o + 70].copy_from_slice(&3u16.to_le_bytes());
        f[o + 108..o + 112].copy_from_slice(&16u32.to_le_bytes());
        let d = |f: &mut Vec<u8>, i: usize, rva: u32, size: u32| {
            f[o + 112 + 8 * i..o + 116 + 8 * i].copy_from_slice(&rva.to_le_bytes());
            f[o + 116 + 8 * i..o + 120 + 8 * i].copy_from_slice(&size.to_le_bytes());
        };
        d(&mut f, dir::IMPORT, 0x2000, 40);
        d(&mut f, dir::EXPORT, 0x2100, 40);
        d(&mut f, dir::TLS, 0x2200, 40);
        d(&mut f, dir::EXCEPTION, 0x2300, 12);
        d(&mut f, dir::BASERELOC, 0x2400, 12);
        let st = o + 240;
        let sec = |f: &mut Vec<u8>, i: usize, name: &[u8], rva: u32, off: u32, ch: u32| {
            let s = st + 40 * i;
            f[s..s + name.len()].copy_from_slice(name);
            f[s + 8..s + 12].copy_from_slice(&0x1000u32.to_le_bytes());
            f[s + 12..s + 16].copy_from_slice(&rva.to_le_bytes());
            f[s + 16..s + 20]
                .copy_from_slice(&(if i == 0 { 0x200u32 } else { 0x800 }).to_le_bytes());
            f[s + 20..s + 24].copy_from_slice(&off.to_le_bytes());
            f[s + 36..s + 40].copy_from_slice(&ch.to_le_bytes());
        };
        sec(
            &mut f,
            0,
            b".text",
            0x1000,
            0x200,
            SCN_CODE | SCN_EXEC | SCN_READ,
        );
        sec(&mut f, 1, b".rdata", 0x2000, 0x400, SCN_READ | SCN_WRITE);
        f[0x200] = 0xC3;
        f[0x201] = 0xC3;
        let put32 = |f: &mut Vec<u8>, rva: u32, v: u32| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + 4].copy_from_slice(&v.to_le_bytes());
        };
        let put64 = |f: &mut Vec<u8>, rva: u32, v: u64| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + 8].copy_from_slice(&v.to_le_bytes());
        };
        let puts = |f: &mut Vec<u8>, rva: u32, s: &[u8]| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + s.len()].copy_from_slice(s);
        };
        put32(&mut f, 0x2000, 0x2040);
        put32(&mut f, 0x2000 + 12, 0x2060);
        put32(&mut f, 0x2000 + 16, 0x2050);
        put64(&mut f, 0x2040, 0x2070);
        put64(&mut f, 0x2050, 0x2070);
        puts(&mut f, 0x2060, b"k.dll\0");
        puts(&mut f, 0x2072, b"F\0");
        put32(&mut f, 0x2100 + 12, 0x2180);
        put32(&mut f, 0x2100 + 16, 1);
        put32(&mut f, 0x2100 + 20, 1);
        put32(&mut f, 0x2100 + 24, 1);
        put32(&mut f, 0x2100 + 28, 0x2140);
        put32(&mut f, 0x2100 + 32, 0x2150);
        put32(&mut f, 0x2100 + 36, 0x2160);
        put32(&mut f, 0x2140, 0x1001);
        put32(&mut f, 0x2150, 0x2190);
        puts(&mut f, 0x2180, b"t.dll\0");
        puts(&mut f, 0x2190, b"E\0");
        put64(&mut f, 0x2200, 0x1_4000_2280);
        put64(&mut f, 0x2208, 0x1_4000_2288);
        put64(&mut f, 0x2210, 0x1_4000_2290);
        put64(&mut f, 0x2218, 0x1_4000_22A0);
        put64(&mut f, 0x22A0, 0x1_4000_1001);
        put32(&mut f, 0x2300, 0x1000);
        put32(&mut f, 0x2304, 0x1001);
        put32(&mut f, 0x2308, 0x2320);
        put32(&mut f, 0x2320, 0x0000_0009);
        put32(&mut f, 0x2324, 0x1001);
        put32(&mut f, 0x2400, 0x2000);
        put32(&mut f, 0x2404, 12);
        put32(&mut f, 0x2408, 0x0000_A050);
        f
    }

    /// A minimal PE32 (i386) image at base 0x40_0000: one code section with
    /// `ret`, an import of `k.dll!F` and one by ordinal 7, a TLS directory
    /// with one callback, a `/SAFESEH` table naming one handler and one
    /// `HIGHLOW` base relocation.
    pub(crate) fn tiny32() -> Vec<u8> {
        let mut f = vec![0u8; 0xC00];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        f[fh..fh + 2].copy_from_slice(&MACHINE_I386.to_le_bytes());
        f[fh + 2..fh + 4].copy_from_slice(&2u16.to_le_bytes());
        f[fh + 16..fh + 18].copy_from_slice(&224u16.to_le_bytes());
        f[fh + 18..fh + 20].copy_from_slice(&0x0102u16.to_le_bytes());
        let o = fh + 20;
        f[o..o + 2].copy_from_slice(&0x10Bu16.to_le_bytes());
        f[o + 16..o + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 28..o + 32].copy_from_slice(&0x40_0000u32.to_le_bytes());
        f[o + 32..o + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 36..o + 40].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 56..o + 60].copy_from_slice(&0x3000u32.to_le_bytes());
        f[o + 60..o + 64].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 68..o + 70].copy_from_slice(&3u16.to_le_bytes());
        f[o + 72..o + 76].copy_from_slice(&0x20_0000u32.to_le_bytes());
        f[o + 76..o + 80].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 92..o + 96].copy_from_slice(&16u32.to_le_bytes());
        let d = |f: &mut Vec<u8>, i: usize, rva: u32, size: u32| {
            f[o + 96 + 8 * i..o + 100 + 8 * i].copy_from_slice(&rva.to_le_bytes());
            f[o + 100 + 8 * i..o + 104 + 8 * i].copy_from_slice(&size.to_le_bytes());
        };
        d(&mut f, dir::IMPORT, 0x2000, 40);
        d(&mut f, dir::TLS, 0x2200, 24);
        d(&mut f, dir::BASERELOC, 0x2400, 12);
        d(&mut f, dir::LOAD_CONFIG, 0x2500, 0x48);
        let st = o + 224;
        let sec = |f: &mut Vec<u8>, i: usize, name: &[u8], rva: u32, off: u32, ch: u32| {
            let s = st + 40 * i;
            f[s..s + name.len()].copy_from_slice(name);
            f[s + 8..s + 12].copy_from_slice(&0x1000u32.to_le_bytes());
            f[s + 12..s + 16].copy_from_slice(&rva.to_le_bytes());
            f[s + 16..s + 20]
                .copy_from_slice(&(if i == 0 { 0x200u32 } else { 0x800 }).to_le_bytes());
            f[s + 20..s + 24].copy_from_slice(&off.to_le_bytes());
            f[s + 36..s + 40].copy_from_slice(&ch.to_le_bytes());
        };
        sec(
            &mut f,
            0,
            b".text",
            0x1000,
            0x200,
            SCN_CODE | SCN_EXEC | SCN_READ,
        );
        sec(&mut f, 1, b".rdata", 0x2000, 0x400, SCN_READ | SCN_WRITE);
        f[0x200] = 0xC3;
        f[0x201] = 0xC3;
        let put32 = |f: &mut Vec<u8>, rva: u32, v: u32| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + 4].copy_from_slice(&v.to_le_bytes());
        };
        let puts = |f: &mut Vec<u8>, rva: u32, s: &[u8]| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + s.len()].copy_from_slice(s);
        };
        put32(&mut f, 0x2000, 0x2040);
        put32(&mut f, 0x2000 + 12, 0x2060);
        put32(&mut f, 0x2000 + 16, 0x2050);
        put32(&mut f, 0x2040, 0x2070);
        put32(&mut f, 0x2044, 0x8000_0007);
        put32(&mut f, 0x2050, 0x2070);
        put32(&mut f, 0x2054, 0x8000_0007);
        puts(&mut f, 0x2060, b"k.dll\0");
        puts(&mut f, 0x2072, b"F\0");
        put32(&mut f, 0x2200, 0x40_2280);
        put32(&mut f, 0x2204, 0x40_2288);
        put32(&mut f, 0x2208, 0x40_2290);
        put32(&mut f, 0x220C, 0x40_22A0);
        put32(&mut f, 0x2210, 0x10);
        put32(&mut f, 0x22A0, 0x40_1001);
        put32(&mut f, 0x2400, 0x2000);
        put32(&mut f, 0x2404, 12);
        put32(&mut f, 0x2408, 0x0000_3050);
        put32(&mut f, 0x2500, 0x48);
        put32(&mut f, 0x2540, 0x40_2560);
        put32(&mut f, 0x2544, 1);
        put32(&mut f, 0x2560, 0x1001);
        f
    }

    #[test]
    fn reads_every_directory_of_a_small_pe32_image() {
        let pe = Pe::parse(&tiny32()).expect("parses");
        assert!(pe.pe32);
        assert_eq!(pe.ptr_size(), 4);
        assert_eq!(pe.machine, MACHINE_I386);
        assert_eq!(pe.image_base, 0x40_0000);
        assert_eq!(pe.image_base_offset(), pe.opt_offset + 28);
        assert_eq!(pe.entry, 0x1000);
        assert_eq!(pe.stack_heap[..2], [0x20_0000, 0x1000]);
        assert_eq!(pe.dirs[dir::BASERELOC], (0x2400, 12));
        let imp = pe.imports();
        assert_eq!(imp.len(), 1);
        assert_eq!(imp[0].dll, "k.dll");
        assert_eq!(imp[0].entries.len(), 2);
        assert_eq!(imp[0].entries[0].iat, 0x2050);
        assert_eq!(imp[0].entries[0].name, ImportName::Name(0, "F".into()));
        assert_eq!(imp[0].entries[1].iat, 0x2054);
        assert_eq!(imp[0].entries[1].name, ImportName::Ordinal(7));
        let tls = pe.tls().expect("tls");
        assert_eq!(tls.start, 0x40_2280);
        assert_eq!(tls.index, 0x40_2290);
        assert_eq!(tls.callbacks, vec![0x40_1001]);
        assert_eq!(tls.zero_fill, 0x10);
        assert_eq!(pe.relocations(), vec![(0x2050, REL_HIGHLOW)]);
        assert_eq!(pe.safe_seh_handlers(), Some(vec![0x1001]));
        assert!(pe.runtime_functions().is_empty());
    }

    #[test]
    fn a_pe32_plus_image_has_no_safeseh_table() {
        let pe = Pe::parse(&tiny()).expect("parses");
        assert!(!pe.pe32);
        assert_eq!(pe.safe_seh_handlers(), None);
        assert_eq!(pe.image_base_offset(), pe.opt_offset + 24);
    }

    #[test]
    fn an_unknown_optional_header_magic_is_refused() {
        let mut f = tiny32();
        f[0x98..0x9A].copy_from_slice(&0x107u16.to_le_bytes());
        assert!(Pe::parse(&f).is_err());
    }

    #[test]
    fn directories_must_fit_the_optional_header() {
        let mut f = tiny();
        let pe = u32_at(&f, 0x3c).unwrap() as usize;
        f[pe + 6..pe + 8].copy_from_slice(&0u16.to_le_bytes());
        f[pe + 20..pe + 22].copy_from_slice(&112u16.to_le_bytes());
        assert!(Pe::parse(&f).is_err());
    }

    #[test]
    fn initialized_sections_must_fit_the_file() {
        let mut f = tiny();
        f.pop();
        assert!(Pe::parse(&f).is_err());
    }

    #[test]
    fn reads_every_directory_of_a_small_image() {
        let f = tiny();
        assert!(is_pe(&f));
        let pe = Pe::parse(&f).expect("parses");
        assert_eq!(pe.machine, MACHINE_AMD64);
        assert_eq!(pe.image_base, 0x1_4000_0000);
        assert_eq!(pe.entry, 0x1000);
        assert!(pe.sections[0].exec());
        let img = pe.image();
        assert_eq!(img.len(), 0x3000);
        assert_eq!(img[0x1000], 0xC3);
        let imp = pe.imports();
        assert_eq!(imp.len(), 1);
        assert_eq!(imp[0].dll, "k.dll");
        assert_eq!(imp[0].entries[0].iat, 0x2050);
        assert_eq!(imp[0].entries[0].name, ImportName::Name(0, "F".into()));
        let (name, ex) = pe.exports();
        assert_eq!(name.as_deref(), Some("t.dll"));
        assert_eq!(ex[0].name.as_deref(), Some("E"));
        assert_eq!(ex[0].rva, 0x1001);
        let tls = pe.tls().expect("tls");
        assert_eq!(tls.callbacks, vec![0x1_4000_1001]);
        assert_eq!(tls.index, 0x1_4000_2290);
        let rf = pe.runtime_functions();
        assert_eq!(rf.len(), 1);
        let ui = pe.unwind_info(rf[0].unwind).expect("unwind");
        assert_eq!(ui.handler, Some(0x1001));
        assert_eq!(pe.relocations(), vec![(0x2050, 10)]);
        assert!(Pe::parse(b"MZ").is_err());
    }
}
