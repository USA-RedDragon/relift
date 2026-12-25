//! `param.json`, the PS5 application parameter file
//! (`sce_sys/param.json`, also `origin-param.json` and
//! `target-param.json`): a JSON object with the title id, content id,
//! versions, category, localized titles and kernel memory sizes.
//!
//! The `asa` object (its sign strings) is dropped when the file is read and
//! never kept or exposed.

use serde_json::{Map, Value};

use crate::error::{Error, Result};

/// The kernel memory sizes a title asks for (`kernel`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Kernel {
    /// `cpuPageTableSize`.
    pub cpu_page_table_size: Option<u64>,
    /// `flexibleMemorySize`.
    pub flexible_memory_size: Option<u64>,
    /// `gpuPageTableSize`.
    pub gpu_page_table_size: Option<u64>,
}

/// A parsed `param.json`.
#[derive(Debug, Clone, PartialEq)]
pub struct ParamJson {
    /// The whole object, without `asa`.
    pub raw: Map<String, Value>,
}

fn bad<T>(m: impl Into<String>) -> Result<T> {
    Err(Error::Json(m.into()))
}

fn version(v: &Value) -> Option<u64> {
    match v {
        Value::Number(n) => n.as_u64(),
        Value::String(s) => {
            let t = s.trim();
            match t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
                Some(h) => u64::from_str_radix(h, 16).ok(),
                None => t.parse().ok(),
            }
        }
        _ => None,
    }
}

impl ParamJson {
    /// Reads a `param.json`. A UTF-8 byte order mark is skipped.
    /// coverage: orbis/formats param.json
    pub fn parse(b: &[u8]) -> Result<ParamJson> {
        let b = b.strip_prefix(&[0xEF, 0xBB, 0xBF]).unwrap_or(b);
        let v: Value = match serde_json::from_slice(b) {
            Ok(v) => v,
            Err(e) => return bad(e.to_string()),
        };
        let Value::Object(mut raw) = v else {
            return bad("the top level is not an object");
        };
        raw.remove("asa");
        Ok(ParamJson { raw })
    }

    fn str(&self, key: &str) -> Option<&str> {
        self.raw.get(key)?.as_str()
    }

    /// `titleId`, such as `PPSA01234`.
    pub fn title_id(&self) -> Option<&str> {
        self.str("titleId")
    }

    /// `contentId`.
    pub fn content_id(&self) -> Option<&str> {
        self.str("contentId")
    }

    /// `contentVersion`, such as `01.000.000`.
    pub fn content_version(&self) -> Option<&str> {
        self.str("contentVersion")
    }

    /// `masterVersion`.
    pub fn master_version(&self) -> Option<&str> {
        self.str("masterVersion")
    }

    /// `applicationCategoryType`: 0 for a game.
    pub fn category(&self) -> Option<u64> {
        self.raw.get("applicationCategoryType")?.as_u64()
    }

    /// `sdkVersion`, a hexadecimal string in the file.
    pub fn sdk_version(&self) -> Option<u64> {
        version(self.raw.get("sdkVersion")?)
    }

    /// `requiredSystemSoftwareVersion`, a hexadecimal string in the file.
    pub fn required_system_version(&self) -> Option<u64> {
        version(self.raw.get("requiredSystemSoftwareVersion")?)
    }

    /// `attribute`, `attribute2` and `attribute3`, 0 when absent.
    pub fn attributes(&self) -> [u64; 3] {
        ["attribute", "attribute2", "attribute3"]
            .map(|k| self.raw.get(k).and_then(Value::as_u64).unwrap_or(0))
    }

    /// `kernel`.
    pub fn kernel(&self) -> Kernel {
        let k = self.raw.get("kernel");
        let f = |n: &str| k.and_then(|k| k.get(n)).and_then(version);
        Kernel {
            cpu_page_table_size: f("cpuPageTableSize"),
            flexible_memory_size: f("flexibleMemorySize"),
            gpu_page_table_size: f("gpuPageTableSize"),
        }
    }

    /// `localizedParameters.defaultLanguage`.
    pub fn default_language(&self) -> Option<&str> {
        self.raw
            .get("localizedParameters")?
            .get("defaultLanguage")?
            .as_str()
    }

    /// The title name in `lang`, else in the default language.
    pub fn title_name(&self, lang: Option<&str>) -> Option<&str> {
        let l = self.raw.get("localizedParameters")?;
        let pick = |code: &str| l.get(code)?.get("titleName")?.as_str();
        lang.and_then(pick)
            .or_else(|| self.default_language().and_then(pick))
    }
}
