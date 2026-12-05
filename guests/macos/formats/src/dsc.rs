//! The dyld shared cache as macOS ships it: a main file and its subcaches
//! (`dyld_shared_cache_arm64e`, `.01`, `.02.dylddata`, ...), each with a
//! header, mappings of file ranges to addresses, and slide info for the
//! pointers of its data mappings.
//!
//! [`Cache::open`] reads the headers of every file; [`Cache::read`] reads
//! memory by address from the files; [`Cache::image`] reads one image's
//! Mach-O through its memory; [`Cache::rebases`] decodes the slide info of
//! a range (version 5, the arm64e form with signed pointers).

use std::borrow::Cow;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_objfile::macho::{self, MachO, SegmentCommand, Source};

fn u32_at(b: &[u8], o: usize) -> u32 {
    b.get(o..o + 4)
        .map_or(0, |v| u32::from_le_bytes(v.try_into().unwrap_or([0; 4])))
}

fn u64_at(b: &[u8], o: usize) -> u64 {
    b.get(o..o + 8)
        .map_or(0, |v| u64::from_le_bytes(v.try_into().unwrap_or([0; 8])))
}

fn cstr(b: &[u8], o: usize) -> String {
    let rest = b.get(o..).unwrap_or_default();
    let end = rest.iter().position(|&c| c == 0).unwrap_or(rest.len());
    String::from_utf8_lossy(&rest[..end]).into_owned()
}

/// One file range mapped at an address.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mapping {
    /// The address.
    pub addr: u64,
    /// The size in bytes.
    pub size: u64,
    /// The file it comes from, an index into [`Cache::files`].
    pub file: usize,
    /// Where its bytes start in the file.
    pub file_offset: u64,
    /// The slide info's file offset and size in the same file; size 0 when
    /// the mapping has no pointers to slide.
    pub slide: (u64, u64),
    /// The initial protection (VM bits: 1 read, 2 write, 4 execute).
    pub prot: u32,
}

/// One image of the cache.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    /// Its install path.
    pub path: String,
    /// The address of its Mach-O header.
    pub addr: u64,
}

/// A pointer of a data mapping as the slide info describes it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Rebase {
    /// The address of the pointer.
    pub at: u64,
    /// The address it points to, with its top byte for a plain one.
    pub target: u64,
    /// The signing of an authenticated pointer: key (0 IA, 2 DA), whether
    /// the address is blended into the diversity, the diversity.
    pub auth: Option<(u8, bool, u16)>,
}

/// A shared cache opened from its directory.
#[derive(Debug)]
pub struct Cache {
    /// The cache's files: the main file first, then the subcaches in the
    /// order its header lists them.
    pub files: Vec<PathBuf>,
    /// Every mapping of every file, by address.
    pub mappings: Vec<Mapping>,
    /// The images, in the header's order.
    pub images: Vec<Image>,
    /// The architecture of the header's magic (`arm64e`, `x86_64`).
    pub arch: String,
    /// The start of the shared region.
    pub base: u64,
    /// The size of the shared region.
    pub size: u64,
    /// The header and entry of the dyld inside the cache.
    pub dyld: (u64, u64),
    /// The main file's header bytes.
    pub header: Vec<u8>,
    /// The cache's UUID.
    pub uuid: [u8; 16],
    handles: Vec<Mutex<File>>,
}

/// The header bytes read from each file.
const HEADER: usize = 0x1000;

fn read_at(f: &Mutex<File>, off: u64, n: usize) -> Option<Vec<u8>> {
    let mut f = f.lock().ok()?;
    f.seek(SeekFrom::Start(off)).ok()?;
    let mut v = vec![0; n];
    f.read_exact(&mut v).ok()?;
    Some(v)
}

