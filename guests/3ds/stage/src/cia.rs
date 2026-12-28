use relift_stage::BoxError;
use std::ops::Range;

const HEADER_SIZE: usize = 0x2020;
const INDEX_SIZE: usize = 0x2000;

pub(crate) fn recognizes(bytes: &[u8]) -> bool {
    let Some(prefix) = bytes.first_chunk::<8>() else {
        return false;
    };
    u32::from_le_bytes([prefix[0], prefix[1], prefix[2], prefix[3]]) >= HEADER_SIZE as u32
        && prefix[4..6] == [0, 0]
        && matches!(&prefix[6..8], [0, 0] | [0xff, 0])
}

fn range(bytes: &[u8], start: usize, size: usize) -> Result<&[u8], BoxError> {
    let end = start.checked_add(size).ok_or("CIA range overflows")?;
    bytes
        .get(start..end)
        .ok_or_else(|| "CIA range exceeds its section".into())
}

fn field<const N: usize>(bytes: &[u8], start: usize) -> Result<[u8; N], BoxError> {
    Ok(range(bytes, start, N)?.try_into()?)
}

fn align(at: usize, by: usize) -> Result<usize, BoxError> {
    Ok(at.checked_add(by - 1).ok_or("CIA alignment overflows")? & !(by - 1))
}

fn section<'a>(bytes: &'a [u8], at: &mut usize, size: usize) -> Result<&'a [u8], BoxError> {
    if size == 0 {
        return Ok(&[]);
    }
    let start = align(*at, 0x40)?;
    let data = range(bytes, start, size)?;
    *at = start + data.len();
    Ok(data)
}

fn metadata(bytes: &[u8]) -> Result<&[u8], BoxError> {
    let start = match u32::from_be_bytes(field(bytes, 0)?) {
        0x0001_0000 | 0x0001_0003 => 0x240,
        0x0001_0001 | 0x0001_0004 => 0x140,
        0x0001_0002 | 0x0001_0005 => 0x80,
        _ => return Err("unknown CIA metadata envelope".into()),
    };
    bytes
        .get(start..)
        .ok_or_else(|| "truncated CIA metadata".into())
}

fn layout(
    members: &[(Record, usize)],
    limit: usize,
    alignment: usize,
    align_packed_offsets: bool,
) -> Option<Vec<Range<usize>>> {
    let mut packed = 0usize;
    let mut used = 0;
    let mut extents = Vec::with_capacity(members.len());
    for &(_, size) in members {
        let start = align(if align_packed_offsets { packed } else { used }, alignment).ok()?;
        let end = start.checked_add(size)?;
        if start < used || end > limit {
            return None;
        }
        packed = packed.checked_add(size)?;
        used = end;
        extents.push(start..end);
    }
    (used == limit).then_some(extents)
}

pub(crate) struct Meta {
    pub dependencies: [u64; 48],
    pub core_version: u32,
    pub icon: Option<relift_3ds_formats::Smdh>,
}

fn optional_meta(bytes: &[u8]) -> Result<Option<Meta>, BoxError> {
    if bytes.is_empty() {
        return Ok(None);
    }
    let icon_data = bytes.get(0x400..).ok_or("truncated CIA metadata footer")?;
    let mut dependencies = [0; 48];
    for (slot, raw) in dependencies
        .iter_mut()
        .zip(bytes[..0x180].as_chunks::<8>().0)
    {
        *slot = u64::from_le_bytes(*raw);
    }
    let core_version = u32::from_le_bytes(field(bytes, 0x300)?);
    let icon = match icon_data.len() {
        0 => None,
        relift_3ds_formats::smdh::SIZE => Some(
            relift_3ds_formats::Smdh::parse(icon_data)
                .map_err(|e| format!("invalid CIA metadata icon: {e}"))?,
        ),
        _ => return Err("invalid CIA metadata icon size".into()),
    };
    Ok(Some(Meta {
        dependencies,
        core_version,
        icon,
    }))
}

