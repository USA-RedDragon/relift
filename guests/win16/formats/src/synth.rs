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

fn sz(out: &mut Vec<u8>, s: &[u8]) {
    out.extend_from_slice(s);
    out.push(0);
}

/// The bytes of an `RT_STRING` block holding `strings` (index, text); the
/// other slots are empty.
#[must_use]
pub fn string_block(strings: &[(usize, &[u8])]) -> Vec<u8> {
    let mut out = Vec::new();
    for i in 0..16 {
        match strings.iter().find(|s| s.0 == i) {
            Some(s) => pascal(&mut out, s.1),
            None => out.push(0),
        }
    }
    out
}

fn menu_items(out: &mut Vec<u8>, items: &[crate::menu::MenuItem]) {
    use crate::menu::{MenuFlags, MenuItem};
    for (i, item) in items.iter().enumerate() {
        let end = if i + 1 == items.len() {
            MenuFlags::END
        } else {
            0
        };
        match item {
            MenuItem::Item { flags, id, text } => {
                out.extend_from_slice(&(flags | end).to_le_bytes());
                out.extend_from_slice(&id.to_le_bytes());
                sz(out, text);
            }
            MenuItem::Popup { flags, text, items } => {
                out.extend_from_slice(&(flags | end | MenuFlags::POPUP).to_le_bytes());
                sz(out, text);
                menu_items(out, items);
            }
        }
    }
}

/// The bytes of an `RT_MENU` template.
#[must_use]
pub fn menu(menu: &crate::menu::Menu) -> Vec<u8> {
    let mut out = vec![0; 4];
    menu_items(&mut out, &menu.items);
    out
}

fn res_name_bytes(out: &mut Vec<u8>, n: &crate::dialog::ResName) {
    use crate::dialog::ResName;
    match n {
        ResName::None => out.push(0),
        ResName::Ordinal(o) => {
            out.push(0xff);
            out.extend_from_slice(&o.to_le_bytes());
        }
        ResName::Text(t) => sz(out, t),
    }
}

/// The bytes of an `RT_DIALOG` template.
#[must_use]
pub fn dialog(d: &crate::dialog::Dialog) -> Vec<u8> {
    use crate::dialog::{DS_SETFONT, ItemClass};
    let mut out = Vec::new();
    let style = if d.font.is_some() {
        d.style | DS_SETFONT
    } else {
        d.style & !DS_SETFONT
    };
    out.extend_from_slice(&style.to_le_bytes());
    out.push(d.items.len() as u8);
    for v in [d.x, d.y, d.cx, d.cy] {
        out.extend_from_slice(&v.to_le_bytes());
    }
    res_name_bytes(&mut out, &d.menu);
    res_name_bytes(&mut out, &d.class);
    sz(&mut out, &d.caption);
    if let Some((points, face)) = &d.font {
        out.extend_from_slice(&points.to_le_bytes());
        sz(&mut out, face);
    }
    for i in &d.items {
        for v in [i.x, i.y, i.cx, i.cy, i.id] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&i.style.to_le_bytes());
        match &i.class {
            ItemClass::Predefined(c) => out.push(*c),
            ItemClass::Name(n) => sz(&mut out, n),
        }
        res_name_bytes(&mut out, &i.text);
        out.push(i.extra.len() as u8);
        out.extend_from_slice(&i.extra);
    }
    out
}

/// The bytes of an `RT_ACCELERATOR` table; the last entry is marked.
#[must_use]
pub fn accelerators(entries: &[crate::accel::Accel]) -> Vec<u8> {
    let mut out = Vec::new();
    for (i, e) in entries.iter().enumerate() {
        let last = if i + 1 == entries.len() {
            crate::accel::Accel::LAST
        } else {
            0
        };
        out.push(e.flags | last);
        out.extend_from_slice(&e.key.to_le_bytes());
        out.extend_from_slice(&e.cmd.to_le_bytes());
    }
    out
}

