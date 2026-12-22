#[cfg(any(target_os = "android", test))]
#[derive(PartialEq, Eq)]
struct AccessCredentials {
    uid: [u32; 4],
    gid: [u32; 4],
    groups: Vec<u32>,
    permitted: u64,
    effective: u64,
}

#[cfg(any(target_os = "android", test))]
impl AccessCredentials {
    fn parse(status: &str) -> Option<Self> {
        fn ids(text: &str) -> impl Iterator<Item = Option<u32>> + '_ {
            text.split_ascii_whitespace().map(|id| {
                if !id.bytes().all(|b| b.is_ascii_digit()) {
                    return None;
                }
                id.parse::<u32>().ok().filter(|&id| id != u32::MAX)
            })
        }
        fn four_ids(text: &str) -> Option<[u32; 4]> {
            let mut ids = ids(text);
            let values = [ids.next()??, ids.next()??, ids.next()??, ids.next()??];
            ids.next().is_none().then_some(values)
        }
        fn capabilities(text: &str) -> Option<u64> {
            let text = text.trim_ascii();
            if text.len() != 16 || !text.bytes().all(|b| b.is_ascii_hexdigit()) {
                return None;
            }
            u64::from_str_radix(text, 16).ok()
        }

        let (mut uid, mut gid, mut groups, mut permitted, mut effective) =
            (None, None, None, None, None);
        for line in status.lines() {
            let Some((field, value)) = line.split_once(':') else {
                continue;
            };
            match field {
                "Uid" if uid.is_none() => uid = Some(four_ids(value)?),
                "Gid" if gid.is_none() => gid = Some(four_ids(value)?),
                "Groups" if groups.is_none() => groups = Some(ids(value).collect::<Option<_>>()?),
                "CapPrm" if permitted.is_none() => permitted = Some(capabilities(value)?),
                "CapEff" if effective.is_none() => effective = Some(capabilities(value)?),
                "Uid" | "Gid" | "Groups" | "CapPrm" | "CapEff" => return None,
                _ => {}
            }
        }
        let (permitted, effective) = (permitted?, effective?);
        if effective & !permitted != 0 {
            return None;
        }
        Some(Self {
            uid: uid?,
            gid: gid?,
            groups: groups?,
            permitted,
            effective,
        })
    }

    fn equivalent(&self) -> bool {
        let [uid, euid, _, fsuid] = self.uid;
        let [gid, egid, _, fsgid] = self.gid;
        uid == euid
            && uid == fsuid
            && gid == egid
            && gid == fsgid
            && self.effective == if uid == 0 { self.permitted } else { 0 }
    }
}

#[cfg(any(target_os = "android", test))]
fn with_legacy_access<T>(
    mut credentials: impl FnMut() -> Option<AccessCredentials>,
    check: impl FnOnce() -> T,
) -> Option<T> {
    let before = credentials()?;
    if !before.equivalent() {
        return None;
    }
    let result = check();
    (before == credentials()?).then_some(result)
}

pub(crate) fn executable(path: &std::path::Path) -> bool {
    #[cfg(unix)]
    if path.parent().is_some_and(|p| p.as_os_str().is_empty()) {
        return std::env::var_os("PATH").is_some_and(|dirs| {
            std::env::split_paths(&dirs).any(|dir| executable_file(&dir.join(path)))
        });
    }
    executable_file(path)
}

fn executable_file(path: &std::path::Path) -> bool {
    let Ok(metadata) = path.metadata() else {
        return false;
    };
    if !metadata.is_file() {
        return false;
    }
    #[cfg(target_os = "android")]
    {
        use rustix::fs::{Access, access};
        with_legacy_access(
            || AccessCredentials::parse(&std::fs::read_to_string("/proc/thread-self/status").ok()?),
            || access(path, Access::EXEC_OK),
        )
        .is_some_and(|result| result.is_ok())
    }
    #[cfg(all(unix, not(target_os = "android")))]
    {
        use rustix::fs::{Access, AtFlags, CWD, accessat};
        accessat(CWD, path, Access::EXEC_OK, AtFlags::EACCESS).is_ok()
    }
    #[cfg(not(unix))]
    {
        true
    }
}