impl Cache {
    /// Opens the cache whose main file is `main` (the subcaches sit beside
    /// it, named by suffix).
    ///
    /// # Errors
    ///
    /// A file is missing or is not a shared cache.
    pub fn open(main: &Path) -> Result<Cache, String> {
        let open = |p: &Path| {
            File::open(p)
                .map(Mutex::new)
                .map_err(|e| format!("{}: {e}", p.display()))
        };
        let first = open(main)?;
        let header = read_at(&first, 0, HEADER).ok_or("the cache header is cut short")?;
        if !header.starts_with(b"dyld_v1") {
            return Err(format!("{}: not a dyld shared cache", main.display()));
        }
        let arch = cstr(&header[..16], 7).trim().to_string();
        let mut files = vec![main.to_path_buf()];
        let mut handles = vec![first];
        let (sub_off, sub_count) = (u32_at(&header, 0x188), u32_at(&header, 0x18C));
        if sub_count > 0 {
            let subs = read_at(&handles[0], u64::from(sub_off), 56 * sub_count as usize)
                .ok_or("the subcache list is cut short")?;
            for i in 0..sub_count as usize {
                let suffix = cstr(&subs[i * 56 + 24..i * 56 + 56], 0);
                let mut name = main.as_os_str().to_owned();
                name.push(&suffix);
                let p = PathBuf::from(name);
                handles.push(open(&p)?);
                files.push(p);
            }
        }
        let mut mappings = Vec::new();
        for (fi, h) in handles.iter().enumerate() {
            let hb = read_at(h, 0, HEADER).ok_or("a subcache header is cut short")?;
            let (off, count) = (u32_at(&hb, 0x138), u32_at(&hb, 0x13C));
            let mb = read_at(h, u64::from(off), 56 * count as usize)
                .ok_or("a mapping list is cut short")?;
            for i in 0..count as usize {
                let m = &mb[i * 56..];
                mappings.push(Mapping {
                    addr: u64_at(m, 0),
                    size: u64_at(m, 8),
                    file: fi,
                    file_offset: u64_at(m, 16),
                    slide: (u64_at(m, 24), u64_at(m, 32)),
                    prot: u32_at(m, 52),
                });
            }
        }
        mappings.sort_by_key(|m| m.addr);
        let (img_off, img_count) = (u32_at(&header, 0x1C0), u32_at(&header, 0x1C4));
        let ib = read_at(&handles[0], u64::from(img_off), 32 * img_count as usize)
            .ok_or("the image list is cut short")?;
        let mut images = Vec::new();
        let mut names: Option<(u64, Vec<u8>)> = None;
        for i in 0..img_count as usize {
            let e = &ib[i * 32..];
            let at = u64::from(u32_at(e, 24));
            let in_block = names
                .as_ref()
                .is_some_and(|(o, b)| at >= *o && at + 1024 <= *o + b.len() as u64);
            if !in_block {
                let len = 1 << 20;
                let b = read_at(&handles[0], at, len).or_else(|| {
                    let size = handles[0].lock().ok()?.metadata().ok()?.len();
                    read_at(&handles[0], at, (size - at) as usize)
                });
                names = b.map(|b| (at, b));
            }
            let path = names
                .as_ref()
                .map(|(o, b)| cstr(b, (at - o) as usize))
                .unwrap_or_default();
            images.push(Image {
                path,
                addr: u64_at(e, 0),
            });
        }
        let mut uuid = [0; 16];
        uuid.copy_from_slice(&header[0x58..0x68]);
        Ok(Cache {
            files,
            mappings,
            images,
            arch,
            base: u64_at(&header, 0xE0),
            size: u64_at(&header, 0xE8),
            dyld: (u64_at(&header, 0x78), u64_at(&header, 0x80)),
            header,
            uuid,
            handles,
        })
    }

    /// The mapping that holds `addr`.
    pub fn mapping_at(&self, addr: u64) -> Option<&Mapping> {
        let i = self.mappings.partition_point(|m| m.addr <= addr);
        let m = self.mappings.get(i.checked_sub(1)?)?;
        (addr - m.addr < m.size).then_some(m)
    }

