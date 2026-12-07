//! The image writer: one guest PE image and the host part relift linked
//! for it (the lifted code, the runtime and the reverse stubs, linked at the
//! guest's base plus the guest image's size) become one host PE of the
//! guest's name, base and layout (`.work/design/windows-guest.md` section 2).
//!
//! The guest's sections keep their RVAs and bytes, except that code loses
//! execute permission, the language handlers of its exception table and its
// coverage: windows/runtime tls.dir tls.cxx-thread-local ldr.dllmain
//! TLS callbacks point at their reverse stubs. The host part's sections
//! follow with every RVA field shifted, after an empty section that covers
//! the space between the two: the Windows loader refuses an image whose
//! sections leave a gap. The import, exception and
//! relocation directories are merged into new sections; the bound-import,
//! certificate and debug directories are dropped.

use std::collections::BTreeMap;

use relift_objfile::pe::{self, Pe, dir};

// coverage: windows/runtime ldr.reloc
/// `IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE`.
const DYNAMIC_BASE: u16 = 0x0040;
/// `IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA`.
const HIGH_ENTROPY: u16 = 0x0020;
// coverage: windows/runtime ldr.cfg
/// `IMAGE_DLLCHARACTERISTICS_GUARD_CF`.
const GUARD_CF: u16 = 0x4000;
/// `IMAGE_SCN_CNT_INITIALIZED_DATA`.
const SCN_DATA: u32 = 0x40;

/// Where the host part of `guest` is linked: the guest's base plus its
/// image size, rounded up to 64 KiB.
pub fn host_base(guest: &Pe) -> u64 {
    let size = u64::from(guest.size_of_image);
    guest.image_base + size.div_ceil(0x1_0000) * 0x1_0000
}

/// What the writer needs besides the two images.
pub struct Merge<'a> {
    /// The guest image.
    pub guest: &'a Pe,
    /// The same image as the guest reads it.
    pub image: &'a crate::program::Image,
    /// The host part, linked at [`host_base`].
    pub host: &'a Pe,
    /// The reverse stub of each guest function (VA to VA).
    pub stubs: &'a BTreeMap<u64, u64>,
    /// The landing stub of each `__except` target (VA to VA).
    pub lands: &'a BTreeMap<u64, u64>,
    /// The image description's VA in the host part.
    pub desc: u64,
}

fn align(v: u64, a: u64) -> u64 {
    v.div_ceil(a) * a
}

fn put32(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}

fn get32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap_or([0; 4]))
}

fn put64(b: &mut [u8], o: usize, v: u64) {
    b[o..o + 8].copy_from_slice(&v.to_le_bytes());
}

fn get64(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap_or([0; 8]))
}

/// A section being written: its header fields and bytes.
struct Out {
    name: String,
    rva: u32,
    vsize: u32,
    raw: Vec<u8>,
    characteristics: u32,
}

/// The largest section the writer makes: bigger ones are split into
/// pieces of this size. Wine fills a section that is not page-aligned in
/// the file with one read of its raw bytes, and Linux returns at most
/// 0x7ffff000 bytes per read, so a section of 2 GiB or more loaded with its
/// tail left zero (the lifted code of Unity's Mono, 2.27 GB, faulted on the
/// first call past it). The pieces cover the same contiguous range, so
/// every address and the lifted-code bounds stay as they were.
const MAX_SECTION: u32 = 1 << 30;

// A piece fits one Linux read and is a whole number of the largest PE
// alignment, so the pieces' raw data and addresses stay aligned.
const _: () = assert!(MAX_SECTION < 0x7fff_f000 && MAX_SECTION.is_multiple_of(0x1_0000));

/// `secs` with every section larger than `piece` (a multiple of the file
/// and section alignment) split into consecutive sections of the same name
/// and flags, at most `piece` bytes each.
fn split_large(secs: Vec<Out>, piece: u32) -> Vec<Out> {
    let mut out = Vec::with_capacity(secs.len());
    for s in secs {
        if s.vsize <= piece {
            out.push(s);
            continue;
        }
        let mut at = 0u32;
        while at < s.vsize {
            let size = piece.min(s.vsize - at);
            let lo = (at as usize).min(s.raw.len());
            let hi = (at as usize + size as usize).min(s.raw.len());
            out.push(Out {
                name: s.name.clone(),
                rva: s.rva + at,
                vsize: size,
                raw: s.raw[lo..hi].to_vec(),
                characteristics: s.characteristics,
            });
            at += size;
        }
    }
    out
}