pub(crate) struct Title {
    pub format_version: u8,
    pub system_version: u64,
    pub title_id: u64,
    pub title_type: u32,
    pub group_id: u16,
    pub version: u16,
    pub save_size: u32,
    pub private_save_size: u32,
    pub srl_flag: u8,
    pub record_count: usize,
    pub group_count: usize,
    pub groups_verified: Option<bool>,
}

impl Title {
    fn parse(tmd: &[u8], records: &[[u8; 0x30]]) -> Result<Self, BoxError> {
        let info = range(tmd, 0xC4, 64 * 0x24)?;
        let expected: [u8; 32] = field(tmd, 0xA4)?;
        let mut group_count = 0;
        let mut checked = 0;
        let mut valid = expected == relift_stage::sha256(info);
        for group in info.as_chunks::<0x24>().0 {
            let start = usize::from(u16::from_be_bytes(field(group, 0)?));
            let count = usize::from(u16::from_be_bytes(field(group, 2)?));
            if count == 0 {
                continue;
            }
            group_count += 1;
            let end = start + count;
            if start == checked
                && let Some(chunk) = records.get(start..end)
            {
                valid &= field::<32>(group, 4)? == relift_stage::sha256(chunk.as_flattened());
                checked = end;
            } else {
                valid = false;
            }
        }
        Ok(Self {
            format_version: field::<1>(tmd, 0x40)?[0],
            system_version: u64::from_be_bytes(field(tmd, 0x44)?),
            title_id: u64::from_be_bytes(field(tmd, 0x4C)?),
            title_type: u32::from_be_bytes(field(tmd, 0x54)?),
            group_id: u16::from_be_bytes(field(tmd, 0x58)?),
            version: u16::from_be_bytes(field(tmd, 0x9C)?),
            save_size: u32::from_le_bytes(field(tmd, 0x5A)?),
            private_save_size: u32::from_le_bytes(field(tmd, 0x5E)?),
            srl_flag: field::<1>(tmd, 0x66)?[0],
            record_count: records.len(),
            group_count,
            groups_verified: (group_count != 0 || expected != [0; 32])
                .then_some(valid && checked == records.len()),
        })
    }
}

#[derive(Clone, Copy)]
pub(crate) struct Record {
    pub id: u32,
    pub index: u16,
    pub flags: u16,
    pub size: u64,
    pub digest: [u8; 32],
}

impl Record {
    fn parse(bytes: &[u8]) -> Result<Self, BoxError> {
        Ok(Self {
            id: u32::from_be_bytes(field(bytes, 0)?),
            index: u16::from_be_bytes(field(bytes, 4)?),
            flags: u16::from_be_bytes(field(bytes, 6)?),
            size: u64::from_be_bytes(field(bytes, 8)?),
            digest: field(bytes, 0x10)?,
        })
    }
}

pub(crate) struct Content<'a> {
    pub record: Record,
    pub bytes: Option<&'a [u8]>,
}

pub(crate) struct Archive<'a> {
    pub boot: &'a [u8],
    pub contents: Vec<Content<'a>>,
    pub omitted_contents: usize,
    pub meta: Option<Meta>,
    pub title: Option<Title>,
}