/// The bytes of an `RT_GROUP_ICON` (`icon` set) or `RT_GROUP_CURSOR`.
#[must_use]
pub fn group(entries: &[crate::icon::GroupEntry], icon: bool) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&0u16.to_le_bytes());
    out.extend_from_slice(&(if icon { 1u16 } else { 2 }).to_le_bytes());
    out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
    for e in entries {
        if icon {
            out.extend_from_slice(&[e.width as u8, e.height as u8, e.color_count, 0]);
        } else {
            out.extend_from_slice(&e.width.to_le_bytes());
            out.extend_from_slice(&e.height.to_le_bytes());
        }
        out.extend_from_slice(&e.planes.to_le_bytes());
        out.extend_from_slice(&e.bit_count.to_le_bytes());
        out.extend_from_slice(&e.bytes.to_le_bytes());
        out.extend_from_slice(&e.id.to_le_bytes());
    }
    out
}

/// The bytes of a bitmap: the header of `h`, `palette` and `pixels`.
#[must_use]
pub fn dib(h: &crate::bitmap::DibHeader, palette: &[u8], pixels: &[u8]) -> Vec<u8> {
    use crate::bitmap::Compression;
    let mut out = Vec::new();
    if h.core {
        out.extend_from_slice(&12u32.to_le_bytes());
        out.extend_from_slice(&(h.width as u16).to_le_bytes());
        out.extend_from_slice(&(h.height as u16).to_le_bytes());
        out.extend_from_slice(&h.planes.to_le_bytes());
        out.extend_from_slice(&h.bit_count.to_le_bytes());
    } else {
        out.extend_from_slice(&40u32.to_le_bytes());
        out.extend_from_slice(&h.width.to_le_bytes());
        out.extend_from_slice(&h.height.to_le_bytes());
        out.extend_from_slice(&h.planes.to_le_bytes());
        out.extend_from_slice(&h.bit_count.to_le_bytes());
        let c: u32 = match h.compression {
            Compression::Rgb => 0,
            Compression::Rle8 => 1,
            Compression::Rle4 => 2,
        };
        out.extend_from_slice(&c.to_le_bytes());
        out.extend_from_slice(&h.image_size.to_le_bytes());
        out.extend_from_slice(&[0; 8]);
        out.extend_from_slice(&h.colors_used.to_le_bytes());
        out.extend_from_slice(&[0; 4]);
    }
    out.extend_from_slice(palette);
    out.extend_from_slice(pixels);
    out
}

/// The bytes of an `RT_CURSOR` image: the hotspot then a bitmap.
#[must_use]
pub fn cursor(hotspot: (u16, u16), dib_bytes: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&hotspot.0.to_le_bytes());
    out.extend_from_slice(&hotspot.1.to_le_bytes());
    out.extend_from_slice(dib_bytes);
    out
}

fn font_header(h: &crate::font::FontHeader, with_bits: bool) -> Vec<u8> {
    let mut o = Vec::new();
    o.extend_from_slice(&h.version.to_le_bytes());
    o.extend_from_slice(&h.size.to_le_bytes());
    let mut c = h.copyright.clone();
    c.resize(60, 0);
    o.extend_from_slice(&c);
    for v in [
        h.kind,
        h.points,
        h.vert_res,
        h.horiz_res,
        h.ascent,
        h.internal_leading,
        h.external_leading,
    ] {
        o.extend_from_slice(&v.to_le_bytes());
    }
    o.extend_from_slice(&[
        u8::from(h.italic),
        u8::from(h.underline),
        u8::from(h.strike_out),
    ]);
    o.extend_from_slice(&h.weight.to_le_bytes());
    o.push(h.charset);
    o.extend_from_slice(&h.pix_width.to_le_bytes());
    o.extend_from_slice(&h.pix_height.to_le_bytes());
    o.push(h.pitch_and_family);
    o.extend_from_slice(&h.avg_width.to_le_bytes());
    o.extend_from_slice(&h.max_width.to_le_bytes());
    o.extend_from_slice(&[h.first_char, h.last_char, h.default_char, h.break_char]);
    o.extend_from_slice(&h.width_bytes.to_le_bytes());
    o.extend_from_slice(&h.device_offset.to_le_bytes());
    o.extend_from_slice(&h.face_offset.to_le_bytes());
    o.extend_from_slice(&h.bits_pointer.to_le_bytes());
    if with_bits {
        o.extend_from_slice(&h.bits_offset.to_le_bytes());
    }
    o
}

