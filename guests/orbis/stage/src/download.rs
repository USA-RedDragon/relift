use std::io::ErrorKind;
use std::path::Path;

use relift_orbis_formats::ParamJson;

pub(super) struct Mount {
    pub(super) title_id: String,
    pub(super) declared_size: u64,
}

fn parse(bytes: &[u8]) -> Result<Option<Mount>, &'static str> {
    let param = ParamJson::parse(bytes).map_err(|_| "invalid JSON")?;
    let title_id = param.title_id().filter(|id| {
        let bytes = id.as_bytes();
        bytes.len() == 9
            && bytes[..4].iter().all(u8::is_ascii_uppercase)
            && bytes[4..].iter().all(u8::is_ascii_digit)
    });
    let title_id = title_id.ok_or("missing or invalid titleId")?;
    let Some(size) = param.raw.get("downloadDataSize") else {
        return Ok(None);
    };
    let declared_size = size.as_u64().ok_or("invalid downloadDataSize")?;
    Ok((declared_size > 0).then(|| Mount {
        title_id: title_id.to_owned(),
        declared_size,
    }))
}

pub(super) fn snapshot(ps5: bool, app: Option<&Path>) -> Option<Mount> {
    let app = app.filter(|_| ps5)?;
    let sys = app.join("sce_sys");
    for name in ["target-param.json", "param.json"] {
        let result = match std::fs::read(sys.join(name)) {
            Ok(bytes) => parse(&bytes),
            Err(error) if error.kind() == ErrorKind::NotFound => continue,
            Err(_) => Err("unreadable metadata"),
        };
        match result {
            Ok(mount) => return mount,
            Err(reason) => {
                eprintln!("warning: PS5 /download0 disabled: {name}: {reason}");
                return None;
            }
        }
    }
    None
}
