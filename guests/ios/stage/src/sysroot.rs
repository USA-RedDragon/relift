use relift_objfile::macho;

pub(crate) const PROGRAM_FILE: &str = "program";
pub(crate) const DYLD_FILE: &str = "dyld";
pub(crate) const FEATURE_FLAGS_FILE: &str = "featureflags.shm";

/// `s` as a TOML string.
pub(crate) fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `b` as lowercase hex.
pub(crate) fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// The `relift.toml` import writes: the slice it chose is recorded, so the
/// build lifts that slice.
pub(crate) fn project_stub(
    guest: &str,
    slice: &str,
    title: &str,
    out: &str,
    exec: &str,
    sha: &str,
) -> String {
    format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"{guest}\"\nslice = {}\ntitle = {}\nimport_dir = {}\nprogram = {}\nprogram_sha256 = \"{sha}\"\n",
        quote(slice),
        quote(title),
        quote(out),
        quote(exec),
    )
}

/// The end of the highest segment of `m`.
pub(crate) fn high_end(m: &macho::MachO) -> Result<u64, String> {
    m.segment_commands.iter().try_fold(0, |high, s| {
        s.vmaddr
            .checked_add(s.vmsize)
            .map(|end| high.max(end))
            .ok_or_else(|| format!("Mach-O segment {} address range overflows", s.name))
    })
}

/// The bias that places `m` at the first megabyte boundary at or above
/// `high`.
pub(crate) fn place_above(high: u64, m: &macho::MachO) -> Result<(u64, u64), String> {
    let base = high
        .div_ceil(0x10_0000)
        .checked_mul(0x10_0000)
        .ok_or("Mach-O load address alignment overflows")?;
    let bias = base
        .checked_sub(m.header_address())
        .ok_or("Mach-O preferred base exceeds the planned load address")?;
    let end = high_end(m)?
        .checked_add(bias)
        .ok_or("Mach-O relocated address range overflows")?;
    Ok((bias, end))
}
