pub(super) const NEAR_TEXT_BUDGET: u64 = 3 << 29;

pub(super) fn estimate(source_bytes: u64) -> u64 {
    source_bytes.div_ceil(2)
}

pub(super) fn choose(
    source_bytes: u64,
    arch: &str,
    os: &str,
    native: bool,
) -> Result<Option<u64>, String> {
    let estimated = estimate(source_bytes);
    if arch != "x86_64" || estimated < NEAR_TEXT_BUDGET {
        return Ok(None);
    }
    if os == "linux" && native {
        return Ok(Some(estimated));
    }
    Err(format!(
        "estimated lifted text and read-only data: {estimated} bytes from {source_bytes} bytes of C; this x86-64 {os} target does not support Relift's large code layout"
    ))
}

pub(super) fn flags(existing: &[String], far: &str) -> Vec<String> {
    existing
        .iter()
        .cloned()
        .chain(far.split_ascii_whitespace().map(str::to_owned))
        .chain(
            (!existing.iter().any(|f| f == "-fno-omit-frame-pointer"))
                .then(|| "-fno-omit-frame-pointer".to_owned()),
        )
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn large_lift_uses_far_code_only_on_supported_hosts() {
        let large = NEAR_TEXT_BUDGET * 2;
        assert_eq!(choose(1 << 30, "x86_64", "linux", true), Ok(None));
        assert_eq!(choose(large, "aarch64", "linux", true), Ok(None));
        assert_eq!(
            choose(large, "x86_64", "linux", true),
            Ok(Some(estimate(large)))
        );
        for (os, native) in [("windows", true), ("macos", true), ("linux", false)] {
            let error = choose(large, "x86_64", os, native).unwrap_err();
            assert!(error.contains(&estimate(large).to_string()));
        }
    }

    #[test]
    fn large_flags_keep_pic_and_frame_pointers() {
        let near = ["-O1".to_owned(), "-fPIC".to_owned()];
        let required = ["-O1", "-fPIC", "-mcmodel=large", "-fno-omit-frame-pointer"];
        assert_eq!(flags(&near, "-mcmodel=large"), required);
        assert_eq!(
            flags(&["-fno-omit-frame-pointer".into()], "-mcmodel=large"),
            ["-fno-omit-frame-pointer", "-mcmodel=large"]
        );
    }
}
