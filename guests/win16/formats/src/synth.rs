//! NE files built from parts, for tests and later stages; never anyone
//! else's program. [`module`] lays a file out the way the Microsoft linker
//! does: the MZ header, the NE header, the segment, resource, resident
//! name, module reference, imported name and entry tables, the
//! non-resident names, then each segment's data and relocations and the
//! resources, all on sector boundaries. The layout fields of the header
//! are computed; everything else is taken from the parts.

use crate::entry::{self, Entry};
use crate::header::{self, Header, ModuleFlags, NE_HEADER_LEN, SegOff, TargetOs};
use crate::module::Module;
use crate::mz::MZ_HEADER_LEN;
use crate::names::{self, Name};
use crate::reloc::{self, Reloc};
use crate::resource::{ResId, Resource, ResourceFlags};
use crate::segment::{SEGMENT_ENTRY_LEN, SegmentFlags};

/// One segment to lay out.
#[derive(Clone, Debug, Default)]
pub struct SegmentSpec {
    /// Flags; `RELOCS` is set from `relocs`.
    pub flags: u16,
    /// Bytes to allocate; 0 means the data's size (65536 when empty).
    pub min_alloc: u16,
    /// The file data (none when empty).
    pub data: Vec<u8>,
    /// Relocation records.
    pub relocs: Vec<Reloc>,
}

/// The parts of a file.
#[derive(Clone, Debug)]
pub struct Spec {
    /// Module flags.
    pub flags: u16,
    /// Automatic data segment number.
    pub auto_data: u16,
    /// Local heap size.
    pub heap: u16,
    /// Stack size.
    pub stack: u16,
    /// Entry point.
    pub cs_ip: SegOff,
    /// Initial stack.
    pub ss_sp: SegOff,
    /// Sector shift for segments.
    pub alignment_shift: u16,
    /// Sector shift for resources.
    pub resource_shift: u16,
    /// Target operating system.
    pub target_os: TargetOs,
    /// Expected Windows version.
    pub windows_version: u16,
    /// Segments.
    pub segments: Vec<SegmentSpec>,
    /// Module name.
    pub name: String,
    /// Description.
    pub description: String,
    /// Exported names, resident, with ordinals.
    pub resident: Vec<(String, u16)>,
    /// Exported names, non-resident, with ordinals.
    pub nonresident: Vec<(String, u16)>,
    /// Imported module names, in module reference order (index from 1).
    pub imports: Vec<String>,
    /// Imported function names; a record of `ImportName` names one by
    /// [`Spec::import_name_offset`].
    pub import_names: Vec<String>,
    /// Entry points, sorted by ordinal.
    pub entries: Vec<Entry>,
    /// Resources.
    pub resources: Vec<Resource>,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            flags: ModuleFlags::MULTIPLEDATA | ModuleFlags::PROTECTED_ONLY | 0x0300,
            auto_data: 0,
            heap: 0x400,
            stack: 0x2000,
            cs_ip: SegOff::default(),
            ss_sp: SegOff::default(),
            alignment_shift: 4,
            resource_shift: 4,
            target_os: TargetOs::Windows,
            windows_version: 0x030a,
            segments: Vec::new(),
            name: "SYNTH".into(),
            description: "relift synthetic module".into(),
            resident: Vec::new(),
            nonresident: Vec::new(),
            imports: Vec::new(),
            import_names: Vec::new(),
            entries: Vec::new(),
            resources: Vec::new(),
        }
    }
}

fn pascal(out: &mut Vec<u8>, s: &[u8]) {
    out.push(s.len() as u8);
    out.extend_from_slice(s);
}

impl Spec {
    fn imported_table(&self) -> (Vec<u8>, Vec<u16>, Vec<u16>) {
        let mut t = vec![0u8];
        let mut mods = Vec::new();
        for m in &self.imports {
            mods.push(t.len() as u16);
            pascal(&mut t, m.as_bytes());
        }
        let mut funcs = Vec::new();
        for f in &self.import_names {
            funcs.push(t.len() as u16);
            pascal(&mut t, f.as_bytes());
        }
        (t, mods, funcs)
    }