#[cfg(test)]
mod tests {
    const APP: &str = "Uid:\t1000 1000 1000 1000\nGid:\t1000 1000 1000 1000\nGroups:\t1000 1015\nCapPrm:\t0000000000000000\nCapEff:\t0000000000000000\n";
    const ROOT: &str = "Uid:\t0 0 0 0\nGid:\t0 0 0 0\nGroups:\t\nCapPrm:\t0000000000000002\nCapEff:\t0000000000000002\n";

    fn legacy_access_equivalent(before: Option<&str>, after: Option<&str>) -> bool {
        let mut snapshots = [before, after].into_iter();
        super::with_legacy_access(
            || super::AccessCredentials::parse(snapshots.next()??),
            || false,
        )
        .inspect(|result| assert!(!result))
        .is_some()
    }

    #[test]
    fn android_legacy_access_requires_stable_equivalent_credentials() {
        let cases = [
            ("ordinary app", APP.to_owned(), true),
            ("equivalent root", ROOT.to_owned(), true),
            (
                "nonroot permitted-only capability",
                APP.replace("CapPrm:\t0000000000000000", "CapPrm:\t0000000000000002"),
                true,
            ),
            (
                "root permitted exceeds effective",
                ROOT.replace("CapEff:\t0000000000000002", "CapEff:\t0000000000000000"),
                false,
            ),
            (
                "nonroot effective capability",
                APP.replace("0000000000000000", "0000000000000002"),
                false,
            ),
            (
                "effective UID differs",
                APP.replace("Uid:\t1000 1000", "Uid:\t1000 1001"),
                false,
            ),
            (
                "effective GID differs",
                APP.replace("Gid:\t1000 1000", "Gid:\t1000 1001"),
                false,
            ),
            (
                "filesystem UID differs",
                APP.replace("Uid:\t1000 1000 1000 1000", "Uid:\t1000 1000 1000 1001"),
                false,
            ),
            (
                "filesystem GID differs",
                APP.replace("Gid:\t1000 1000 1000 1000", "Gid:\t1000 1000 1000 1001"),
                false,
            ),
            (
                "missing capability field",
                APP.replace("CapEff:\t0000000000000000\n", ""),
                false,
            ),
            (
                "malformed capability field",
                APP.replace("CapEff:\t0000000000000000", "CapEff:\t000000000000000z"),
                false,
            ),
            (
                "duplicate capability field",
                format!("{APP}CapEff:\t0000000000000000\n"),
                false,
            ),
            (
                "malformed fourth UID",
                APP.replace("Uid:\t1000 1000 1000 1000", "Uid:\t1000 1000 1000 oops"),
                false,
            ),
        ];
        let mut failures = Vec::new();
        for (name, status, expected) in &cases {
            if legacy_access_equivalent(Some(status), Some(status)) != *expected {
                failures.push(*name);
            }
        }
        if legacy_access_equivalent(None, Some(APP)) {
            failures.push("missing before snapshot");
        }
        if legacy_access_equivalent(Some(APP), None) {
            failures.push("missing after snapshot");
        }
        if legacy_access_equivalent(Some(APP), Some(&APP.replace("1000 1015", "1000 1028"))) {
            failures.push("changed supplemental groups");
        }
        if legacy_access_equivalent(
            Some(APP),
            Some(&APP.replace("1000 1000 1000 1000", "1001 1001 1001 1001")),
        ) {
            failures.push("changed otherwise-equivalent IDs");
        }
        assert!(
            failures.is_empty(),
            "wrong legacy access decision: {failures:?}"
        );
    }
}
