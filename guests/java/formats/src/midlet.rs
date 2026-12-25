//! The MIDlet suite's attributes (MIDP 1.0, JSR 37, and MIDP 2.0, JSR 118):
//! the merge of the JAD over the JAR manifest, the required attributes, the
//! `MIDlet-<n>` entries and the profile and configuration versions.
//!
//! relift never verifies signatures, so every suite is untrusted, and for an
//! untrusted suite both specifications let the descriptor's value win over
//! the manifest's, except that `MIDlet-Name`, `MIDlet-Version` and
//! `MIDlet-Vendor` must be identical in both.

use std::fmt;

use crate::manifest::Section;

/// The attributes that must agree between the JAD and the manifest.
pub const IDENTITY: [&str; 3] = ["MIDlet-Name", "MIDlet-Version", "MIDlet-Vendor"];

/// Why a suite's attributes were refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SuiteError {
    /// A required attribute is missing from both files.
    Missing {
        /// The attribute's name.
        name: &'static str,
    },
    /// An identity attribute differs between the JAD and the manifest.
    Mismatch {
        /// The attribute's name.
        name: &'static str,
        /// The JAD's value.
        jad: String,
        /// The manifest's value.
        manifest: String,
    },
    /// A `MIDlet-<n>` value is not `name, icon, class`.
    BadMidlet {
        /// The attribute's number.
        number: u32,
        /// The value as written.
        value: String,
    },
    /// `MIDlet-1` is missing or the numbers have a gap.
    MidletNumbering {
        /// The first number with no attribute while a later one exists, or
        /// 1 when there is none.
        missing: u32,
    },
    /// A profile or configuration value names no known version.
    BadVersion {
        /// The attribute's name.
        name: &'static str,
        /// The value as written.
        value: String,
    },
    /// `MIDlet-Jar-Size` is not a decimal byte count, or differs from the
    /// JAR's size.
    JarSize {
        /// The value as written.
        value: String,
        /// The JAR's size, when known.
        actual: Option<u64>,
    },
}

impl fmt::Display for SuiteError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Missing { name } => write!(f, "required attribute {name} is missing"),
            Self::Mismatch {
                name,
                jad,
                manifest,
            } => write!(
                f,
                "{name} is {jad:?} in the JAD and {manifest:?} in the manifest"
            ),
            Self::BadMidlet { number, value } => {
                write!(f, "MIDlet-{number} {value:?} is not \"name, icon, class\"")
            }
            Self::MidletNumbering { missing } => {
                write!(f, "MIDlet-{missing} is missing")
            }
            Self::BadVersion { name, value } => {
                write!(f, "{name} {value:?} names no known version")
            }
            Self::JarSize { value, actual } => match actual {
                Some(n) => write!(
                    f,
                    "MIDlet-Jar-Size {value:?} does not match the JAR ({n} bytes)"
                ),
                None => write!(f, "MIDlet-Jar-Size {value:?} is not a byte count"),
            },
        }
    }
}

impl std::error::Error for SuiteError {}

/// One `MIDlet-<n>` entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MidletEntry {
    /// The number `n`.
    pub number: u32,
    /// The name shown to the user.
    pub name: String,
    /// The icon's path in the JAR, if any.
    pub icon: Option<String>,
    /// The class that extends `javax.microedition.midlet.MIDlet`.
    pub class: String,
}

/// A MIDP version.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Midp {
    /// MIDP 1.0 (JSR 37).
    V1_0,
    /// MIDP 2.0 (JSR 118).
    V2_0,
    /// MIDP 2.1 (JSR 118 maintenance release).
    V2_1,
}

/// A CLDC version.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Cldc {
    /// CLDC 1.0 (JSR 30): no floating point.
    V1_0,
    /// CLDC 1.1 (JSR 139).
    V1_1,
}

/// The merged attributes of a suite.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Suite {
    /// Every attribute after the merge, manifest order first, then
    /// descriptor-only ones.
    pub attrs: Section,
    /// The `MIDlet-<n>` entries in number order.
    pub midlets: Vec<MidletEntry>,
    /// The highest profile `MicroEdition-Profile` lists.
    pub profile: Midp,
    /// The configuration `MicroEdition-Configuration` names.
    pub configuration: Cldc,
}

fn parse_profile(value: &str) -> Option<Midp> {
    value
        .split([' ', ',', '\t'])
        .filter(|s| !s.is_empty())
        .filter_map(|p| match p {
            "MIDP-1.0" => Some(Midp::V1_0),
            "MIDP-2.0" => Some(Midp::V2_0),
            "MIDP-2.1" => Some(Midp::V2_1),
            _ => None,
        })
        .max()
}

fn parse_configuration(value: &str) -> Option<Cldc> {
    value
        .split([' ', ',', '\t'])
        .filter(|s| !s.is_empty())
        .filter_map(|p| match p {
            "CLDC-1.0" => Some(Cldc::V1_0),
            "CLDC-1.1" => Some(Cldc::V1_1),
            _ => None,
        })
        .max()
}