    /// The imported name table offset of `import_names[i]`.
    #[must_use]
    pub fn import_name_offset(&self, i: usize) -> u16 {
        self.imported_table().2[i]
    }
}

fn res_id(names: &mut Vec<u8>, base: usize, id: &ResId) -> u16 {
    match id {
        ResId::Number(n) => n | 0x8000,
        ResId::Name(n) => {
            let at = base + names.len();
            pascal(names, n);
            at as u16
        }
    }
}

fn align(out: &mut Vec<u8>, shift: u32) {
    let unit = 1usize << shift;
    while !out.len().is_multiple_of(unit) {
        out.push(0);
    }
}

/// The bytes of the file `spec` describes.
#[must_use]
pub fn bytes(spec: &Spec) -> Vec<u8> {
    let mut groups: Vec<(ResId, Vec<&Resource>)> = Vec::new();
    for r in &spec.resources {
        match groups.iter_mut().find(|g| g.0 == r.kind) {
            Some(g) => g.1.push(r),
            None => groups.push((r.kind.clone(), vec![r])),
        }
    }
    let res_len_fixed = if spec.resources.is_empty() {
        0
    } else {
        2 + groups.iter().map(|g| 8 + 12 * g.1.len()).sum::<usize>() + 2
    };
    let mut res_names = Vec::new();
    let mut res_table = Vec::new();
    let mut res_data_slots = Vec::new();
    if !spec.resources.is_empty() {
        res_table.extend_from_slice(&spec.resource_shift.to_le_bytes());
        for (kind, rs) in &groups {
            let t = res_id(&mut res_names, res_len_fixed, kind);
            res_table.extend_from_slice(&t.to_le_bytes());
            res_table.extend_from_slice(&(rs.len() as u16).to_le_bytes());
            res_table.extend_from_slice(&[0; 4]);
            for r in rs {
                res_data_slots.push(res_table.len());
                res_table.extend_from_slice(&[0; 4]);
                res_table.extend_from_slice(&r.flags.0.to_le_bytes());
                let i = res_id(&mut res_names, res_len_fixed, &r.id);
                res_table.extend_from_slice(&i.to_le_bytes());
                res_table.extend_from_slice(&[0; 4]);
            }
        }
        res_table.extend_from_slice(&[0, 0]);
        res_table.extend_from_slice(&res_names);
        res_table.push(0);
    }

    let mut resident = vec![Name {
        name: spec.name.as_bytes().to_vec(),
        ordinal: 0,
    }];
    resident.extend(spec.resident.iter().map(|(n, o)| Name {
        name: n.as_bytes().to_vec(),
        ordinal: *o,
    }));
    let resident = names::write_names(&resident);
    let mut nonresident = vec![Name {
        name: spec.description.as_bytes().to_vec(),
        ordinal: 0,
    }];
    nonresident.extend(spec.nonresident.iter().map(|(n, o)| Name {
        name: n.as_bytes().to_vec(),
        ordinal: *o,
    }));
    let nonresident = names::write_names(&nonresident);
    let (imported, mod_offsets, _) = spec.imported_table();
    let entry_bytes = entry::write(&spec.entries);

    let seg_table_at = NE_HEADER_LEN;
    let res_at = seg_table_at + spec.segments.len() * SEGMENT_ENTRY_LEN;
    let resident_at = res_at + res_table.len();
    let refs_at = resident_at + resident.len();
    let imported_at = refs_at + mod_offsets.len() * 2;
    let entry_at = imported_at + imported.len();
    let nonres_file = MZ_HEADER_LEN + entry_at + entry_bytes.len();

    let mut out = vec![0u8; MZ_HEADER_LEN];
    out[0] = b'M';
    out[1] = b'Z';
    out[0x18] = 0x40;
    out[0x3c..0x40].copy_from_slice(&(MZ_HEADER_LEN as u32).to_le_bytes());
    let ne = out.len();
    out.extend_from_slice(&[0; NE_HEADER_LEN]);
    let seg_table_file = out.len();
    out.extend(std::iter::repeat_n(
        0,
        spec.segments.len() * SEGMENT_ENTRY_LEN,
    ));
    let res_file = out.len();
    out.extend_from_slice(&res_table);
    out.extend_from_slice(&resident);
    for o in &mod_offsets {
        out.extend_from_slice(&o.to_le_bytes());
    }
    out.extend_from_slice(&imported);
    out.extend_from_slice(&entry_bytes);
    out.extend_from_slice(&nonresident);

    let shift = if spec.alignment_shift == 0 {
        9
    } else {
        u32::from(spec.alignment_shift)
    };
    for (i, s) in spec.segments.iter().enumerate() {
        let mut flags = s.flags & !SegmentFlags::RELOCS;
        let sector = if s.data.is_empty() {
            0
        } else {
            align(&mut out, shift);
            let sector = (out.len() >> shift) as u16;
            out.extend_from_slice(&s.data);
            if !s.relocs.is_empty() {
                flags |= SegmentFlags::RELOCS;
                out.extend_from_slice(&(s.relocs.len() as u16).to_le_bytes());
                for r in &s.relocs {
                    out.extend_from_slice(&reloc::write(r));
                }
            }
            sector
        };
        let at = seg_table_file + i * SEGMENT_ENTRY_LEN;
        out[at..at + 2].copy_from_slice(&sector.to_le_bytes());
        out[at + 2..at + 4].copy_from_slice(&(s.data.len() as u16).to_le_bytes());
        out[at + 4..at + 6].copy_from_slice(&flags.to_le_bytes());
        let min = if s.min_alloc == 0 {
            s.data.len() as u16
        } else {
            s.min_alloc
        };
        out[at + 6..at + 8].copy_from_slice(&min.to_le_bytes());
    }

    let rshift = u32::from(spec.resource_shift);
    let ordered: Vec<&Resource> = groups.iter().flat_map(|g| g.1.iter().copied()).collect();
    for (slot, r) in res_data_slots.iter().zip(ordered) {
        align(&mut out, rshift);
        let start = (out.len() >> rshift) as u16;
        out.extend_from_slice(&r.data);
        align(&mut out, rshift);
        let len = (r.data.len().div_ceil(1 << rshift)) as u16;
        let at = res_file + slot;
        out[at..at + 2].copy_from_slice(&start.to_le_bytes());
        out[at + 2..at + 4].copy_from_slice(&len.to_le_bytes());
    }

    let h = Header {
        linker_version: 5,
        linker_revision: 10,
        entry_table: entry_at as u16,
        entry_table_len: entry_bytes.len() as u16,
        crc: 0,
        flags: ModuleFlags(spec.flags),
        auto_data: spec.auto_data,
        heap: spec.heap,
        stack: spec.stack,
        cs_ip: spec.cs_ip,
        ss_sp: spec.ss_sp,
        segment_count: spec.segments.len() as u16,
        module_ref_count: mod_offsets.len() as u16,
        nonresident_len: nonresident.len() as u16,
        segment_table: seg_table_at as u16,
        resource_table: res_at as u16,
        resident_names: resident_at as u16,
        module_refs: refs_at as u16,
        imported_names: imported_at as u16,
        nonresident_names: nonres_file as u32,
        moveable_entries: spec
            .entries
            .iter()
            .filter(|e| matches!(e.kind, crate::entry::EntryKind::Moveable { .. }))
            .count() as u16,
        alignment_shift: spec.alignment_shift,
        resource_segments: spec.resources.len() as u16,
        target_os: spec.target_os,
        other_flags: 0,
        gangload_start: 0,
        gangload_len: 0,
        min_swap: 0,
        windows_version: spec.windows_version,
    };
    out[ne..ne + NE_HEADER_LEN].copy_from_slice(&header::write(&h));
    out
}

/// The module `spec` describes, read back from its bytes.
///
/// # Panics
/// When the parts do not make a valid file (a test bug).
#[must_use]
pub fn module(spec: &Spec) -> Module {
    Module::parse(&bytes(spec)).expect("a synthetic module reads back")
}

/// A resource with default flags.
#[must_use]
pub fn resource(kind: ResId, id: ResId, data: &[u8]) -> Resource {
    Resource {
        kind,
        id,
        flags: ResourceFlags(ResourceFlags::MOVEABLE | ResourceFlags::PURE),
        data: data.to_vec(),
    }
}
