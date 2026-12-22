//! Validate the draft before starting a platform request.
pub(crate) fn url(draft: &str) -> Option<&str> {
    let url = draft.trim();
    let rest = url.strip_prefix("https://").or_else(|| {
        url.strip_prefix("http://")
            .filter(|s| s.starts_with("localhost:") || s.starts_with("127.0.0.1:"))
    })?;
    let (host, path) = rest.split_once('/')?;
    (!host.is_empty()
        && !host.contains('%')
        && !path.trim_matches('/').is_empty()
        && !url.contains(['@', '?', '#', '\\'])
        && !url.chars().any(|c| c.is_whitespace() || c.is_control()))
    .then_some(url)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_anonymous_repository_urls_can_be_submitted() {
        for bad in [
            "",
            "file:///dir",
            "https:///a",
            "https://host/",
            "https://me@host/repo",
            "https://host/a b",
            "https://host/repo?token=x",
            "https://host/#fragment",
            "http://host/repo",
        ] {
            assert_eq!(url(bad), None, "{bad}");
        }
        for good in [
            "https://example.org/project.git",
            "http://127.0.0.1:1234/test",
            "http://localhost:9876/repo",
        ] {
            assert_eq!(url(&format!(" {good} ")), Some(good));
        }
    }
}
