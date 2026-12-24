//! The `resources.arsc` table: entries by `0x7f......` id, their values per
//! configuration, reference resolution and the configurations present.

use apk_info_axml::ARSC;
use apk_info_axml::structs::{ResTableEntry, ResourceValueType};
use std::fmt;

const MAX_REFERENCE_DEPTH: usize = 8;

/// Why a resource table was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ResourcesError(pub String);

impl fmt::Display for ResourcesError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "malformed resources.arsc: {}", self.0)
    }
}

impl std::error::Error for ResourcesError {}

/// The value of one resource in one configuration.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Value {
    /// A reference to another resource id.
    Reference(u32),
    /// A plain value as text: a string, a file path, a number, a color.
    Text(String),
    /// A bag (array, style, plurals) with this many items.
    Bag(usize),
}

/// One resource and its values.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Resource {
    /// The id, such as `0x7f070000`.
    pub id: u32,
    /// The type and name, such as `string/app_name`.
    pub name: String,
    /// The value per configuration; the default configuration is `""`.
    pub values: Vec<(String, Value)>,
}

/// A parsed resource table.
pub struct ResourceTable {
    arsc: ARSC,
}

impl fmt::Debug for ResourceTable {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("ResourceTable")
            .field("configs", &self.configs())
            .finish()
    }
}

/// The id a reference written as `@7f070000` or `@0x7f070000` names.
#[must_use]
pub fn parse_reference(text: &str) -> Option<u32> {
    let hex = text.strip_prefix('@')?;
    let hex = hex.strip_prefix("0x").unwrap_or(hex);
    if hex.is_empty() || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    u32::from_str_radix(hex, 16).ok()
}

impl ResourceTable {
    /// Parses the bytes of a `resources.arsc`.
    ///
    /// # Errors
    ///
    /// The bytes are not a resource table.
    pub fn parse(bytes: &[u8]) -> Result<Self, ResourcesError> {
        let size = bytes
            .get(4..8)
            .map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
        if size as usize > bytes.len() {
            return Err(ResourcesError(format!(
                "the header says {size} bytes, the data has {}",
                bytes.len()
            )));
        }
        let mut input = bytes;
        let arsc = ARSC::new(&mut input).map_err(|e| ResourcesError(e.to_string()))?;
        if !arsc.anomalies().is_empty() {
            let codes: Vec<&str> = arsc.anomalies().iter().map(|a| a.code()).collect();
            return Err(ResourcesError(format!("damaged: {}", codes.join(", "))));
        }
        Ok(Self { arsc })
    }

    /// Every configuration present, as aapt2 prints it (`""` is the
    /// default), sorted.
    #[must_use]
    pub fn configs(&self) -> Vec<String> {
        let mut out: Vec<String> = self
            .arsc
            .packages()
            .flat_map(|p| p.resources.keys().map(|c| c.as_string()))
            .collect();
        out.sort();
        out.dedup();
        out
    }

    /// The configurations that name a locale, such as `fr` or `en-rGB`.
    #[must_use]
    pub fn locales(&self) -> Vec<String> {
        let mut out: Vec<String> = self
            .arsc
            .packages()
            .flat_map(|p| p.resources.keys().filter(|c| c.locale != 0))
            .map(|c| c.as_string())
            .collect();
        out.sort();
        out.dedup();
        out
    }

    /// The package names in the table.
    #[must_use]
    pub fn package_names(&self) -> Vec<String> {
        let mut out: Vec<String> = self.arsc.packages().map(|p| p.header.name()).collect();
        out.sort();
        out
    }

    fn lookup(&self, id: u32, config: &str) -> Option<Value> {
        let package = self
            .arsc
            .packages()
            .find(|p| p.header.id & 0xff == id >> 24)?;
        let type_id = ((id >> 16) & 0xff) as u8;
        let entry_id = (id & 0xffff) as u16;
        let (_, types) = package
            .resources
            .iter()
            .find(|(c, _)| c.as_string() == config)?;
        let entry = types.get(&type_id)?.find(entry_id)?;
        match entry {
            ResTableEntry::Default(e) => Some(match e.value.data_type {
                ResourceValueType::Reference => Value::Reference(e.value.data),
                _ => Value::Text(self.arsc.value_to_string(&e.value)),
            }),
            ResTableEntry::Complex(e) => Some(Value::Bag(e.values.len())),
            ResTableEntry::Compact(_) | ResTableEntry::NoEntry => None,
        }
    }

    /// The name, such as `string/app_name`, of a resource id.
    #[must_use]
    pub fn name(&self, id: u32) -> Option<String> {
        self.arsc.get_resource_name(id)
    }

    /// The value of a resource in one configuration (`""` is the default),
    /// without falling back.
    #[must_use]
    pub fn value_in(&self, id: u32, config: &str) -> Option<Value> {
        self.lookup(id, config)
    }

    /// The text a resource has in `config`, falling back to the default
    /// configuration and following references.
    #[must_use]
    pub fn resolve(&self, id: u32, config: &str) -> Option<String> {
        let mut id = id;
        for _ in 0..MAX_REFERENCE_DEPTH {
            let value = self.lookup(id, config).or_else(|| self.lookup(id, ""))?;
            match value {
                Value::Reference(next) if next != id => id = next,
                Value::Text(text) => return Some(text),
                Value::Reference(_) | Value::Bag(_) => return None,
            }
        }
        None
    }

    /// The text of a manifest attribute value: a `@7f......` reference is
    /// resolved in the default configuration, other text is returned as is.
    #[must_use]
    pub fn resolve_attribute(&self, value: &str) -> Option<String> {
        match parse_reference(value) {
            Some(id) => self.resolve(id, ""),
            None => Some(value.to_owned()),
        }
    }

    /// Every resource of every package, sorted by id, with all its values.
    #[must_use]
    pub fn resources(&self) -> Vec<Resource> {
        let mut ids = Vec::new();
        for package in self.arsc.packages() {
            let package_id = package.header.id & 0xff;
            for types in package.resources.values() {
                for (&type_id, entries) in types {
                    let count = entries
                        .entry_ids
                        .as_ref()
                        .map_or(entries.entries.len(), Vec::len);
                    for position in 0..count {
                        let entry_id = entries
                            .entry_ids
                            .as_ref()
                            .map_or(position as u16, |ids| ids[position]);
                        ids.push(package_id << 24 | u32::from(type_id) << 16 | u32::from(entry_id));
                    }
                }
            }
        }
        ids.sort_unstable();
        ids.dedup();
        let configs = self.configs();
        ids.into_iter()
            .filter_map(|id| {
                let values: Vec<(String, Value)> = configs
                    .iter()
                    .filter_map(|c| self.lookup(id, c).map(|v| (c.clone(), v)))
                    .collect();
                if values.is_empty() {
                    return None;
                }
                Some(Resource {
                    id,
                    name: self.name_any(id)?,
                    values,
                })
            })
            .collect()
    }

    fn name_any(&self, id: u32) -> Option<String> {
        self.arsc.get_resource_name(id)
    }
}