pub(crate) fn parse(bytes: &[u8]) -> Result<Archive<'_>, BoxError> {
    if !recognizes(bytes) {
        return Err("unsupported CIA header type or version".into());
    }
    let mut at = usize::try_from(u32::from_le_bytes(field(bytes, 0)?))?;
    let header = range(bytes, 0, at)?;
    let cert_size = usize::try_from(u32::from_le_bytes(field(header, 8)?))?;
    let ticket_size = usize::try_from(u32::from_le_bytes(field(header, 0xC)?))?;
    let tmd_size = usize::try_from(u32::from_le_bytes(field(header, 0x10)?))?;
    let meta_size = usize::try_from(u32::from_le_bytes(field(header, 0x14)?))?;
    let content_size = usize::try_from(u64::from_le_bytes(field(header, 0x18)?))?;
    let index = &header[0x20..HEADER_SIZE];
    section(bytes, &mut at, cert_size)?;
    let ticket = section(bytes, &mut at, ticket_size)?;
    let tmd = section(bytes, &mut at, tmd_size)?;
    let contents = section(bytes, &mut at, content_size)
        .map_err(|_| "CIA content section exceeds file bounds")?;
    let damaged_info = "The CIA's info section is damaged or incomplete.";
    let absent_boot = "The CIA does not contain its boot program.";
    let footer = section(bytes, &mut at, meta_size).map_err(|_| damaged_info)?;
    if header[6] == 0xff {
        if contents.is_empty() {
            return Err(absent_boot.into());
        }
        return Ok(Archive {
            boot: contents,
            contents: vec![Content {
                record: Record {
                    id: 0,
                    index: 0,
                    flags: 0,
                    size: contents.len() as u64,
                    digest: [0; 32],
                },
                bytes: Some(contents),
            }],
            omitted_contents: 0,
            title: None,
            meta: optional_meta(footer).map_err(|_| damaged_info)?,
        });
    }
    let ticket = metadata(ticket)?;
    let tmd = metadata(tmd)?;
    if field::<8>(ticket, 0x9C)? != field::<8>(tmd, 0x4C)? {
        return Err("CIA ticket and title metadata disagree on title ID".into());
    }
    let count = usize::from(u16::from_be_bytes(field(tmd, 0x9E)?));
    let boot = u16::from_be_bytes(field(tmd, 0xA0)?);
    let records = range(tmd, 0x9C4, count * 0x30)?.as_chunks::<0x30>().0;
    let mut seen = [0u8; INDEX_SIZE];
    let mut members = Vec::with_capacity(count);
    for record in records {
        let record = Record::parse(record)?;
        let id = record.index;
        let byte = usize::from(id) / 8;
        let bit = 0x80 >> (id % 8);
        if seen[byte] & bit != 0 {
            return Err(format!("duplicate CIA content index {id:#06x}").into());
        }
        seen[byte] |= bit;
        if index[byte] & bit == 0 {
            continue;
        }
        if record.flags & 1 != 0 {
            return Err(format!("encrypted CIA content {id:#06x} is not supported").into());
        }
        let size = usize::try_from(record.size)?;
        if size == 0 {
            return Err(format!("CIA content {id:#06x} has zero size").into());
        }
        members.push((record, size));
    }
    for (byte, (&included, known)) in index.iter().zip(seen).enumerate() {
        let unknown = included & !known;
        if unknown != 0 {
            let id = byte * 8 + unknown.leading_zeros() as usize;
            return Err(format!("CIA bitmap index {id:#06x} has no TMD record").into());
        }
    }
    let boot_at = members
        .iter()
        .position(|(record, _)| record.index == boot)
        .ok_or(absent_boot)?;
    let tool = layout(&members, contents.len(), 0x10, true);
    let wiki = layout(&members, contents.len(), 0x40, false);
    let (extents, alternate) = match (tool, wiki) {
        (Some(a), Some(b)) if a[boot_at] != b[boot_at] => {
            return Err("CIA boot content layout is ambiguous".into());
        }
        (Some(a), Some(b)) => (a, Some(b)),
        (Some(one), None) | (None, Some(one)) => (one, None),
        (None, None) => {
            return Err(
                "CIA content ranges exceed the declared section or leave unaccounted bytes".into(),
            );
        }
    };
    let boot = &contents[extents[boot_at].clone()];
    let omitted_contents = count - members.len();
    let members = members
        .into_iter()
        .zip(extents)
        .enumerate()
        .map(|(i, ((record, _), extent))| {
            let bytes = if alternate.as_ref().is_some_and(|other| other[i] != extent) {
                None
            } else {
                Some(&contents[extent])
            };
            Content { record, bytes }
        })
        .collect();
    Ok(Archive {
        boot,
        contents: members,
        omitted_contents,
        title: Some(Title::parse(tmd, records)?),
        meta: optional_meta(footer).map_err(|_| damaged_info)?,
    })
}