fn parse_midlet(number: u32, value: &str) -> Result<MidletEntry, SuiteError> {
    let bad = || SuiteError::BadMidlet {
        number,
        value: value.to_owned(),
    };
    let parts: Vec<&str> = value.split(',').map(str::trim).collect();
    if parts.len() != 3 || parts[0].is_empty() || parts[2].is_empty() {
        return Err(bad());
    }
    Ok(MidletEntry {
        number,
        name: parts[0].to_owned(),
        icon: (!parts[1].is_empty()).then(|| parts[1].to_owned()),
        class: parts[2].to_owned(),
    })
}

fn midlet_number(name: &str) -> Option<u32> {
    let rest = name
        .get(..7)?
        .eq_ignore_ascii_case("MIDlet-")
        .then(|| &name[7..])?;
    if rest.is_empty() || !rest.bytes().all(|b| b.is_ascii_digit()) || rest.starts_with('0') {
        return None;
    }
    rest.parse().ok()
}

impl Suite {
    /// Merges a JAD (if any) over the manifest's main section and checks
    /// the result.
    ///
    /// coverage: java/jad MIDlet-Name MIDlet-Version MIDlet-Vendor MIDlet-n MicroEdition-Profile MicroEdition-Configuration MIDlet-Jar-Size
    /// `jar_size` is the JAR's length, checked against
    /// `MIDlet-Jar-Size` when the JAD gives one.
    ///
    /// # Errors
    ///
    /// An identity attribute differs, a required attribute is missing, the
    /// `MIDlet-<n>` entries are malformed or have a gap, a version names
    /// nothing known, or the JAR size disagrees.
    pub fn merge(
        manifest: &Section,
        jad: Option<&Section>,
        jar_size: Option<u64>,
    ) -> Result<Self, SuiteError> {
        let mut attrs: Vec<(String, String)> = manifest.attrs().to_vec();
        if let Some(jad) = jad {
            for name in IDENTITY {
                if let (Some(j), Some(m)) = (jad.get(name), manifest.get(name))
                    && j != m
                {
                    return Err(SuiteError::Mismatch {
                        name,
                        jad: j.to_owned(),
                        manifest: m.to_owned(),
                    });
                }
            }
            for (k, v) in jad.attrs() {
                match attrs.iter_mut().find(|(n, _)| n.eq_ignore_ascii_case(k)) {
                    Some(slot) => slot.1.clone_from(v),
                    None => attrs.push((k.clone(), v.clone())),
                }
            }
            if let Some(value) = jad.get("MIDlet-Jar-Size") {
                let parsed: Option<u64> = value.parse().ok();
                match (parsed, jar_size) {
                    (None, _) => {
                        return Err(SuiteError::JarSize {
                            value: value.to_owned(),
                            actual: None,
                        });
                    }
                    (Some(n), Some(actual)) if n != actual => {
                        return Err(SuiteError::JarSize {
                            value: value.to_owned(),
                            actual: Some(actual),
                        });
                    }
                    _ => {}
                }
            }
        }
        let mut merged = Section::default();
        for (k, v) in attrs {
            merged.insert(k, v);
        }
        for name in IDENTITY {
            if merged.get(name).is_none() {
                return Err(SuiteError::Missing { name });
            }
        }
        let profile_value = merged
            .get("MicroEdition-Profile")
            .ok_or(SuiteError::Missing {
                name: "MicroEdition-Profile",
            })?;
        let profile = parse_profile(profile_value).ok_or_else(|| SuiteError::BadVersion {
            name: "MicroEdition-Profile",
            value: profile_value.to_owned(),
        })?;
        let config_value = merged
            .get("MicroEdition-Configuration")
            .ok_or(SuiteError::Missing {
                name: "MicroEdition-Configuration",
            })?;
        let configuration =
            parse_configuration(config_value).ok_or_else(|| SuiteError::BadVersion {
                name: "MicroEdition-Configuration",
                value: config_value.to_owned(),
            })?;
        let mut numbered: Vec<(u32, &str)> = merged
            .attrs()
            .iter()
            .filter_map(|(k, v)| midlet_number(k).map(|n| (n, v.as_str())))
            .collect();
        numbered.sort_by_key(|&(n, _)| n);
        for (i, &(n, _)) in numbered.iter().enumerate() {
            let want = u32::try_from(i + 1).unwrap_or(u32::MAX);
            if n != want {
                return Err(SuiteError::MidletNumbering { missing: want });
            }
        }
        if numbered.is_empty() {
            return Err(SuiteError::MidletNumbering { missing: 1 });
        }
        let midlets = numbered
            .iter()
            .map(|&(n, v)| parse_midlet(n, v))
            .collect::<Result<Vec<_>, _>>()?;
        Ok(Self {
            attrs: merged,
            midlets,
            profile,
            configuration,
        })
    }
}
