//! The manifest view over `AndroidManifest.xml` in Android binary XML.

use apk_info_axml::AXML;
use apk_info_xml::Element;
use std::collections::BTreeMap;
use std::fmt;

const ACTION_MAIN: &str = "android.intent.action.MAIN";
const CATEGORY_LAUNCHER: &str = "android.intent.category.LAUNCHER";
const NATIVE_ACTIVITY_LIB: &str = "android.app.lib_name";

/// Why a manifest was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ManifestError {
    /// The bytes are not well-formed Android binary XML.
    Axml(String),
    /// The parser recovered from defects, which an importer does not accept;
    /// the codes name them.
    Anomalies(Vec<&'static str>),
    /// The root element is not `<manifest>`.
    NotManifest(String),
    /// The manifest has no `package` attribute.
    MissingPackage,
}

impl fmt::Display for ManifestError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Axml(e) => write!(f, "malformed binary XML: {e}"),
            Self::Anomalies(codes) => write!(f, "damaged binary XML: {}", codes.join(", ")),
            Self::NotManifest(root) => write!(f, "root element is <{root}>, not <manifest>"),
            Self::MissingPackage => f.write_str("the manifest has no package attribute"),
        }
    }
}

impl std::error::Error for ManifestError {}

/// A `<uses-feature>`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Feature {
    /// The feature name, absent for an OpenGL ES requirement.
    pub name: Option<String>,
    /// The required OpenGL ES version, such as `0x00030001`.
    pub gl_es_version: Option<u32>,
    /// Whether the app requires it; the default is true.
    pub required: bool,
}

/// A `<meta-data>`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MetaData {
    /// The key.
    pub name: String,
    /// The `value` attribute.
    pub value: Option<String>,
    /// The `resource` attribute, a reference such as `@7f040000`.
    pub resource: Option<String>,
}

/// An `<activity>` or `<activity-alias>`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Activity {
    /// The class name, resolved against the package.
    pub name: String,
    /// The class an alias points at, resolved against the package.
    pub alias_of: Option<String>,
    /// The `exported` attribute.
    pub exported: Option<bool>,
    /// The `screenOrientation` attribute, such as `landscape`.
    pub screen_orientation: Option<String>,
    /// The `configChanges` flags, such as `orientation`.
    pub config_changes: Vec<String>,
    /// The `label` attribute as written: text or a `@7f......` reference.
    pub label: Option<String>,
    /// Whether an intent filter has `MAIN` with `LAUNCHER`.
    pub launcher: bool,
    /// Its `<meta-data>` children.
    pub meta_data: Vec<MetaData>,
    /// Every attribute by local name.
    pub attributes: BTreeMap<String, String>,
}

impl Activity {
    /// The value of a meta-data key.
    #[must_use]
    pub fn meta(&self, key: &str) -> Option<&str> {
        self.meta_data
            .iter()
            .find(|m| m.name == key)
            .and_then(|m| m.value.as_deref())
    }
}

/// The `<application>` element.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Application {
    /// The `name` attribute (the Application class), resolved.
    pub name: Option<String>,
    /// The `label` attribute as written.
    pub label: Option<String>,
    /// The `icon` attribute as written.
    pub icon: Option<String>,
    /// The `hasCode` attribute; true when absent.
    pub has_code: bool,
    /// The `debuggable` attribute; false when absent.
    pub debuggable: bool,
    /// The `extractNativeLibs` attribute; true when absent.
    pub extract_native_libs: bool,
    /// Every attribute by local name.
    pub attributes: BTreeMap<String, String>,
    /// The `<meta-data>` children.
    pub meta_data: Vec<MetaData>,
}

/// The manifest of an APK.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Manifest {
    /// The package name.
    pub package: String,
    /// The `versionCode`.
    pub version_code: Option<u32>,
    /// The `versionName`.
    pub version_name: Option<String>,
    /// The `minSdkVersion`, when it is a number.
    pub min_sdk: Option<u32>,
    /// The `targetSdkVersion`, when it is a number.
    pub target_sdk: Option<u32>,
    /// The `<uses-feature>` elements, in order.
    pub features: Vec<Feature>,
    /// The `<uses-permission>` names, in order.
    pub permissions: Vec<String>,
    /// The application element.
    pub application: Application,
    /// The activities and aliases, in order.
    pub activities: Vec<Activity>,
}

fn flag(element: &Element, name: &str) -> Option<bool> {
    match element.attr(name)? {
        "true" => Some(true),
        "false" => Some(false),
        _ => None,
    }
}

fn number(element: &Element, name: &str) -> Option<u32> {
    let text = element.attr(name)?;
    match text.strip_prefix("0x") {
        Some(hex) => u32::from_str_radix(hex, 16).ok(),
        None => text.parse().ok(),
    }
}

fn attributes(element: &Element) -> BTreeMap<String, String> {
    element
        .attributes()
        .map(|a| (a.name().to_owned(), a.value().to_owned()))
        .collect()
}

fn class_name(package: &str, name: &str) -> String {
    if name.starts_with('.') {
        format!("{package}{name}")
    } else if name.contains('.') {
        name.to_owned()
    } else {
        format!("{package}.{name}")
    }
}

fn meta_data(element: &Element) -> Vec<MetaData> {
    element
        .childrens()
        .filter(|c| c.name() == "meta-data")
        .filter_map(|m| {
            Some(MetaData {
                name: m.attr("name")?.to_owned(),
                value: m.attr("value").map(str::to_owned),
                resource: m.attr("resource").map(str::to_owned),
            })
        })
        .collect()
}