    /// `n` bytes of memory at `addr`, when one mapping holds them.
    pub fn read(&self, addr: u64, n: u64) -> Option<Vec<u8>> {
        let m = self.mapping_at(addr)?;
        if addr + n > m.addr + m.size {
            return None;
        }
        read_at(
            &self.handles[m.file],
            m.file_offset + (addr - m.addr),
            usize::try_from(n).ok()?,
        )
    }

    /// The image installed at `path`.
    pub fn find(&self, path: &str) -> Option<&Image> {
        self.images.iter().find(|i| i.path == path)
    }

    /// The load commands of the image whose header is at `addr`, without
    /// reading its segments or its tables.
    ///
    /// # Errors
    ///
    /// The header is not mapped or does not parse.
    pub fn commands(&self, addr: u64) -> Result<MachO, String> {
        let head = self
            .read(addr, 32)
            .ok_or("the image header is not mapped")?;
        let size = 32 + u64::from(u32_at(&head, 20));
        let header = self
            .read(addr, size)
            .ok_or("the image's load commands are not mapped")?;
        macho::parse_from(&header, &Commands).map_err(|e| format!("image at {addr:#x}: {e}"))
    }

    /// The Mach-O of the image whose header is at `addr`.
    ///
    /// # Errors
    ///
    /// The header is not mapped or does not parse.
    pub fn image(&self, addr: u64) -> Result<MachO, String> {
        let head = self
            .read(addr, 32)
            .ok_or("the image header is not mapped")?;
        let size = 32 + u64::from(u32_at(&head, 20));
        let header = self
            .read(addr, size)
            .ok_or("the image's load commands are not mapped")?;
        let link = macho::parse_from(&header, &Commands)
            .map_err(|e| format!("image at {addr:#x}: {e}"))?;
        let linkedit = link
            .segment_commands
            .iter()
            .find(|s| s.name == "__LINKEDIT")
            .cloned();
        macho::parse_from(
            &header,
            &ImageSource {
                cache: self,
                linkedit,
                segments: true,
            },
        )
        .map_err(|e| format!("image at {addr:#x}: {e}"))
    }

    /// The image at `addr` with its tables (symbols, function starts,
    /// fixups) but without the bytes of its segments: cheaper than
    /// [`Cache::image`] when only the tables are wanted.
    ///
    /// # Errors
    ///
    /// The header is not mapped or does not parse.
    pub fn tables(&self, addr: u64) -> Result<MachO, String> {
        let link = self.commands(addr)?;
        let head = self
            .read(addr, link.header_size)
            .ok_or("the load commands are not mapped")?;
        let linkedit = link
            .segment_commands
            .iter()
            .find(|s| s.name == "__LINKEDIT")
            .cloned();
        macho::parse_from(
            &head,
            &ImageSource {
                cache: self,
                linkedit,
                segments: false,
            },
        )
        .map_err(|e| format!("image at {addr:#x}: {e}"))
    }

    /// The addresses the exports trie of the image `m` (read with
    /// [`Cache::image`] or [`Cache::tables`]) names for its regular exports.
    pub fn exports(&self, m: &MachO) -> Vec<u64> {
        let linkedit = m
            .segment_commands
            .iter()
            .find(|s| s.name == "__LINKEDIT")
            .cloned();
        let src = ImageSource {
            cache: self,
            linkedit,
            segments: false,
        };
        m.exports(&src)
            .into_iter()
            .filter_map(|(_, a, _)| a)
            .collect()
    }

    /// The pointers the slide info lists between `lo` and `hi`.
    ///
    /// # Errors
    ///
    /// The slide info is not version 2 (x86_64) or 5 (arm64e), or lies
    /// outside its file.
    pub fn rebases(&self, lo: u64, hi: u64) -> Result<Vec<Rebase>, String> {
        let mut out = Vec::new();
        for m in &self.mappings {
            if m.slide.1 == 0 || m.addr >= hi || m.addr + m.size <= lo {
                continue;
            }
            let h = &self.handles[m.file];
            let head = read_at(h, m.slide.0, 4).ok_or("the slide info is cut short")?;
            match u32_at(&head, 0) {
                2 => slide_v2(h, m, lo, hi, &mut out)?,
                5 => slide_v5(h, m, lo, hi, &mut out)?,
                v => return Err(format!("slide info version {v} is not read yet")),
            }
        }
        out.retain(|r| r.at >= lo && r.at < hi);
        out.sort_by_key(|r| r.at);
        Ok(out)
    }

