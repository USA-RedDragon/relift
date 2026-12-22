use std::{fs, io, path::Path};

pub fn copy_fixture(source: impl AsRef<Path>, dest: impl AsRef<Path>) -> io::Result<()> {
    let source = fs::File::open(source)?;
    let metadata = source.metadata()?;
    if !metadata.is_file() {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    let dest = dest.as_ref();
    let mut writer = relift_cache::StreamWriter::new(dest)?;
    relift_cache::copy_stream(source, &mut writer)?;
    writer.finish()?;
    fs::set_permissions(dest, metadata.permissions())
}
