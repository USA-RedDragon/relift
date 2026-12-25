use swf::avm2::read::Reader;
use swf::avm2::types::{AbcFile, MethodBody};
use swf::{SwfStr, Tag, decompress_swf, parse_swf};

use crate::error::ReadError;

/// One parsed ABC file (one `DoABC` tag).
#[derive(Clone, Debug, PartialEq)]
pub struct Module {
    name: String,
    abc: AbcFile,
}

impl Module {
    /// Parses a bare ABC file.
    pub fn read(bytes: &[u8]) -> Result<Module, ReadError> {
        let abc = Reader::new(bytes).read().map_err(ReadError::Abc)?;
        Ok(Module {
            name: String::new(),
            abc,
        })
    }

    /// Parses every `DoABC` and `DoABC2` tag of a SWF file, in tag order.
    pub fn from_swf(bytes: &[u8]) -> Result<Vec<Module>, ReadError> {
        let buf = decompress_swf(bytes).map_err(|e| ReadError::Swf(e.to_string()))?;
        let swf = parse_swf(&buf).map_err(|e| ReadError::Swf(e.to_string()))?;
        let encoding = SwfStr::encoding_for_version(buf.header.version());
        let mut modules = Vec::new();
        for tag in &swf.tags {
            let (name, data) = match tag {
                Tag::DoAbc(data) => (String::new(), *data),
                Tag::DoAbc2(abc) => (abc.name.to_string_lossy(encoding), abc.data),
                _ => continue,
            };
            let mut module = Module::read(data)?;
            module.name = name;
            modules.push(module);
        }
        Ok(modules)
    }

    /// Wraps an already parsed ABC file.
    pub fn from_abc(abc: AbcFile) -> Module {
        Module {
            name: String::new(),
            abc,
        }
    }

    /// The `DoABC2` tag's name, empty for a bare ABC file or a `DoABC` tag.
    pub fn name(&self) -> &str {
        &self.name
    }

    /// The parsed file.
    pub fn abc(&self) -> &AbcFile {
        &self.abc
    }

    /// Every method body, indexed by body index.
    pub fn bodies(&self) -> &[MethodBody] {
        &self.abc.method_bodies
    }
}