/// The sections of `pe` as memory images (raw bytes padded to the virtual
/// size), for in-place edits by RVA.
// coverage: windows/runtime ldr.manifest ldr.rsrc
fn loaded(pe: &Pe) -> Vec<Out> {
    pe.sections
        .iter()
        .map(|s| {
            let mut raw = s.raw.clone();
            let size = s.mem_size() as usize;
            if s.characteristics & pe::SCN_BSS == 0 && raw.len() < size {
                raw.resize(size, 0);
            }
            raw.truncate(size.max(if s.characteristics & pe::SCN_BSS != 0 {
                0
            } else {
                size
            }));
            Out {
                name: s.name.clone(),
                rva: s.rva,
                vsize: s.mem_size(),
                raw,
                characteristics: s.characteristics,
            }
        })
        .collect()
}

/// The section of `secs` holding `rva` and the offset in it.
fn find(secs: &mut [Out], rva: u32) -> Option<(&mut Out, usize)> {
    secs.iter_mut().find_map(|s| {
        let off = rva.checked_sub(s.rva)?;
        ((off as usize) < s.raw.len()).then_some((s, off as usize))
    })
}

fn rd32(secs: &mut [Out], rva: u32) -> Option<u32> {
    let (s, o) = find(secs, rva)?;
    (o + 4 <= s.raw.len()).then(|| get32(&s.raw, o))
}

fn wr32(secs: &mut [Out], rva: u32, v: u32) {
    if let Some((s, o)) = find(secs, rva)
        && o + 4 <= s.raw.len()
    {
        put32(&mut s.raw, o, v);
    }
}

fn rd64(secs: &mut [Out], rva: u32) -> Option<u64> {
    let (s, o) = find(secs, rva)?;
    (o + 8 <= s.raw.len()).then(|| get64(&s.raw, o))
}

fn wr64(secs: &mut [Out], rva: u32, v: u64) {
    if let Some((s, o)) = find(secs, rva)
        && o + 8 <= s.raw.len()
    {
        put64(&mut s.raw, o, v);
    }
}

/// The host part's directory entries, shifted for the merged image.
struct HostDirs {
    imports: Vec<[u8; 20]>,
    pdata: Vec<[u32; 3]>,
    relocs: Vec<u8>,
}

/// Shifts every RVA field inside the host part's sections by `delta` (the
/// import lookup and address tables, chained unwind entries) and gives its
/// import descriptors, exception entries and relocation blocks shifted.
fn shift_host(host: &Pe, secs: &mut [Out], delta: u32) -> Result<HostDirs, String> {
    if host.dirs[dir::TLS].0 != 0 {
        return Err("the host part has a TLS directory (build it with emulated TLS)".into());
    }
    let mut imports = Vec::new();
    let (irva, _) = host.dirs[dir::IMPORT];
    if irva != 0 {
        for i in 0u32.. {
            let d = irva + 20 * i;
            let (Some(lookup), Some(name), Some(iat)) =
                (rd32(secs, d), rd32(secs, d + 12), rd32(secs, d + 16))
            else {
                return Err("the host part's import directory is cut short".into());
            };
            if name == 0 && iat == 0 {
                break;
            }
            for table in [lookup, iat] {
                if table == 0 {
                    continue;
                }
                for k in 0u32.. {
                    let Some(v) = rd64(secs, table + 8 * k) else {
                        break;
                    };
                    if v == 0 {
                        break;
                    }
                    if v >> 63 == 0 {
                        wr64(secs, table + 8 * k, v + u64::from(delta));
                    }
                }
            }
            if let Some((s, _)) = find(secs, iat) {
                s.characteristics |= pe::SCN_WRITE;
            }
            let mut e = [0u8; 20];
            put32(&mut e, 0, if lookup != 0 { lookup + delta } else { 0 });
            put32(&mut e, 12, name + delta);
            put32(&mut e, 16, iat + delta);
            imports.push(e);
        }
    }
    let mut pdata = Vec::new();
    let mut seen = std::collections::BTreeSet::new();
    let (prva, psize) = host.dirs[dir::EXCEPTION];
    for i in 0..psize / 12 {
        let o = prva + 12 * i;
        let (Some(b), Some(e), Some(u)) = (rd32(secs, o), rd32(secs, o + 4), rd32(secs, o + 8))
        else {
            break;
        };
        if b == 0 {
            continue;
        }
        pdata.push([b + delta, e + delta, u + delta]);
        let mut at = u & !1;
        while seen.insert(at) {
            let Some(head) = rd32(secs, at) else { break };
            let flags = (head & 0xFF) >> 3;
            let count = (head >> 16) & 0xFF;
            let tail = at + 4 + 2 * (count + (count & 1));
            if flags & 4 != 0 {
                let (Some(cb), Some(ce), Some(cu)) =
                    (rd32(secs, tail), rd32(secs, tail + 4), rd32(secs, tail + 8))
                else {
                    break;
                };
                wr32(secs, tail, cb + delta);
                wr32(secs, tail + 4, ce + delta);
                wr32(secs, tail + 8, cu + delta);
                at = cu & !1;
            } else {
                if flags & 3 != 0 {
                    return Err(format!(
                        "host function at RVA {b:#x} has a language handler; the host part is built without them"
                    ));
                }
                break;
            }
        }
    }
    let mut relocs = Vec::new();
    let (rrva, rsize) = host.dirs[dir::BASERELOC];
    let mut at = 0u32;
    while at + 8 <= rsize {
        let (Some(page), Some(len)) = (rd32(secs, rrva + at), rd32(secs, rrva + at + 4)) else {
            break;
        };
        if len < 8 {
            break;
        }
        relocs.extend_from_slice(&(page + delta).to_le_bytes());
        relocs.extend_from_slice(&len.to_le_bytes());
        for k in 0..(len - 8) / 2 {
            let w = find(secs, rrva + at + 8 + 2 * k)
                .and_then(|(s, o)| {
                    s.raw
                        .get(o..o + 2)
                        .map(|b| u16::from_le_bytes([b[0], b[1]]))
                })
                .unwrap_or(0);
            relocs.extend_from_slice(&w.to_le_bytes());
        }
        at += len;
    }
    Ok(HostDirs {
        imports,
        pdata,
        relocs,
    })
}

