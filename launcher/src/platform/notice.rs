use crate::{manager::Manager, notices::File};
pub(crate) type Read = Result<(Vec<File>, bool), ()>;

#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn installed(
    key: &str,
    manager: &Manager,
    _: Option<&str>,
    done: impl FnOnce(Read) + 'static,
) {
    let report = crate::notices::installed_report(key, manager);
    done(if report.rejected_pack && report.notices.is_empty() {
        Err(())
    } else {
        Ok((report.notices, report.omitted_by_limit))
    });
}

#[cfg(target_arch = "wasm32")]
pub(crate) fn installed(
    key: &str,
    _: &Manager,
    guest: Option<&str>,
    done: impl FnOnce(Read) + 'static,
) {
    super::component_notices(key, guest, move |reply| {
        done(
            reply
                .and_then(|text| serde_json::from_str(&text).ok())
                .map(|files| (files, false))
                .ok_or(()),
        );
    });
}