    /// The install paths `image` links, resolved to images of the cache,
    /// in link order; names the cache lacks are left out (a weak link).
    pub fn linked(&self, image: &MachO) -> Vec<&Image> {
        image
            .dylibs
            .iter()
            .filter_map(|d| self.find(&d.name))
            .collect()
    }

    /// The images `roots` link, directly or not, each once, breadth first,
    /// the roots first.
    ///
    /// # Errors
    ///
    /// An image does not parse.
    pub fn closure(&self, roots: &[&str]) -> Result<Vec<Image>, String> {
        let mut out: Vec<Image> = Vec::new();
        let mut queue: std::collections::VecDeque<Image> =
            roots.iter().filter_map(|r| self.find(r).cloned()).collect();
        while let Some(i) = queue.pop_front() {
            if out.iter().any(|o| o.addr == i.addr) {
                continue;
            }
            let m = self.commands(i.addr)?;
            for l in self.linked(&m) {
                if !out.iter().any(|o| o.addr == l.addr) {
                    queue.push_back(l.clone());
                }
            }
            out.push(i);
        }
        Ok(out)
    }
}

/// A source with no bytes: parses the load commands only.
struct Commands;

impl Source for Commands {
    fn bytes(&self, _: u64, _: u64) -> Option<Cow<'_, [u8]>> {
        Some(Cow::Owned(Vec::new()))
    }

    fn segment(&self, _: &SegmentCommand, _: u64) -> Option<Cow<'_, [u8]>> {
        Some(Cow::Owned(Vec::new()))
    }
}

/// An image's bytes read through the cache's memory: segments by address,
/// the offsets of its load commands through its `__LINKEDIT` segment.
struct ImageSource<'c> {
    cache: &'c Cache,
    linkedit: Option<SegmentCommand>,
    segments: bool,
}

impl Source for ImageSource<'_> {
    fn bytes(&self, offset: u64, size: u64) -> Option<Cow<'_, [u8]>> {
        let l = self.linkedit.as_ref()?;
        let at = l.vmaddr + offset.checked_sub(l.fileoff)?;
        self.cache.read(at, size).map(Cow::Owned)
    }

    fn segment(&self, seg: &SegmentCommand, size: u64) -> Option<Cow<'_, [u8]>> {
        if seg.name == "__LINKEDIT" || !self.segments {
            return Some(Cow::Owned(Vec::new()));
        }
        self.cache.read(seg.vmaddr, size).map(Cow::Owned)
    }
}

/// The pages of mapping `m` its slide info lists, between `lo` and `hi`:
/// each page's address and bytes, and the page's start word.
fn slide_pages(
    h: &Mutex<File>,
    m: &Mapping,
    page: u64,
    starts: &[u8],
    lo: u64,
    hi: u64,
) -> Result<Vec<(u64, Vec<u8>, u16)>, String> {
    let mut v = Vec::new();
    for p in 0..starts.len() / 2 {
        let start = u16::from_le_bytes([starts[2 * p], starts[2 * p + 1]]);
        let page_addr = m.addr + p as u64 * page;
        if page_addr >= hi || page_addr + page <= lo {
            continue;
        }
        let bytes = read_at(h, m.file_offset + p as u64 * page, page as usize)
            .ok_or("a data page is cut short")?;
        v.push((page_addr, bytes, start));
    }
    Ok(v)
}

