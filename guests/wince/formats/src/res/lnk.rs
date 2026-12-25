//! The CE shortcut text form: `<length>#<target> [arguments]`, where the
//! length counts the characters after the `#`. The target may be quoted, and
//! may end in an icon suffix `?<index>` or `?<path>,<index>`.

use super::Error;

/// The icon a shortcut asks for.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Icon {
    pub path: Option<String>,
    pub index: i32,
}

/// A decoded shortcut.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Shortcut {
    pub target: String,
    pub args: String,
    pub icon: Option<Icon>,
}

fn bad(why: &'static str) -> Error {
    Error::Malformed {
        what: "shortcut",
        why,
    }
}

/// Decodes the text of a `.lnk` file.
///
/// coverage: wince/resources lnk.text
///
/// # Errors
/// [`Error::Malformed`] when the length prefix, the `#` or the target is
/// missing, or the text is shorter than its length.
pub fn parse(text: &str) -> Result<Shortcut, Error> {
    let text = text.trim_start_matches('\u{feff}');
    let (len, rest) = text
        .split_once('#')
        .ok_or_else(|| bad("the # is missing"))?;
    let len: usize = len
        .trim()
        .parse()
        .map_err(|_| bad("the length is not a number"))?;
    let body: String = rest.chars().take(len).collect();
    if body.chars().count() < len {
        return Err(bad("the text is shorter than its length"));
    }
    let body = body.trim();
    let (mut target, args) = if let Some(quoted) = body.strip_prefix('"') {
        let (t, a) = quoted
            .split_once('"')
            .ok_or_else(|| bad("the quote is not closed"))?;
        (t.to_string(), a.trim().to_string())
    } else {
        match body.split_once(char::is_whitespace) {
            Some((t, a)) => (t.to_string(), a.trim().to_string()),
            None => (body.to_string(), String::new()),
        }
    };
    let mut args = args;
    let mut icon = None;
    let spec = match target.rfind('?') {
        Some(at) => {
            let s = target[at + 1..].to_string();
            target.truncate(at);
            Some(s)
        }
        None => match args.rfind('?') {
            Some(at) => {
                let s = args[at + 1..].to_string();
                args.truncate(at);
                args = args.trim_end().to_string();
                Some(s)
            }
            None => None,
        },
    };
    if let Some(s) = spec {
        icon = Some(match s.rsplit_once(',') {
            Some((p, i)) => Icon {
                path: Some(p.to_string()),
                index: i
                    .trim()
                    .parse()
                    .map_err(|_| bad("the icon index is not a number"))?,
            },
            None => Icon {
                path: None,
                index: s
                    .trim()
                    .parse()
                    .map_err(|_| bad("the icon index is not a number"))?,
            },
        });
    }
    if target.is_empty() {
        return Err(bad("the target is empty"));
    }
    Ok(Shortcut { target, args, icon })
}
