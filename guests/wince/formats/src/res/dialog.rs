//! Dialog templates: `DLGTEMPLATE` and `DLGTEMPLATEEX`.

use super::reader::Reader;
use super::{Error, Ref};

pub const DS_SETFONT: u32 = 0x40;
pub const DS_SHELLFONT: u32 = 0x48;
const MAX_ITEMS: usize = 1 << 12;

/// The predefined window classes an item names by ordinal 0x80 to 0x85.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StdClass {
    Button,
    Edit,
    Static,
    ListBox,
    ScrollBar,
    ComboBox,
}

impl StdClass {
    /// Maps a class ordinal.
    #[must_use]
    pub fn from_ordinal(ordinal: u16) -> Option<Self> {
        match ordinal {
            0x80 => Some(Self::Button),
            0x81 => Some(Self::Edit),
            0x82 => Some(Self::Static),
            0x83 => Some(Self::ListBox),
            0x84 => Some(Self::ScrollBar),
            0x85 => Some(Self::ComboBox),
            _ => None,
        }
    }
}

/// The font of a dialog that sets one.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Font {
    pub point_size: u16,
    pub weight: u16,
    pub italic: bool,
    pub charset: u8,
    pub face: String,
}

/// One control of a dialog.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Item {
    pub help_id: u32,
    pub style: u32,
    pub ex_style: u32,
    pub x: i16,
    pub y: i16,
    pub cx: i16,
    pub cy: i16,
    pub id: u32,
    pub class: Ref,
    pub title: Ref,
    pub data: Vec<u8>,
}

impl Item {
    /// The predefined class of the item, if it names one by ordinal.
    #[must_use]
    pub fn std_class(&self) -> Option<StdClass> {
        match self.class {
            Ref::Id(o) => StdClass::from_ordinal(o),
            _ => None,
        }
    }
}

/// A decoded dialog template.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Dialog {
    pub extended: bool,
    pub help_id: u32,
    pub style: u32,
    pub ex_style: u32,
    pub x: i16,
    pub y: i16,
    pub cx: i16,
    pub cy: i16,
    pub menu: Ref,
    pub class: Ref,
    pub title: String,
    pub font: Option<Font>,
    pub items: Vec<Item>,
}

fn title_ref(r: &mut Reader<'_>) -> Result<Ref, Error> {
    r.name_or_ordinal()
}

fn text_of(r: Ref) -> String {
    match r {
        Ref::Name(s) => s,
        Ref::None | Ref::Id(_) => String::new(),
    }
}

/// Decodes a template, standard or extended.
///
/// coverage: wince/resources dialog.std dialog.ex dialog.font dialog.item.std dialog.item.ex
///
/// # Errors
/// [`Error::Truncated`] when a field runs past the data, [`Error::Limit`] for
/// more than 4096 items, [`Error::Malformed`] for bad text.
pub fn parse(data: &[u8]) -> Result<Dialog, Error> {
    let mut r = Reader::new(data, "dialog template");
    let extended = r.peek_u16() == Some(1) && data.get(2..4) == Some(&[0xFF, 0xFF]);
    let (help_id, style, ex_style, count);
    if extended {
        r.skip(4)?;
        help_id = r.u32()?;
        ex_style = r.u32()?;
        style = r.u32()?;
        count = usize::from(r.u16()?);
    } else {
        help_id = 0;
        style = r.u32()?;
        ex_style = r.u32()?;
        count = usize::from(r.u16()?);
    }
    if count > MAX_ITEMS {
        return Err(Error::Limit {
            what: "dialog items",
        });
    }
    let (x, y, cx, cy) = (r.i16()?, r.i16()?, r.i16()?, r.i16()?);
    let menu = r.name_or_ordinal()?;
    let class = r.name_or_ordinal()?;
    let title = text_of(title_ref(&mut r)?);
    let font = if style & if extended { DS_SHELLFONT } else { DS_SETFONT } != 0 {
        let point_size = r.u16()?;
        let (weight, italic, charset) = if extended {
            (r.u16()?, r.u8()? != 0, r.u8()?)
        } else {
            (0, false, 1)
        };
        Some(Font {
            point_size,
            weight,
            italic,
            charset,
            face: r.wstr()?,
        })
    } else {
        None
    };
    let mut items = Vec::new();
    for _ in 0..count {
        r.align(4)?;
        items.push(parse_item(&mut r, extended)?);
    }
    Ok(Dialog {
        extended,
        help_id,
        style,
        ex_style,
        x,
        y,
        cx,
        cy,
        menu,
        class,
        title,
        font,
        items,
    })
}

fn parse_item(r: &mut Reader<'_>, extended: bool) -> Result<Item, Error> {
    let (help_id, style, ex_style);
    if extended {
        help_id = r.u32()?;
        ex_style = r.u32()?;
        style = r.u32()?;
    } else {
        help_id = 0;
        style = r.u32()?;
        ex_style = r.u32()?;
    }
    let (x, y, cx, cy) = (r.i16()?, r.i16()?, r.i16()?, r.i16()?);
    let id = if extended {
        r.u32()?
    } else {
        u32::from(r.u16()?)
    };
    let class = r.name_or_ordinal()?;
    let title = r.name_or_ordinal()?;
    let extra = usize::from(r.u16()?);
    let data = r.take(extra)?.to_vec();
    Ok(Item {
        help_id,
        style,
        ex_style,
        x,
        y,
        cx,
        cy,
        id,
        class,
        title,
        data,
    })
}