fn activity(package: &str, element: &Element) -> Option<Activity> {
    let name = class_name(package, element.attr("name")?);
    let alias_of = element
        .attr("targetActivity")
        .map(|t| class_name(package, t));
    let launcher = element
        .childrens()
        .filter(|f| f.name() == "intent-filter")
        .any(|f| {
            let has = |tag: &str, value: &str| {
                f.childrens()
                    .any(|c| c.name() == tag && c.attr("name") == Some(value))
            };
            has("action", ACTION_MAIN) && has("category", CATEGORY_LAUNCHER)
        });
    let mut config_changes: Vec<String> = element
        .attr("configChanges")
        .map(|c| c.split('|').map(str::to_owned).collect())
        .unwrap_or_default();
    config_changes.sort();
    Some(Activity {
        name,
        alias_of,
        exported: flag(element, "exported"),
        screen_orientation: element.attr("screenOrientation").map(str::to_owned),
        config_changes,
        label: element.attr("label").map(str::to_owned),
        launcher,
        meta_data: meta_data(element),
        attributes: attributes(element),
    })
}

impl Manifest {
    /// Parses the bytes of a binary `AndroidManifest.xml`.
    ///
    /// # Errors
    ///
    /// The bytes are not binary XML, the root is not `<manifest>`, or the
    /// package name is missing.
    pub fn parse(bytes: &[u8]) -> Result<Self, ManifestError> {
        let size = bytes
            .get(4..8)
            .map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
        if size as usize > bytes.len() {
            return Err(ManifestError::Axml(format!(
                "the header says {size} bytes, the data has {}",
                bytes.len()
            )));
        }
        let mut input = bytes;
        let axml = AXML::new(&mut input, None).map_err(|e| ManifestError::Axml(e.to_string()))?;
        if !axml.anomalies().is_empty() {
            return Err(ManifestError::Anomalies(
                axml.anomalies()
                    .iter()
                    .map(apk_info_axml::ResAnomaly::code)
                    .collect(),
            ));
        }
        let root = &axml.root;
        if root.name() != "manifest" {
            return Err(ManifestError::NotManifest(root.name().to_owned()));
        }
        let package = root
            .attr("package")
            .ok_or(ManifestError::MissingPackage)?
            .to_owned();
        let sdk = root.childrens().find(|c| c.name() == "uses-sdk");
        let features = root
            .childrens()
            .filter(|c| c.name() == "uses-feature")
            .map(|f| Feature {
                name: f.attr("name").map(str::to_owned),
                gl_es_version: number(f, "glEsVersion"),
                required: flag(f, "required").unwrap_or(true),
            })
            .collect();
        let permissions = root
            .childrens()
            .filter(|c| matches!(c.name(), "uses-permission" | "uses-permission-sdk-23"))
            .filter_map(|p| p.attr("name").map(str::to_owned))
            .collect();
        let app = root.childrens().find(|c| c.name() == "application");
        let application = app.map(|a| Application {
            name: a.attr("name").map(|n| class_name(&package, n)),
            label: a.attr("label").map(str::to_owned),
            icon: a.attr("icon").map(str::to_owned),
            has_code: flag(a, "hasCode").unwrap_or(true),
            debuggable: flag(a, "debuggable").unwrap_or(false),
            extract_native_libs: flag(a, "extractNativeLibs").unwrap_or(true),
            attributes: attributes(a),
            meta_data: meta_data(a),
        });
        let activities = app
            .map(|a| {
                a.childrens()
                    .filter(|c| matches!(c.name(), "activity" | "activity-alias"))
                    .filter_map(|c| activity(&package, c))
                    .collect()
            })
            .unwrap_or_default();
        Ok(Self {
            version_code: number(root, "versionCode"),
            version_name: root.attr("versionName").map(str::to_owned),
            min_sdk: sdk.and_then(|s| number(s, "minSdkVersion")),
            target_sdk: sdk.and_then(|s| number(s, "targetSdkVersion")),
            features,
            permissions,
            application: application.unwrap_or_default(),
            activities,
            package,
        })
    }

    /// The first activity with `MAIN` and `LAUNCHER`. For an alias this is
    /// the class it points at when that class is declared.
    #[must_use]
    pub fn launcher_activity(&self) -> Option<&Activity> {
        let launcher = self.activities.iter().find(|a| a.launcher)?;
        match &launcher.alias_of {
            Some(target) => self
                .activities
                .iter()
                .find(|a| &a.name == target && a.alias_of.is_none())
                .or(Some(launcher)),
            None => Some(launcher),
        }
    }

    /// The `android.app.lib_name` of the launcher activity, else of any
    /// activity: the library `NativeActivity` loads.
    #[must_use]
    pub fn native_activity_lib(&self) -> Option<&str> {
        self.launcher_activity()
            .and_then(|a| a.meta(NATIVE_ACTIVITY_LIB))
            .or_else(|| {
                self.activities
                    .iter()
                    .find_map(|a| a.meta(NATIVE_ACTIVITY_LIB))
            })
    }

    /// The required OpenGL ES version, the highest one asked for.
    #[must_use]
    pub fn gl_es_version(&self) -> Option<u32> {
        self.features.iter().filter_map(|f| f.gl_es_version).max()
    }
}