/// Slide info version 5 (arm64e): chains of 8-byte steps, plain pointers
/// with a top byte and authenticated ones with their signing.
fn slide_v5(
    h: &Mutex<File>,
    m: &Mapping,
    lo: u64,
    hi: u64,
    out: &mut Vec<Rebase>,
) -> Result<(), String> {
    let head = read_at(h, m.slide.0, 24).ok_or("the slide info is cut short")?;
    let page = u64::from(u32_at(&head, 4));
    let count = u32_at(&head, 8) as usize;
    let add = u64_at(&head, 16);
    let starts = read_at(h, m.slide.0 + 24, count * 2).ok_or("page starts cut short")?;
    for (page_addr, bytes, start) in slide_pages(h, m, page, &starts, lo, hi)? {
        if start == 0xffff {
            continue;
        }
        let mut off = u64::from(start);
        loop {
            let w = u64_at(&bytes, off as usize);
            let target = add + (w & ((1 << 34) - 1));
            let auth = w >> 63 == 1;
            out.push(Rebase {
                at: page_addr + off,
                target: if auth {
                    target
                } else {
                    target | (((w >> 34) & 0xff) << 56)
                },
                auth: auth.then_some((
                    if (w >> 51) & 1 == 1 { 2 } else { 0 },
                    (w >> 50) & 1 == 1,
                    ((w >> 34) & 0xffff) as u16,
                )),
            });
            let next = (w >> 52) & 0x7ff;
            if next == 0 {
                break;
            }
            off += next * 8;
            if off + 8 > page {
                return Err(format!("a slide chain leaves its page at {page_addr:#x}"));
            }
        }
    }
    Ok(())
}

/// Slide info version 2 (x86_64, `dyld_cache_slide_info2`): a page start
/// in 4-byte units, or an index into the extras when a page holds several
/// chains; each pointer's delta to the next sits under `delta_mask`, and a
/// nonzero value plus `value_add` is the target.
fn slide_v2(
    h: &Mutex<File>,
    m: &Mapping,
    lo: u64,
    hi: u64,
    out: &mut Vec<Rebase>,
) -> Result<(), String> {
    const NO_REBASE: u16 = 0x4000;
    const EXTRA: u16 = 0x8000;
    const END: u16 = 0x8000;
    const VALUE: u16 = 0x3fff;
    let head = read_at(h, m.slide.0, 40).ok_or("the slide info is cut short")?;
    let page = u64::from(u32_at(&head, 4));
    let (starts_at, count) = (u64::from(u32_at(&head, 8)), u32_at(&head, 12) as usize);
    let (extras_at, extras_count) = (u64::from(u32_at(&head, 16)), u32_at(&head, 20) as usize);
    let (delta_mask, add) = (u64_at(&head, 24), u64_at(&head, 32));
    if delta_mask == 0 {
        return Err("slide info version 2 with no delta mask".into());
    }
    let shift = delta_mask.trailing_zeros() - 2;
    let starts = read_at(h, m.slide.0 + starts_at, count * 2).ok_or("page starts cut short")?;
    let extras =
        read_at(h, m.slide.0 + extras_at, extras_count * 2).ok_or("page extras cut short")?;
    let extra = |i: usize| u16::from_le_bytes([extras[2 * i], extras[2 * i + 1]]);
    for (page_addr, bytes, start) in slide_pages(h, m, page, &starts, lo, hi)? {
        if start == NO_REBASE {
            continue;
        }
        let mut chains = Vec::new();
        if start & EXTRA != 0 {
            let mut i = usize::from(start & VALUE);
            loop {
                if i >= extras_count {
                    return Err(format!("page extras end early at {page_addr:#x}"));
                }
                let e = extra(i);
                chains.push(u64::from(e & VALUE) * 4);
                if e & END != 0 {
                    break;
                }
                i += 1;
            }
        } else {
            chains.push(u64::from(start) * 4);
        }
        for mut off in chains {
            loop {
                if off + 8 > page {
                    return Err(format!("a slide chain leaves its page at {page_addr:#x}"));
                }
                let w = u64_at(&bytes, off as usize);
                let value = w & !delta_mask;
                if value != 0 {
                    out.push(Rebase {
                        at: page_addr + off,
                        target: value + add,
                        auth: None,
                    });
                }
                let delta = (w & delta_mask) >> shift;
                if delta == 0 {
                    break;
                }
                off += delta;
            }
        }
    }
    Ok(())
}
