use std::borrow::Cow;
use std::fs::{read_link, symlink_metadata};
use std::os::unix::fs::MetadataExt;
use std::path::Path;

pub(crate) fn resolve_system_alias(path: &Path) -> Cow<'_, Path> {
    for (alias, absolute, relative) in [
        ("/var", "/private/var", "private/var"),
        ("/tmp", "/private/tmp", "private/tmp"),
    ] {
        if let Ok(rest) = path.strip_prefix(alias) {
            if symlink_metadata(alias).is_ok_and(|meta| meta.is_symlink() && meta.uid() == 0)
                && read_link(alias).is_ok_and(|target| {
                    target.as_os_str() == absolute || target.as_os_str() == relative
                })
            {
                return Cow::Owned(Path::new(absolute).join(rest));
            }
            break;
        }
    }
    Cow::Borrowed(path)
}
