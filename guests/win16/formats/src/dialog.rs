//! `RT_DIALOG`: the Windows 3.x dialog box template.

use crate::error::Result;
use crate::reader::Reader;

/// `DS_SETFONT`: the template carries a font.
pub const DS_SETFONT: u32 = 0x40;

/// A name that is absent, a number or a string.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ResName {
    /// No name (a zero byte).
    None,
    /// An ordinal (`0xFF` then a word).
    Ordinal(u16),
    /// A string.
    Text(Vec<u8>),
}

/// The class of a control.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ItemClass {
    /// A predefined class: 0x80 button, 0x81 edit, 0x82 static, 0x83 list
    /// box, 0x84 scroll bar, 0x85 combo box.
    Predefined(u8),
    /// A registered class name.
    Name(Vec<u8>),
}

impl ItemClass {
    /// The name of a predefined class code.
    #[must_use]
    pub fn predefined_name(code: u8) -> Option<&'static str> {
        Some(match code {
            0x80 => "BUTTON",
            0x81 => "EDIT",
            0x82 => "STATIC",
            0x83 => "LISTBOX",
            0x84 => "SCROLLBAR",
            0x85 => "COMBOBOX",
            _ => return None,
        })
    }
}

/// One control.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DialogItem {
    /// Left, in dialog units.
    pub x: u16,
    /// Top.
    pub y: u16,
    /// Width.
    pub cx: u16,
    /// Height.
    pub cy: u16,
    /// The control id.
    pub id: u16,
    /// Window style.
    pub style: u32,
    /// Class.
    pub class: ItemClass,
    /// Text: a string, or an ordinal (a bitmap or icon id).
    pub text: ResName,
    /// Creation data.
    pub extra: Vec<u8>,
}

/// A dialog template.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dialog {
    /// Window style.
    pub style: u32,
    /// Left.
    pub x: u16,
    /// Top.
    pub y: u16,
    /// Width.
    pub cx: u16,
    /// Height.
    pub cy: u16,
    /// Menu.
    pub menu: ResName,
    /// Window class.
    pub class: ResName,
    /// Caption (ANSI).
    pub caption: Vec<u8>,
    /// Point size and face, when `DS_SETFONT` is set.
    pub font: Option<(u16, Vec<u8>)>,
    /// Controls.
    pub items: Vec<DialogItem>,
}

fn res_name(r: &mut Reader<'_>) -> Result<ResName> {
    match r.u8()? {
        0 => Ok(ResName::None),
        0xff => Ok(ResName::Ordinal(r.u16()?)),
        _ => {
            r.at -= 1;
            Ok(ResName::Text(r.sz()?))
        }
    }
}

fn item_text(r: &mut Reader<'_>) -> Result<ResName> {
    if r.b.get(r.at) == Some(&0xff) {
        r.at += 1;
        Ok(ResName::Ordinal(r.u16()?))
    } else {
        Ok(ResName::Text(r.sz()?))
    }
}

fn item(r: &mut Reader<'_>) -> Result<DialogItem> {
    let x = r.u16()?;
    let y = r.u16()?;
    let cx = r.u16()?;
    let cy = r.u16()?;
    let id = r.u16()?;
    let style = r.u32()?;
    let class = match r.b.get(r.at) {
        Some(&c) if c >= 0x80 => {
            r.at += 1;
            ItemClass::Predefined(c)
        }
        _ => ItemClass::Name(r.sz()?),
    };
    let text = item_text(r)?;
    let n = usize::from(r.u8()?);
    let extra = r.bytes(n)?.to_vec();
    Ok(DialogItem {
        x,
        y,
        cx,
        cy,
        id,
        style,
        class,
        text,
        extra,
    })
}

/// Read a dialog template.
///
/// coverage: win16/resources 5
pub fn parse(data: &[u8]) -> Result<Dialog> {
    let mut r = Reader::new(data, "dialog");
    let style = r.u32()?;
    let count = r.u8()?;
    let x = r.u16()?;
    let y = r.u16()?;
    let cx = r.u16()?;
    let cy = r.u16()?;
    let menu = res_name(&mut r)?;
    let class = res_name(&mut r)?;
    let caption = r.sz()?;
    let font = if style & DS_SETFONT != 0 {
        let points = r.u16()?;
        Some((points, r.sz()?))
    } else {
        None
    };
    let mut items = Vec::new();
    for _ in 0..count {
        items.push(item(&mut r)?);
    }
    Ok(Dialog {
        style,
        x,
        y,
        cx,
        cy,
        menu,
        class,
        caption,
        font,
        items,
    })
}
