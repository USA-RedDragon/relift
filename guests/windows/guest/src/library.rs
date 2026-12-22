//! A closed, nonidentity AMD64 image for a host library (no OS PE merge).

use crate::program::Image;
use relift_guest::{Mapping, ModulePlan};
use std::collections::BTreeMap;

/// Imports the runtime provides itself (`runtime/guests/windows/embed/services.h`),
/// keyed by DLL family and symbol; gate order follows this list.
pub const SERVICES: &[&str] = &[
    "crt!malloc",
    "crt!calloc",
    "crt!free",
    "crt!realloc",
    "crt!_callnewh",
    "crt!memcpy",
    "crt!memmove",
    "crt!memset",
    "crt!memcmp",
    "crt!memchr",
    "crt!strlen",
    "crt!strchr",
    "crt!strncmp",
    "crt!strcmp",
    "crt!_errno",
    "crt!_initterm",
    "crt!_initterm_e",
    "crt!_initialize_onexit_table",
    "crt!_register_onexit_function",
    "crt!_execute_onexit_table",
    "crt!_cexit",
    "crt!_seh_filter_dll",
    "crt!_configure_narrow_argv",
    "crt!_initialize_narrow_environment",
    "crt!getenv",
    "crt!ceilf",
    "crt!abort",
    "crt!terminate",
    "crt!_invalid_parameter_noinfo",
    "crt!_invalid_parameter_noinfo_noreturn",
    "kernel32!FlsAlloc",
    "kernel32!FlsGetValue",
    "kernel32!FlsSetValue",
    "kernel32!FlsFree",
    "kernel32!TlsAlloc",
    "kernel32!TlsGetValue",
    "kernel32!TlsSetValue",
    "kernel32!TlsFree",
    "kernel32!GetCommandLineA",
    "kernel32!GetCommandLineW",
    "kernel32!GetStartupInfoW",
    "kernel32!GetStdHandle",
    "kernel32!GetCPInfo",
    "kernel32!IsValidCodePage",
    "kernel32!GetEnvironmentStringsW",
    "kernel32!FreeEnvironmentStringsW",
    "kernel32!GetACP",
    "kernel32!GetLocaleInfoEx",
    "kernel32!FormatMessageA",
    "kernel32!FormatMessageW",
    "kernel32!GetOEMCP",
    "kernel32!HeapCreate",
    "kernel32!HeapDestroy",
    "kernel32!HeapReAlloc",
    "kernel32!HeapSize",
    "kernel32!InitializeCriticalSectionEx",
    "kernel32!InitializeSRWLock",
    "kernel32!InitializeConditionVariable",
    "kernel32!DecodePointer",
    "kernel32!EncodePointer",
    "kernel32!RaiseException",
    "kernel32!RtlUnwindEx",
    "kernel32!RtlLookupFunctionEntry",
    "kernel32!RtlPcToFileHeader",
    "kernel32!CreateThread",
    "kernel32!CloseHandle",
    "kernel32!CreateMutexA",
    "kernel32!WaitForSingleObject",
    "kernel32!ReleaseMutex",
    "kernel32!CreateFileW",
    "kernel32!CreateProcessW",
    "kernel32!ReadFile",
    "kernel32!GetFileSize",
    "kernel32!GetFileSizeEx",
    "kernel32!GetFileAttributesW",
    "kernel32!SetFilePointerEx",
    "kernel32!FindFirstFileW",
    "kernel32!FindFirstFileExW",
    "kernel32!FindNextFileW",
    "kernel32!FindClose",
    "kernel32!GetFileType",
    "kernel32!GetProcessHeap",
    "kernel32!LocalAlloc",
    "kernel32!LocalFree",
    "kernel32!HeapAlloc",
    "kernel32!HeapFree",
    "kernel32!GetSystemDirectoryW",
    "kernel32!VerSetConditionMask",
    "kernel32!VerifyVersionInfoW",
    "kernel32!GetLastError",
    "kernel32!SetLastError",
    "kernel32!GetCurrentThreadId",
    "kernel32!GetCurrentProcessId",
    "kernel32!GetCurrentProcess",
    "kernel32!IsDebuggerPresent",
    "kernel32!OutputDebugStringA",
    "kernel32!OutputDebugStringW",
    "kernel32!InitializeCriticalSectionAndSpinCount",
    "kernel32!InitializeCriticalSection",
    "kernel32!EnterCriticalSection",
    "kernel32!TryEnterCriticalSection",
    "kernel32!LeaveCriticalSection",
    "kernel32!DeleteCriticalSection",
    "kernel32!AcquireSRWLockExclusive",
    "kernel32!AcquireSRWLockShared",
    "kernel32!TryAcquireSRWLockExclusive",
    "kernel32!TryAcquireSRWLockShared",
    "kernel32!ReleaseSRWLockExclusive",
    "kernel32!ReleaseSRWLockShared",
    "kernel32!InitializeSListHead",
    "kernel32!InterlockedFlushSList",
    "kernel32!InitOnceBeginInitialize",
    "kernel32!InitOnceComplete",
    "kernel32!QueryPerformanceFrequency",
    "kernel32!QueryPerformanceCounter",
    "kernel32!GetSystemTimeAsFileTime",
    "kernel32!FileTimeToSystemTime",
    "kernel32!lstrcmpA",
    "kernel32!GetFullPathNameW",
    "shell32!SHGetFolderPathW",
    "kernel32!IsProcessorFeaturePresent",
    "kernel32!DisableThreadLibraryCalls",
    "kernel32!ExitThread",
    "kernel32!LoadLibraryA",
    "kernel32!LoadLibraryW",
    "kernel32!LoadLibraryExA",
    "kernel32!LoadLibraryExW",
    "kernel32!FreeLibrary",
    "kernel32!GetModuleHandleW",
    "kernel32!GetModuleHandleA",
    "kernel32!GetModuleHandleExA",
    "kernel32!GetModuleHandleExW",
    "kernel32!GetModuleFileNameA",
    "kernel32!GetModuleFileNameW",
    "kernel32!GetProcAddress",
    "crt!sinf",
    "crt!cosf",
    "crt!tanf",
    "crt!atanf",
    "crt!exp2f",
    "crt!log2f",
    "crt!floorf",
    "crt!roundf",
    "crt!log2",
    "crt!floor",
    "crt!powf",
    "kernel32!GetTickCount64",
    "kernel32!WakeAllConditionVariable",
    "kernel32!WakeConditionVariable",
    "kernel32!SleepConditionVariableSRW",
    "kernel32!SleepConditionVariableCS",
    "kernel32!MultiByteToWideChar",
    "kernel32!WideCharToMultiByte",
    "msvcp!IoBufCtor",
    "msvcp!IoBufDtor",
    "msvcp!IoSputn",
    "msvcp!IoPninc",
    "msvcp!IoIosDtor",
    "msvcp!IoSetstate",
    "msvcp!IoIosCtor",
    "msvcp!IoOsfx",
    "msvcp!IoManip",
    "msvcp!IoFloat",
    "msvcp!IoStreamCtor",
    "msvcp!IoStreamDtor",
    "msvcp!IoPrecision",
    "msvcp!IoBufLock",
    "msvcp!IoBufUnlock",
    "msvcp!IoUncaught",
    "msvcp!IoApplyPrecision",
    "msvcp!_Mtx_init_in_situ",
    "msvcp!_Mtx_destroy_in_situ",
    "msvcp!_Mtx_lock",
    "msvcp!PplTaskContext",
    "msvcp!PplGetCurrentThreadId",
    "msvcp!PplCallInContext",
    "msvcp!PplCapture",
    "msvcp!PplLogCancelTask",
    "msvcp!PplLogScheduleTask",
    "msvcp!PplLogTaskCompleted",
    "msvcp!PplLogTaskExecutionCompleted",
    "msvcp!PplLogWorkItemCompleted",
    "msvcp!PplLogWorkItemStarted",
    "msvcp!PplRelease_chore",
    "msvcp!PplReset",
    "msvcp!PplSchedule_chore",
    "msvcp!_Mtx_current_owns",
    "msvcp!_Cnd_init_in_situ",
    "msvcp!_Cnd_broadcast",
    "msvcp!_Cnd_destroy_in_situ",
    "msvcp!ExceptionPtrCreate",
    "msvcp!ExceptionPtrDestroy",
    "msvcp!ExceptionPtrCopy",
    "msvcp!ExceptionPtrAssign",
    "msvcp!ExceptionPtrToBool",
    "msvcp!_Mtx_unlock",
    "crt!getenv_s",
    "crt!wcscpy_s",
    "crt!__std_type_info_destroy_list",
    "crt!__RTDynamicCast",
    "crt!_splitpath_s",
    "crt!strcpy_s",
    "crt!strcat_s",
    "crt!_stricmp",
    "crt!atoi",
    "crt!wcschr",
    "crt!wcsrchr",
    "crt!wcsstr",
    "crt!wcstol",
    "crt!_dupenv_s",
    "crt!_wgetenv_s",
    "crt!_waccess",
    "advapi!RegOpenKeyExA",
    "advapi!RegOpenKeyExW",
    "advapi!RegCloseKey",
    "wintrust!WinVerifyTrust",
    "crypt32!CryptQueryObject",
    "crypt32!CryptMsgGetParam",
    "crypt32!CertFindCertificateInStore",
    "crypt32!CertGetNameStringA",
    "crypt32!CertGetIssuerCertificateFromStore",
    "crypt32!CertFreeCertificateContext",
    "crypt32!CryptMsgClose",
    "crypt32!CertCloseStore",
    "crypt32!CryptDecodeObjectEx",
    "version!GetFileVersionInfoA",
    "version!GetFileVersionInfoExW",
    "version!GetFileVersionInfoSizeA",
    "version!GetFileVersionInfoSizeExW",
    "version!VerQueryValueA",
    "version!VerQueryValueW",
];

