use std::io::ErrorKind;
use std::path::Path;

use relift_orbis_formats::ParamJson;
use relift_stage::BoxError;

const DEFAULT_FLEXIBLE_BYTES: u64 = 448 * 1024 * 1024;
const EXTENDED: u64 = 1 << 22;
const PARAM_FILES: [&str; 3] = ["param.json", "target-param.json", "origin-param.json"];

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Parameters {
    pub(super) flexible_bytes: u64,
    pub(super) extended: bool,
}

impl Default for Parameters {
    fn default() -> Self {
        Self {
            flexible_bytes: DEFAULT_FLEXIBLE_BYTES,
            extended: false,
        }
    }
}

fn parse(bytes: &[u8]) -> Result<Option<Parameters>, BoxError> {
    let param = ParamJson::parse(bytes)?;
    if param.raw.contains_key("applicationCategoryType") {
        let category = param
            .category()
            .ok_or("applicationCategoryType must be an unsigned integer")?;
        if category != 0 {
            return Ok(None);
        }
    }
    let flexible_bytes = param.kernel().flexible_memory_size;
    if let Some(kernel) = param.raw.get("kernel") {
        let kernel = kernel.as_object().ok_or("kernel must be an object")?;
        if kernel.contains_key("flexibleMemorySize") && flexible_bytes.is_none() {
            return Err("kernel.flexibleMemorySize must be an unsigned integer size".into());
        }
    }
    if let Some(attribute3) = param.raw.get("attribute3")
        && attribute3.as_u64().is_none()
    {
        return Err("attribute3 must be an unsigned integer".into());
    }
    Ok(Some(Parameters {
        flexible_bytes: flexible_bytes.unwrap_or(DEFAULT_FLEXIBLE_BYTES),
        extended: param.attributes()[2] & EXTENDED != 0,
    }))
}

pub(super) fn snapshot(ps5: bool, app: Option<&Path>) -> Result<Option<Parameters>, BoxError> {
    if !ps5 {
        return Ok(None);
    }
    let Some(app) = app else {
        return Ok(Some(Parameters::default()));
    };
    let sys = app.join("sce_sys");
    let mut agreed = None;
    for name in PARAM_FILES {
        let path = sys.join(name);
        let bytes = match std::fs::read(&path) {
            Ok(bytes) => bytes,
            Err(e) if e.kind() == ErrorKind::NotFound => continue,
            Err(e) => return Err(format!("{}: {e}", path.display()).into()),
        };
        let memory = parse(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
        if let Some((other, first)) = agreed {
            if first != memory {
                return Err(format!(
                    "ambiguous PS5 package memory parameters: {other} conflicts with {name}; effective file precedence is unverified"
                )
                .into());
            }
        } else {
            agreed = Some((name, memory));
        }
    }
    Ok(agreed.map_or_else(|| Some(Parameters::default()), |(_, memory)| memory))
}
