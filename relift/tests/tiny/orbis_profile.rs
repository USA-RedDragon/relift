pub fn native_profile_refusal(out: &std::process::Output) -> Option<String> {
    if out.status.code() != Some(70) {
        return None;
    }
    let log = String::from_utf8_lossy(&out.stderr);
    let log_reason = log
        .lines()
        .find_map(|line| refusal_summary(line.strip_prefix("[relift error stop] ")?));
    log_reason
        .or_else(|| {
            let mut lines = log.lines();
            lines.find(|line| line.starts_with("relift stop report "))?;
            let kind = lines.next()?.strip_prefix("kind: ")?;
            let summary = lines.next()?.strip_prefix("summary: ")?;
            refusal_parts(kind, summary)
        })
        .map(str::to_owned)
}

fn refusal_summary(stop: &str) -> Option<&str> {
    let (kind, summary) = stop.split_once(": ")?;
    let summary = summary.split_once("; ").map_or(summary, |(why, _)| why);
    refusal_parts(kind, summary)
}

fn refusal_parts<'a>(kind: &str, summary: &'a str) -> Option<&'a str> {
    match kind {
        "native-x64-feature"
            if summary
                .strip_prefix("missing ")
                .is_some_and(|s| !s.is_empty()) =>
        {
            Some(summary)
        }
        "native-x64-profile"
            if matches!(
                summary.strip_prefix("Zen 2 mismatch: "),
                Some("RCP" | "RSQRT" | "RCP/RSQRT")
            ) =>
        {
            Some(summary)
        }
        _ => None,
    }
}
