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
    members: &[(u16, usize)],
    boot: u16,
    limit: usize,
    alignment: usize,
    align_packed_offsets: bool,
) -> Option<Range<usize>> {
    let mut packed = 0usize;
    let mut used = 0;
    let mut selected = None;
    for &(id, size) in members {
        let start = align(if align_packed_offsets { packed } else { used }, alignment).ok()?;
        let end = start.checked_add(size)?;
        if start < used || end > limit {
            return None;
        }
        packed = packed.checked_add(size)?;
        used = end;
        if id == boot {
            selected = Some(start..end);
        }
    }
    if used == limit { selected } else { None }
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

pub(crate) struct Archive<'a> {
    pub boot: &'a [u8],
    pub omitted_contents: usize,
    pub meta: Option<Meta>,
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
            omitted_contents: 0,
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
    let records = range(tmd, 0x9C4, count * 0x30)?;
    let mut seen = [0u8; INDEX_SIZE];
    let mut members = Vec::with_capacity(count);
    for record in records.as_chunks::<0x30>().0 {
        let id = u16::from_be_bytes(field(record, 4)?);
        let byte = usize::from(id) / 8;
        let bit = 0x80 >> (id % 8);
        if seen[byte] & bit != 0 {
            return Err(format!("duplicate CIA content index {id:#06x}").into());
        }
        seen[byte] |= bit;
        if index[byte] & bit == 0 {
            continue;
        }
        if u16::from_be_bytes(field(record, 6)?) & 1 != 0 {
            return Err(format!("encrypted CIA content {id:#06x} is not supported").into());
        }
        let size = usize::try_from(u64::from_be_bytes(field(record, 8)?))?;
        if size == 0 {
            return Err(format!("CIA content {id:#06x} has zero size").into());
        }
        members.push((id, size));
    }
    for (byte, (&included, known)) in index.iter().zip(seen).enumerate() {
        let unknown = included & !known;
        if unknown != 0 {
            let id = byte * 8 + unknown.leading_zeros() as usize;
            return Err(format!("CIA bitmap index {id:#06x} has no TMD record").into());
        }
    }
    if !members.iter().any(|&(id, _)| id == boot) {
        return Err(absent_boot.into());
    }
    let tool = layout(&members, boot, contents.len(), 0x10, true);
    let wiki = layout(&members, boot, contents.len(), 0x40, false);
    let selected = match (tool, wiki) {
        (Some(a), Some(b)) if a != b => return Err("CIA boot content layout is ambiguous".into()),
        (Some(extent), _) | (_, Some(extent)) => extent,
        (None, None) => {
            return Err(
                "CIA content ranges exceed the declared section or leave unaccounted bytes".into(),
            );
        }
    };
    Ok(Archive {
        boot: &contents[selected],
        omitted_contents: count - members.len(),
        meta: optional_meta(footer).map_err(|_| damaged_info)?,
    })
}
