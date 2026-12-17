//! The program as the runtime's macOS layer takes it (`runtime/guests/macos/macos.h`):
//! `program.c` with the executable's segments and file, the shared cache it
//! runs on, the lifted units and `main`.

use std::fmt::Write as _;

use relift_objfile::macho::MachO;

/// One file of the program description: its name in the C directory and
/// its bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProgramFile {
    /// The file name, relative to the C directory.
    pub name: String,
    /// The contents.
    pub bytes: Vec<u8>,
}

/// What `program.c` says beyond the executable itself.
pub struct Description<'a> {
    /// The program's name, for reports.
    pub name: &'a str,
    /// The guest path of the executable.
    pub exec_path: &'a str,
    /// The host path of the shared cache's main file.
    pub cache_path: &'a str,
    /// The host path of the Mac's feature-flags object the import stored.
    pub feature_flags_path: &'a str,
    /// The cache's UUID.
    pub cache_uuid: [u8; 16],
    /// The lifted code's lowest address and the address after its highest.
    pub code: (u64, u64),
    /// The C symbols of the lifted units.
    pub units: &'a [String],
    /// The program's identity for hot-loaded units.
    pub image_id: [u8; 32],
    /// The dynamic linker the kernel maps (`/usr/lib/dyld`, the slice the
    /// build lifts), its file, and how far above its linked address it loads.
    pub dyld: (&'a MachO, &'a [u8], u64),
    /// The code ranges of an x86_64 program, guest `[lo, hi)` per image,
    /// for the dispatch table's code windows; empty for arm64.
    pub code_ranges: &'a [(u64, u64)],
    /// Whether the program is the x86_64 slice (the runtime's x64 layer).
    pub x64: bool,
}

fn c_string(s: &str) -> String {
    let mut o = String::from("\"");
    for c in s.chars() {
        match c {
            '"' => o.push_str("\\\""),
            '\\' => o.push_str("\\\\"),
            c if c.is_ascii_graphic() || c == ' ' => o.push(c),
            _ => o.push('?'),
        }
    }
    o.push('"');
    o
}

fn bytes_c(b: &[u8]) -> String {
    b.iter()
        .map(|x| format!("0x{x:02x}"))
        .collect::<Vec<_>>()
        .join(", ")
}

/// Writes the segment table `name` of `m` moved up by `bias`; returns its
/// length.
fn segments_c(t: &mut String, name: &str, m: &MachO, bias: u64) -> usize {
    let segs: Vec<_> = m
        .segment_commands
        .iter()
        .filter(|s| s.vmsize > 0 && s.maxprot != 0)
        .collect();
    let _ = writeln!(t, "static const rl_macos_segment {name}[] = {{");
    for s in &segs {
        let _ = writeln!(
            t,
            "    {{ UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#x}), {}u }},",
            s.vmaddr.wrapping_add(bias),
            s.vmsize,
            s.fileoff,
            s.filesize,
            s.initprot
        );
    }
    t.push_str("};\n");
    segs.len()
}

/// `program.c` for the executable `m` whose file is `file`, and the file's
/// blob (`program.bin` and its `.c`).
pub fn program_files(m: &MachO, file: &[u8], d: &Description<'_>) -> Vec<ProgramFile> {
    let mut t = String::from(if d.x64 {
        "#include <stdint.h>\n#include <relift/finish.h>\n#include \"macos.h\"\n#include \"x64.h\"\n"
    } else {
        "#include <stdint.h>\n#include <relift/finish.h>\n#include \"macos.h\"\n#include \"arm64.h\"\n"
    });
    for u in d.units {
        let _ = writeln!(t, "extern const rl_unit {u};");
    }
    t.push_str("static const rl_unit *const units[] = {");
    for u in d.units {
        let _ = write!(t, " &{u},");
    }
    if d.units.is_empty() {
        t.push_str(" 0");
    }
    t.push_str(
        " };\nextern const uint8_t rl_macos_file[];\nextern const uint8_t rl_macos_dyld[];\n",
    );
    let segs = segments_c(&mut t, "segments", m, 0);
    if !d.code_ranges.is_empty() {
        t.push_str("static const uint64_t code_ranges[] = {");
        for (lo, hi) in d.code_ranges {
            let _ = write!(t, " UINT64_C({lo:#x}), UINT64_C({hi:#x}),");
        }
        t.push_str(" };\n");
    }
    let (dm, dfile, bias) = d.dyld;
    let dsegs = segments_c(&mut t, "dyld_segments", dm, bias);
    let _ = write!(
        t,
        "static const uint8_t cache_uuid[16] = {{ {} }};\nstatic const uint8_t image_id[32] = {{ {} }};\n\
         const rl_macos_program rl_program = {{\n    .name = {},\n    .exec_path = {},\n    .file = rl_macos_file,\n\
         \x20   .file_size = UINT64_C({:#x}),\n    .segments = segments,\n    .segment_count = {}u,\n\
         \x20   .header = UINT64_C({:#x}),\n    .cache_path = {},\n    .feature_flags_path = {},\n    .cache_uuid = cache_uuid,\n\
         \x20   .code_lo = UINT64_C({:#x}),\n    .code_hi = UINT64_C({:#x}),\n    .units = units,\n\
         \x20   .unit_count = {}u,\n    .image_id = image_id,\n    .dyld = rl_macos_dyld,\n\
         \x20   .dyld_size = UINT64_C({:#x}),\n    .dyld_segments = dyld_segments,\n    .dyld_segment_count = {}u,\n\
         \x20   .dyld_entry = UINT64_C({:#x}),\n{}}};\nRL_TEXT_BOUNDS_DEFINE()\n\
         int main(int argc, char **argv)\n{{\n{}    return rl_finish_main(rl_macos_main(&rl_program, argc, argv));\n}}\n",
        bytes_c(&d.cache_uuid),
        bytes_c(&d.image_id),
        c_string(d.name),
        c_string(d.exec_path),
        file.len(),
        segs,
        m.header_address(),
        c_string(d.cache_path),
        c_string(d.feature_flags_path),
        d.code.0,
        d.code.1,
        d.units.len(),
        dfile.len(),
        dsegs,
        dm.object.entry.wrapping_add(bias),
        if d.code_ranges.is_empty() {
            String::new()
        } else {
            format!(
                "    .code_ranges = code_ranges,\n    .code_range_count = {}u,\n",
                d.code_ranges.len()
            )
        },
        if d.x64 {
            "    rl_x64_set_trampoline(1);\n"
        } else {
            "    rl_arm64_set_trampoline(1);\n"
        },
    );
    vec![
        ProgramFile {
            name: "program.bin".into(),
            bytes: file.to_vec(),
        },
        ProgramFile {
            name: "program_bin.c".into(),
            bytes: relift_guest::blob::blob_c("rl_macos_file", "c/program.bin", file).into_bytes(),
        },
        ProgramFile {
            name: "dyld.bin".into(),
            bytes: dfile.to_vec(),
        },
        ProgramFile {
            name: "dyld_bin.c".into(),
            bytes: relift_guest::blob::blob_c("rl_macos_dyld", "c/dyld.bin", dfile).into_bytes(),
        },
        ProgramFile {
            name: "program.c".into(),
            bytes: t.into_bytes(),
        },
    ]
}