/// The service an import names: the CRT (`ucrtbase`, `vcruntime140`, the
/// `api-ms-win-crt-*` sets) or kernel32 (with `kernelbase` and `api-ms-win-core-*`).
#[must_use]
pub fn service_key(dll: &str, symbol: &str) -> Option<String> {
    let dll = dll.to_ascii_lowercase();
    if dll == "vulkan-1.dll" {
        return Some(format!("vulkan!{symbol}"));
    }
    let family = if dll.starts_with("api-ms-win-crt-")
        || matches!(
            dll.as_str(),
            "ucrtbase.dll" | "msvcrt.dll" | "vcruntime140.dll" | "vcruntime140_1.dll"
        ) {
        "crt"
    } else if dll == "shell32.dll" {
        "shell32"
    } else if dll == "crypt32.dll" {
        "crypt32"
    } else if dll == "wintrust.dll" {
        "wintrust"
    } else if dll == "version.dll" {
        "version"
    } else if dll.starts_with("msvcp140") {
        "msvcp"
    } else if dll == "advapi32.dll" || dll.starts_with("api-ms-win-core-registry-") {
        "advapi"
    } else if dll.starts_with("api-ms-win-core-")
        || matches!(dll.as_str(), "kernel32.dll" | "kernelbase.dll")
    {
        "kernel32"
    } else {
        return None;
    };
    let symbol = match (family, symbol) {
        ("msvcp", "??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAA@XZ") => "IoBufCtor",
        ("msvcp", "??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAA@XZ") => "IoBufDtor",
        ("msvcp", "?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QEAA_JPEBD_J@Z") => {
            "IoSputn"
        }
        ("msvcp", "?_Pninc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAAPEADXZ") => "IoPninc",
        ("msvcp", "??1?$basic_ios@DU?$char_traits@D@std@@@std@@UEAA@XZ") => "IoIosDtor",
        ("msvcp", "?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QEAAXH_N@Z") => "IoSetstate",
        ("msvcp", "??0?$basic_ios@DU?$char_traits@D@std@@@std@@IEAA@XZ") => "IoIosCtor",
        ("msvcp", "?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAXXZ") => "IoOsfx",
        (
            "msvcp",
            "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@P6AAEAVios_base@1@AEAV21@@Z@Z",
        ) => "IoManip",
        ("msvcp", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@M@Z") => "IoFloat",
        (
            "msvcp",
            "??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QEAA@PEAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z",
        ) => "IoStreamCtor",
        ("msvcp", "??1?$basic_iostream@DU?$char_traits@D@std@@@std@@UEAA@XZ") => "IoStreamDtor",
        ("msvcp", "?setprecision@std@@YA?AU?$_Smanip@_J@1@_J@Z") => "IoPrecision",
        ("msvcp", "?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ") => "IoBufLock",
        ("msvcp", "?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ") => {
            "IoBufUnlock"
        }
        ("msvcp", "?uncaught_exception@std@@YA_NXZ") => "IoUncaught",
        ("msvcp", "??0task_continuation_context@Concurrency@@AEAA@XZ") => "PplTaskContext",
        ("msvcp", "?GetCurrentThreadId@platform@details@Concurrency@@YAJXZ") => {
            "PplGetCurrentThreadId"
        }
        (
            "msvcp",
            "?_CallInContext@_ContextCallback@details@Concurrency@@QEBAXV?$function@$$A6AXXZ@std@@_N@Z",
        ) => "PplCallInContext",
        ("msvcp", "?_Capture@_ContextCallback@details@Concurrency@@AEAAXXZ") => "PplCapture",
        ("msvcp", "?_LogCancelTask@_TaskEventLogger@details@Concurrency@@QEAAXXZ") => {
            "PplLogCancelTask"
        }
        ("msvcp", "?_LogScheduleTask@_TaskEventLogger@details@Concurrency@@QEAAX_N@Z") => {
            "PplLogScheduleTask"
        }
        ("msvcp", "?_LogTaskCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ") => {
            "PplLogTaskCompleted"
        }
        ("msvcp", "?_LogTaskExecutionCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ") => {
            "PplLogTaskExecutionCompleted"
        }
        ("msvcp", "?_LogWorkItemCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ") => {
            "PplLogWorkItemCompleted"
        }
        ("msvcp", "?_LogWorkItemStarted@_TaskEventLogger@details@Concurrency@@QEAAXXZ") => {
            "PplLogWorkItemStarted"
        }
        ("msvcp", "?_Release_chore@details@Concurrency@@YAXPEAU_Threadpool_chore@12@@Z") => {
            "PplRelease_chore"
        }
        ("msvcp", "?_Reset@_ContextCallback@details@Concurrency@@AEAAXXZ") => "PplReset",
        ("msvcp", "?_Schedule_chore@details@Concurrency@@YAHPEAU_Threadpool_chore@12@@Z") => {
            "PplSchedule_chore"
        }
        ("msvcp", "?__ExceptionPtrCreate@@YAXPEAX@Z") => "ExceptionPtrCreate",
        ("msvcp", "?__ExceptionPtrDestroy@@YAXPEAX@Z") => "ExceptionPtrDestroy",
        ("msvcp", "?__ExceptionPtrCopy@@YAXPEAXPEBX@Z") => "ExceptionPtrCopy",
        ("msvcp", "?__ExceptionPtrAssign@@YAXPEAXPEBX@Z") => "ExceptionPtrAssign",
        ("msvcp", "?__ExceptionPtrToBool@@YA_NPEBX@Z") => "ExceptionPtrToBool",
        _ => symbol,
    };
    Some(format!("{family}!{symbol}")).filter(|k| SERVICES.contains(&k.as_str()))
}

/// Leave the low guard and import range unmapped.
pub const BASE: u64 = 0x10000;

/// Place a DLL and collect its standalone loader obligations.
///
/// # Errors
/// Unsupported relocation, import, TLS or mapping.
pub fn plan(file: Vec<u8>, gates: &BTreeMap<String, u64>) -> Result<(Image, ModulePlan), String> {
    let mut image = Image::parse("library.dll", file)?;
    image.rebase(BASE)?;
    let plan = plan_process(std::slice::from_ref(&image), gates)?;
    Ok((image, plan))
}

/// Combine already placed images into a single process with one TLS vector.
///
/// # Errors
/// Rejects invalid PE images, relocations or unresolved IAT entries.
pub fn plan_process(images: &[Image], gates: &BTreeMap<String, u64>) -> Result<ModulePlan, String> {
    let (first, peers) = images.split_first().ok_or("empty PE process")?;
    let mut threads = ThreadBlock::new(images.len())?;
    let mut root = plan_at(first, gates, &mut threads)?;
    for image in peers {
        let mut peer = plan_at(image, gates, &mut threads)?;
        root.mappings.append(&mut peer.mappings);
        root.provided.append(&mut peer.provided);
    }
    root.tls = threads.bytes;
    root.tp_relative = threads.relative;
    root.provided.sort();
    root.provided.dedup();
    root.mappings.sort_by_key(|m| m.range.start);
    Ok(root)
}

fn plan_at(
    img: &Image,
    gates: &BTreeMap<String, u64>,
    threads: &mut ThreadBlock,
) -> Result<ModulePlan, String> {
    let base = img.base();
    if base < BASE || !base.is_multiple_of(BASE) || base >= 1 << 47 {
        return Err("invalid Win64 image base".into());
    }
    if !img.pe.is_dll() || img.pe.is_managed() {
        return Err("expected native AMD64 DLL".into());
    }
    let alignment = img.pe.section_alignment;
    let high = img
        .pe
        .sections
        .iter()
        .map(|s| u64::from(s.rva) + u64::from(s.mem_size()))
        .max()
        .unwrap_or(0);
    if !alignment.is_power_of_two()
        || high == 0
        || high > i32::MAX as u64
        || high.next_multiple_of(u64::from(alignment)) != u64::from(img.pe.size_of_image)
    {
        return Err("invalid PE image extent or alignment".into());
    }
    for (rva, ty) in img.pe.relocations() {
        if ty != 0 && (ty != 10 || img.pe.at(rva).is_none_or(|v| v.len() < 8)) {
            return Err(format!("unsupported PE relocation {ty} at RVA {rva:#x}"));
        }
    }
    let pe = &img.pe;
    let mut mappings = vec![Mapping {
        range: base..base + pe.headers.len() as u64,
        bytes: pe.headers.clone(),
        writable: false,
        executable: false,
    }];
    for s in &pe.sections {
        let lo = base + u64::from(s.rva);
        let hi = lo + u64::from(s.mem_size());
        if lo == hi {
            continue;
        }
        if hi > base + u64::from(pe.size_of_image) || s.write() && s.exec() {
            return Err(format!("invalid PE section at {lo:#x}"));
        }
        mappings.push(Mapping {
            range: lo..hi,
            bytes: s.raw[..s.raw.len().min(s.mem_size() as usize)].to_vec(),
            writable: s.write(),
            executable: s.exec(),
        });
    }
    mappings.sort_by_key(|m| m.range.start);
    if mappings
        .windows(2)
        .any(|p| p[0].range.end > p[1].range.start)
    {
        return Err("overlapping PE sections".into());
    }
    let mut provided = std::collections::BTreeSet::new();
    let mut gates = gates.clone();
    let mut next = gates
        .values()
        .filter(|&&v| v < BASE)
        .max()
        .map_or(0x1000, |g| g + 4);
    let vulkan: std::collections::BTreeSet<String> = pe
        .imports()
        .into_iter()
        .chain(pe.delay_imports())
        .filter(|i| i.dll.eq_ignore_ascii_case("vulkan-1.dll"))
        .flat_map(|i| i.entries)
        .filter_map(|e| match e.name {
            relift_objfile::pe::ImportName::Name(_, name)
                if !gates.contains_key(&format!("vulkan-1.dll!{name}")) =>
            {
                Some(format!("vulkan!{name}"))
            }
            relift_objfile::pe::ImportName::Name(..) => None,
            relift_objfile::pe::ImportName::Ordinal(_) => None,
        })
        .collect();
    for key in vulkan {
        let symbol = &key["vulkan!".len()..];
        if !symbol.starts_with("vk") || !symbol.bytes().all(|b| b.is_ascii_alphanumeric()) {
            return Err(format!("invalid Vulkan import {symbol}"));
        }
        gates.entry(key).or_insert_with(|| {
            next += 4;
            next - 4
        });
    }
    for import in pe.imports().into_iter().chain(pe.delay_imports()) {
        let dll = import.dll.to_ascii_lowercase();
        for entry in import.entries {
            let symbol = match entry.name {
                relift_objfile::pe::ImportName::Name(_, name) => name,
                relift_objfile::pe::ImportName::Ordinal(n) => format!("#{n}"),
            };
            let name = format!("{dll}!{symbol}");
            let service = service_key(&dll, &symbol);
            let gate = gates
                .get(&name)
                .or_else(|| {
                    let key = service.as_ref()?;
                    provided.insert(key.clone());
                    gates.get(key)
                })
                .ok_or_else(|| format!("unbound PE import {name}"))?;
            let va = base + u64::from(entry.iat);
            let m = mappings
                .iter_mut()
                .find(|m| m.range.contains(&va) && !m.executable)
                .ok_or_else(|| format!("invalid IAT address {va:#x}"))?;
            let offset = (va - m.range.start) as usize;
            m.bytes
                .get_mut(offset..offset + 8)
                .ok_or("truncated IAT slot")?
                .copy_from_slice(&gate.to_le_bytes());
        }
    }
    let init = threads.append(pe, &mut mappings)?;
    let mut exports = BTreeMap::new();
    for export in pe.exports().1 {
        let pc = base + u64::from(export.rva);
        if let Some(name) = export.name
            && export.forward.is_none()
            && img.is_code(pc)
            && exports.insert(name.clone(), pc).is_some()
        {
            return Err(format!("ambiguous PE export {name}"));
        }
    }
    let entry = (pe.entry != 0).then(|| base + u64::from(pe.entry));
    if entry.is_some_and(|pc| !img.is_code(pc)) || init.iter().any(|&pc| !img.is_code(pc)) {
        return Err("invalid PE entry or TLS callback".into());
    }
    Ok(ModulePlan {
        mappings,
        tls: Vec::new(),
        tp_relative: Vec::new(),
        entry,
        provided: provided.into_iter().collect(),
        fini: init.clone(),
        init,
        exports,
    })
}

/// TEB fields a no-CRT image reads through `gs` (`LastErrorValue` at 0x68
/// and the CRT's errno at 0x6c stay zero in the template).
const TEB_SELF: u32 = 0x30;
const TEB_TLS: u32 = 0x58;
/// Keep the slot array beyond LastErrorValue and errno.
const SLOTS: u32 = 0x70;

struct ThreadBlock {
    bytes: Vec<u8>,
    relative: Vec<u32>,
}

impl ThreadBlock {
    fn new(modules: usize) -> Result<Self, String> {
        let end = modules
            .checked_mul(8)
            .and_then(|n| n.checked_add(SLOTS as usize))
            .ok_or("PE TLS vector overflow")?;
        let mut bytes = vec![0; end];
        bytes[TEB_TLS as usize..][..8].copy_from_slice(&u64::from(SLOTS).to_le_bytes());
        Ok(Self {
            bytes,
            relative: vec![TEB_SELF, TEB_TLS],
        })
    }

    fn append(
        &mut self,
        pe: &relift_objfile::pe::Pe,
        mappings: &mut [Mapping],
    ) -> Result<Vec<u64>, String> {
        let Some(t) = pe.tls() else {
            return Ok(Vec::new());
        };
        let align = match (t.characteristics >> 20) & 15 {
            0 => 16,
            n => 1usize << (n - 1),
        }
        .max(16);
        let size = t
            .end
            .checked_sub(t.start)
            .ok_or("invalid PE TLS template")?;
        let data = self.bytes.len().next_multiple_of(align);
        let size = usize::try_from(size).map_err(|_| "invalid PE TLS size")?;
        let bytes = if size == 0 {
            &[][..]
        } else {
            pe.at(pe.rva_of(t.start))
                .and_then(|b| b.get(..size))
                .ok_or("PE TLS template outside the image")?
        };
        let total = size
            .checked_add(t.zero_fill as usize)
            .and_then(|n| n.checked_add(data))
            .ok_or("PE TLS size overflow")?;
        let id = u32::try_from(self.relative.len() - 2).map_err(|_| "too many PE TLS modules")?;
        let slot = id
            .checked_mul(8)
            .and_then(|n| SLOTS.checked_add(n))
            .ok_or("PE TLS slot overflow")?;
        self.bytes
            .try_reserve_exact(total - self.bytes.len())
            .map_err(|_| "cannot allocate PE TLS")?;
        self.bytes.resize(total, 0);
        self.bytes[data..data + size].copy_from_slice(bytes);
        self.bytes[slot as usize..][..8].copy_from_slice(&(data as u64).to_le_bytes());
        self.relative.push(slot);
        let index = mappings
            .iter_mut()
            .find(|m| m.writable && m.range.start <= t.index && t.index + 4 <= m.range.end)
            .ok_or("PE _tls_index outside writable data")?;
        let offset = (t.index - index.range.start) as usize;
        // A zero-initialized _tls_index can be in the unbacked tail of .data.
        if index.bytes.len() < offset + 4 {
            index.bytes.resize(offset + 4, 0);
        }
        index.bytes[offset..offset + 4].copy_from_slice(&id.to_le_bytes());
        Ok(t.callbacks)
    }
}
