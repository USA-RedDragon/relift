//! The inventory of a MIDlet suite: its merged attributes, every class file
//! in the JAR (found by magic, see [`crate::jar::Jar::class_entries`]), the
//! resources, the classes it references that it does not define (the
//! platform surface the runtime must provide) and the screen size the
//! attributes ask for.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt;

use crate::class::{ClassError, ClassFile, Constant};
use crate::jar::{Jar, JarError};
use crate::manifest::{AttrError, parse_jad};
use crate::midlet::{Suite, SuiteError};

/// Why an application could not be read.
#[derive(Debug)]
pub enum AppError {
    /// The JAR was refused.
    Jar(JarError),
    /// The JAD does not parse.
    Jad(AttrError),
    /// A class file was refused.
    Class {
        /// The entry's name.
        entry: String,
        /// Why.
        error: ClassError,
    },
    /// Two entries define the same class.
    DuplicateClass {
        /// The class's binary name.
        name: String,
        /// The first entry.
        first: String,
        /// The second entry.
        second: String,
    },
    /// The MIDlet suite's attributes were refused.
    Suite(SuiteError),
    /// Neither the manifest nor the JAD names a MIDlet (`MIDlet-1`).
    NotMidletSuite,
}

impl fmt::Display for AppError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Jar(e) => e.fmt(f),
            Self::Jad(e) => write!(f, "JAD: {e}"),
            Self::Class { entry, error } => write!(f, "{entry}: {error}"),
            Self::DuplicateClass {
                name,
                first,
                second,
            } => write!(f, "class {name} is defined by both {first} and {second}"),
            Self::Suite(e) => write!(f, "MIDlet suite: {e}"),
            Self::NotMidletSuite => write!(f, "not a MIDlet suite: no MIDlet-1 attribute"),
        }
    }
}

impl std::error::Error for AppError {}

/// A screen size, in pixels.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Screen {
    /// Width.
    pub width: u32,
    /// Height.
    pub height: u32,
}

/// The inventory of one MIDlet suite.
#[derive(Debug)]
pub struct App {
    /// The suite's merged attributes.
    pub suite: Suite,
    /// Every class, by binary name, with the entry that holds it.
    pub classes: BTreeMap<String, (String, ClassFile)>,
    /// Every non-class, non-directory entry outside `META-INF/`.
    pub resources: Vec<String>,
    /// Every class referenced from a constant pool and not defined in the
    /// JAR: the platform classes the runtime must provide.
    pub platform_classes: BTreeSet<String>,
    /// The screen size the attributes ask for, if any.
    pub screen: Option<Screen>,
}

/// The attribute that names the screen size a suite was written for, as
/// `width,height`.
///
/// coverage: java/jad Nokia-MIDlet-Original-Display-Size
pub const SCREEN_ATTRIBUTE: &str = "Nokia-MIDlet-Original-Display-Size";

fn parse_size(value: &str) -> Option<Screen> {
    let (w, h) = value.split_once(',')?;
    let width = w.trim().parse().ok()?;
    let height = h.trim().parse().ok()?;
    (width > 0 && height > 0).then_some(Screen { width, height })
}

fn screen_of(attrs: &crate::manifest::Section) -> Option<Screen> {
    attrs.get(SCREEN_ATTRIBUTE).and_then(parse_size)
}

fn element_class(descriptor: &str) -> Option<&str> {
    let d = descriptor.trim_start_matches('[');
    d.strip_prefix('L')?.strip_suffix(';')
}

impl App {
    /// Reads a MIDlet suite's JAR and, if there is one, its JAD.
    ///
    /// # Errors
    ///
    /// The JAR, the JAD, a class file or the suite's attributes are
    /// refused, two entries define one class, or nothing names a MIDlet.
    pub fn read(mut jar: Jar, jad: Option<&[u8]>) -> Result<Self, AppError> {
        let manifest = jar.manifest().map_err(AppError::Jar)?;
        let jad = jad.map(parse_jad).transpose().map_err(AppError::Jad)?;
        let empty = crate::manifest::Section::default();
        let main = manifest.as_ref().map_or(&empty, |m| &m.main);
        if main.get("MIDlet-1").is_none()
            && jad.as_ref().is_none_or(|j| j.get("MIDlet-1").is_none())
        {
            return Err(AppError::NotMidletSuite);
        }
        let suite = Suite::merge(main, jad.as_ref(), Some(jar.len())).map_err(AppError::Suite)?;
        let screen = screen_of(&suite.attrs);
        let class_entries = jar.class_entries().map_err(AppError::Jar)?;
        let mut classes: BTreeMap<String, (String, ClassFile)> = BTreeMap::new();
        for entry in &class_entries {
            let bytes = jar.read(entry).map_err(AppError::Jar)?;
            let class = ClassFile::parse(&bytes).map_err(|error| AppError::Class {
                entry: entry.clone(),
                error,
            })?;
            if let Some((first, _)) = classes.get(&class.name) {
                return Err(AppError::DuplicateClass {
                    name: class.name.clone(),
                    first: first.clone(),
                    second: entry.clone(),
                });
            }
            classes.insert(class.name.clone(), (entry.clone(), class));
        }
        let class_set: BTreeSet<&str> = class_entries.iter().map(String::as_str).collect();
        let resources = jar
            .entries()
            .iter()
            .filter(|e| !e.is_dir && !e.name.starts_with("META-INF/"))
            .filter(|e| !class_set.contains(e.name.as_str()))
            .map(|e| e.name.clone())
            .collect();
        let mut platform_classes = BTreeSet::new();
        for (_, class) in classes.values() {
            for c in &class.pool {
                if let Constant::Class(n) = *c
                    && let Ok(name) = class.utf8(n)
                {
                    let name = if name.starts_with('[') {
                        match element_class(name) {
                            Some(e) => e,
                            None => continue,
                        }
                    } else {
                        name
                    };
                    if !classes.contains_key(name) {
                        platform_classes.insert(name.to_owned());
                    }
                }
            }
        }
        Ok(Self {
            suite,
            classes,
            resources,
            platform_classes,
            screen,
        })
    }
}