/// Writes the merged image.
///
/// # Errors
///
/// The host part is not where [`host_base`] puts it, has a TLS directory
/// or language handlers, or the headers do not fit before the first
/// section.
// coverage: windows/runtime ldr.header
pub fn merge(m: &Merge<'_>) -> Result<Vec<u8>, String> {
    let (g, h) = (m.guest, m.host);
    let hb = host_base(g);
    if h.image_base != hb {
        return Err(format!(
            "the host part is linked at {:#x}, not {hb:#x}",
            h.image_base
        ));
    }
    let delta = u32::try_from(hb - g.image_base).map_err(|_| "host part too far")?;
    let mut gsecs = loaded(g);
    let stub_rva = |va: u64| {
        m.stubs
            .get(&va)
            .map(|s| u32::try_from(s - g.image_base).unwrap_or(0))
    };
    for s in &mut gsecs {
        if s.characteristics & pe::SCN_EXEC != 0 {
            s.characteristics &= !pe::SCN_EXEC;
        }
    }
    let mut handled = std::collections::BTreeSet::new();
    for f in g.runtime_functions() {
        let at = f.unwind & !1;
        if !handled.insert(at) {
            continue;
        }
        if let Some(u) = g.unwind_info(at)
            && let Some(hr) = u.handler
        {
            let Some(s) = stub_rva(g.image_base + u64::from(hr)) else {
                return Err(format!(
                    // coverage: windows/runtime tls.callbacks
                    "language handler at RVA {hr:#x} has no reverse stub"
                ));
            };
            let head = rd32(&mut gsecs, at).unwrap_or(0);
            let count = (head >> 16) & 0xFF;
            wr32(&mut gsecs, at + 4 + 2 * (count + (count & 1)), s);
        }
    }
    for (field, va) in crate::program::scope_handlers(m.image) {
        let Some(s) = stub_rva(va) else {
            return Err(format!("scope handler {va:#x} has no reverse stub"));
        };
        wr32(&mut gsecs, field, s);
    }
    for (field, va) in crate::program::scope_targets(m.image) {
        let Some(s) = m.lands.get(&va) else {
            return Err(format!("__except target {va:#x} has no landing stub"));
        };
        wr32(
            &mut gsecs,
            field,
            u32::try_from(s - g.image_base).unwrap_or(0),
        );
    }
    if let Some(t) = g.tls() {
        let base = g.rva_of(t.callbacks_va);
        for (i, cb) in t.callbacks.iter().enumerate() {
            let Some(s) = m.stubs.get(cb) else {
                return Err(format!("TLS callback {cb:#x} has no reverse stub"));
            };
            wr64(&mut gsecs, base + 8 * i as u32, *s);
        }
    }
    let mut hsecs = loaded(h);
    let hdirs = shift_host(h, &mut hsecs, delta)?;
    for s in &mut hsecs {
        s.rva += delta;
    }
    let salign = u64::from(g.section_alignment.max(0x1000));
    let mut secs: Vec<Out> = gsecs;
    let guest_end = secs
        .iter()
        .map(|s| align(u64::from(s.rva) + u64::from(s.vsize), salign))
        .max()
        .unwrap_or(salign);
    if let Some(first) = hsecs.iter().map(|s| u64::from(s.rva)).min()
        && first > guest_end
    {
        secs.push(Out {
            name: ".rlgap".into(),
            rva: u32::try_from(guest_end).map_err(|_| "image too large")?,
            vsize: u32::try_from(first - guest_end).map_err(|_| "image too large")?,
            raw: Vec::new(),
            characteristics: pe::SCN_READ | pe::SCN_BSS,
        });
    }
    secs.extend(hsecs);
    let mut next = secs
        .iter()
        .map(|s| align(u64::from(s.rva) + u64::from(s.vsize), salign))
        .max()
        .unwrap_or(salign);
    let mut add = |secs: &mut Vec<Out>, name: &str, raw: Vec<u8>, ch: u32| -> u32 {
        let rva = u32::try_from(next).unwrap_or(0);
        let size = u32::try_from(raw.len()).unwrap_or(0);
        next = align(next + u64::from(size.max(1)), salign);
        secs.push(Out {
            name: name.into(),
            rva,
            vsize: size,
            raw,
            characteristics: ch,
        });
        rva
    };
    let mut gimports: Vec<[u8; 20]> = Vec::new();
    let (girva, _) = g.dirs[dir::IMPORT];
    if girva != 0 {
        for i in 0u32.. {
            let d = girva + 20 * i;
            let Some(b) = g.at(d).and_then(|b| b.get(..20)) else {
                break;
            };
            let e: [u8; 20] = b.try_into().unwrap_or([0; 20]);
            if get32(&e, 12) == 0 && get32(&e, 16) == 0 {
                break;
            }
            gimports.push(e);
        }
    }
    let mut idata = Vec::new();
    for e in gimports.iter().chain(&hdirs.imports) {
        idata.extend_from_slice(e);
    }
    idata.extend_from_slice(&[0u8; 20]);
    let import_size = u32::try_from(idata.len()).unwrap_or(0);
    let import_rva = add(&mut secs, ".rlidata", idata, SCN_DATA | pe::SCN_READ);
    let mut pd: Vec<[u32; 3]> = g
        .runtime_functions()
        .iter()
        .map(|f| [f.begin, f.end, f.unwind])
        .collect();
    pd.extend(hdirs.pdata.iter().copied());
    pd.sort_by_key(|p| p[0]);
    let mut pbytes = Vec::with_capacity(pd.len() * 12);
    for p in &pd {
        for v in p {
            pbytes.extend_from_slice(&v.to_le_bytes());
        }
    }
    let pdata_size = u32::try_from(pbytes.len()).unwrap_or(0);
    let pdata_rva = add(&mut secs, ".rlpdata", pbytes, SCN_DATA | pe::SCN_READ);
    let mut rbytes = Vec::new();
    let (grrva, grsize) = g.dirs[dir::BASERELOC];
    if grrva != 0
        && let Some(b) = g.at(grrva).and_then(|b| b.get(..grsize as usize))
    {
        rbytes.extend_from_slice(b);
    }
    rbytes.extend_from_slice(&hdirs.relocs);
    let reloc_size = u32::try_from(rbytes.len()).unwrap_or(0);
    let reloc_rva = if rbytes.is_empty() {
        0
    } else {
        add(
            &mut secs,
            ".reloc",
            rbytes,
            SCN_DATA | pe::SCN_READ | 0x0200_0000,
        )
    };
    let size_of_image = u32::try_from(next).map_err(|_| "image too large")?;
    let secs = split_large(secs, MAX_SECTION);
    let entry = if g.entry != 0 {
        let Some(s) = stub_rva(g.image_base + u64::from(g.entry)) else {
            return Err("the entry point has no reverse stub".into());
        };
        s
    } else {
        0
    };
    let mut hdr = g.headers.clone();
    let opt = g.opt_offset;
    let fh = opt - 20;
    let opt_size = usize::from(u16::from_le_bytes([hdr[fh + 16], hdr[fh + 17]]));
    let table = opt + opt_size;
    let falign = u64::from(g.file_alignment.max(0x200));
    let size_of_headers = align((table + 40 * secs.len()) as u64, falign);
    let first = secs
        .iter()
        .map(|s| u64::from(s.rva))
        .min()
        .unwrap_or(salign);
    if size_of_headers > first {
        return Err(format!(
            "{} section headers do not fit before the first section",
            secs.len()
        ));
    }
    hdr.resize(size_of_headers as usize, 0);
    let nsec = u16::try_from(secs.len()).map_err(|_| "too many sections")?;
    hdr[fh + 2..fh + 4].copy_from_slice(&nsec.to_le_bytes());
    put32(&mut hdr, opt + 16, entry);
    put32(&mut hdr, opt + 56, size_of_image);
    put32(&mut hdr, opt + 60, size_of_headers as u32);
    put32(&mut hdr, opt + 64, 0);
    let dllch = u16::from_le_bytes([hdr[opt + 70], hdr[opt + 71]])
        & !(DYNAMIC_BASE | HIGH_ENTROPY | GUARD_CF);
    hdr[opt + 70..opt + 72].copy_from_slice(&dllch.to_le_bytes());
    let mut set_dir = |i: usize, rva: u32, size: u32| {
        put32(&mut hdr, opt + 112 + 8 * i, rva);
        put32(&mut hdr, opt + 116 + 8 * i, size);
    };
    // coverage: windows/runtime ldr.imports ldr.apiset
    set_dir(dir::IMPORT, import_rva, import_size);
    // coverage: windows/runtime exc.pdata
    set_dir(dir::EXCEPTION, pdata_rva, pdata_size);
    set_dir(dir::BASERELOC, reloc_rva, reloc_size);
    // coverage: windows/runtime ldr.cert
    set_dir(dir::SECURITY, 0, 0);
    set_dir(dir::DEBUG, 0, 0);
    // coverage: windows/runtime ldr.bound
    set_dir(dir::BOUND_IMPORT, 0, 0);
    let desc_rva =
        u32::try_from(m.desc - g.image_base).map_err(|_| "description out of the image")?;
    // coverage: windows/runtime ldr.own-headers
    put32(&mut hdr, 0x28, desc_rva);
    let mut file = hdr;
    let mut offset = size_of_headers;
    for (i, s) in secs.iter().enumerate() {
        let st = table + 40 * i;
        let mut name = [0u8; 8];
        let n = s.name.len().min(8);
        name[..n].copy_from_slice(&s.name.as_bytes()[..n]);
        file[st..st + 8].copy_from_slice(&name);
        put32(&mut file, st + 8, s.vsize);
        put32(&mut file, st + 12, s.rva);
        let raw_size = if s.raw.is_empty() {
            0
        } else {
            align(s.raw.len() as u64, falign)
        };
        put32(&mut file, st + 16, raw_size as u32);
        let at = if raw_size == 0 {
            0
        } else {
            u32::try_from(offset).map_err(|_| "image file over 4 GiB")?
        };
        put32(&mut file, st + 20, at);
        for o in [24usize, 28, 32] {
            file[st + o..st + o + 4].copy_from_slice(&[0; 4]);
        }
        put32(&mut file, st + 36, s.characteristics);
        offset += raw_size;
    }
    for s in &secs {
        if s.raw.is_empty() {
            continue;
        }
        let mut raw = s.raw.clone();
        raw.resize(align(raw.len() as u64, falign) as usize, 0);
        file.extend_from_slice(&raw);
    }
    Ok(file)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sec(name: &str, rva: u32, vsize: u32, raw: usize) -> Out {
        Out {
            name: name.into(),
            rva,
            vsize,
            raw: (0..raw).map(|i| (i % 251) as u8).collect(),
            characteristics: pe::SCN_EXEC | pe::SCN_READ,
        }
    }

    /// A section past the piece size becomes consecutive pieces of the same
    /// name and flags covering the same range with the same bytes; a
    /// smaller one is kept whole. Wine loaded a 2.27 GB section with its
    /// last 124 MiB zero, since a Linux read returns at most 0x7ffff000.
    #[test]
    fn a_section_larger_than_a_piece_is_split_in_place() {
        let piece = 0x4000;
        let big = sec("relift", 0x1000, 0xa800, 0xa400);
        let bytes = big.raw.clone();
        let out = split_large(vec![sec(".text", 0x0, 0x800, 0x800), big], piece);
        let spans: Vec<(u32, u32, usize)> =
            out.iter().map(|s| (s.rva, s.vsize, s.raw.len())).collect();
        assert_eq!(
            spans,
            [
                (0x0, 0x800, 0x800),
                (0x1000, 0x4000, 0x4000),
                (0x5000, 0x4000, 0x4000),
                (0x9000, 0x2800, 0x2400)
            ]
        );
        assert!(
            out[1..]
                .iter()
                .all(|s| s.name == "relift" && s.characteristics == pe::SCN_EXEC | pe::SCN_READ)
        );
        let joined: Vec<u8> = out[1..]
            .iter()
            .flat_map(|s| s.raw.iter().copied())
            .collect();
        assert_eq!(joined, bytes);
    }
}