/// The bytes of an `RT_FONT` file: the header, the glyph table, then the
/// device and face names; the name offsets are filled in.
#[must_use]
pub fn font(f: &crate::font::Font) -> Vec<u8> {
    let mut h = f.header.clone();
    let table = if h.version == 0x300 { 148 } else { 117 };
    let entry = if h.version == 0x300 { 6 } else { 4 };
    let mut names_at = table + f.glyphs.len() * entry;
    h.device_offset = if f.device.is_some() {
        names_at as u32
    } else {
        0
    };
    if let Some(d) = &f.device {
        names_at += d.len() + 1;
    }
    h.face_offset = names_at as u32;
    let mut out = font_header(&h, true);
    out.resize(table, 0);
    for g in &f.glyphs {
        out.extend_from_slice(&g.width.to_le_bytes());
        if h.version == 0x300 {
            out.extend_from_slice(&g.offset.to_le_bytes());
        } else {
            out.extend_from_slice(&(g.offset as u16).to_le_bytes());
        }
    }
    if let Some(d) = &f.device {
        sz(&mut out, d);
    }
    sz(&mut out, &f.face);
    out
}

/// The bytes of an `RT_FONTDIR`; the name offsets are those of the header.
#[must_use]
pub fn fontdir(entries: &[crate::font::FontDirEntry]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
    for e in entries {
        out.extend_from_slice(&e.ordinal.to_le_bytes());
        out.extend_from_slice(&font_header(&e.header, false));
        sz(&mut out, &e.device);
        sz(&mut out, &e.face);
    }
    out
}

fn version_node(out: &mut Vec<u8>, n: &crate::version::Node) {
    let at = out.len();
    out.extend_from_slice(&[0; 2]);
    out.extend_from_slice(&(n.value.len() as u16).to_le_bytes());
    sz(out, &n.key);
    while !out.len().is_multiple_of(4) {
        out.push(0);
    }
    out.extend_from_slice(&n.value);
    for c in &n.children {
        while !out.len().is_multiple_of(4) {
            out.push(0);
        }
        version_node(out, c);
    }
    let len = (out.len() - at) as u16;
    out[at..at + 2].copy_from_slice(&len.to_le_bytes());
}

/// The bytes of an `RT_VERSION` resource whose root is `root`.
#[must_use]
pub fn version(root: &crate::version::Node) -> Vec<u8> {
    let mut out = Vec::new();
    version_node(&mut out, root);
    out
}

/// The 52 bytes of a `VS_FIXEDFILEINFO`.
#[must_use]
pub fn fixed_file_info(f: &crate::version::FixedFileInfo) -> Vec<u8> {
    let mut o = Vec::new();
    o.extend_from_slice(&crate::version::FIXED_SIGNATURE.to_le_bytes());
    o.extend_from_slice(&f.struc_version.to_le_bytes());
    for v in [f.file_version, f.product_version] {
        o.extend_from_slice(&((v >> 32) as u32).to_le_bytes());
        o.extend_from_slice(&(v as u32).to_le_bytes());
    }
    for v in [
        f.file_flags_mask,
        f.file_flags,
        f.file_os,
        f.file_type,
        f.file_subtype,
    ] {
        o.extend_from_slice(&v.to_le_bytes());
    }
    o.extend_from_slice(&((f.file_date >> 32) as u32).to_le_bytes());
    o.extend_from_slice(&(f.file_date as u32).to_le_bytes());
    o
}

/// The bytes of an `RT_NAMETABLE`.
#[must_use]
pub fn name_table(entries: &[crate::nametable::NameEntry]) -> Vec<u8> {
    let mut out = Vec::new();
    for e in entries {
        let len = 6 + e.type_name.len() + e.id_name.len() + 2;
        out.extend_from_slice(&(len as u16).to_le_bytes());
        out.extend_from_slice(&e.kind.to_le_bytes());
        out.extend_from_slice(&e.id.to_le_bytes());
        sz(&mut out, &e.type_name);
        sz(&mut out, &e.id_name);
    }
    out.extend_from_slice(&[0, 0]);
    out
}
