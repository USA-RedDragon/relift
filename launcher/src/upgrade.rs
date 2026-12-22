//! Launcher updates: discovery may run automatically, download and install may not.
use crate::{
    downloads::{Item, State},
    releases::{self, Offer},
    DownloadId, Manager,
};
use std::{
    fs, io,
    path::{Path, PathBuf},
    time::Duration,
};
use web_time::Instant;

pub(crate) const CURRENT: &str = match option_env!("RELIFT_LAUNCHER_VERSION") {
    Some(v) if !v.is_empty() => v,
    // Discovery and scheduled installs compare SemVer, including the first 0.0.0 release.
    _ => "0.0.0-dev",
};
const PERIOD: Duration = Duration::from_secs(6 * 60 * 60);
#[cfg(not(target_arch = "wasm32"))]
pub(crate) const SUPPORTED: bool = true;
#[cfg(target_arch = "wasm32")]
pub(crate) const SUPPORTED: bool = false;
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(crate) enum Phase {
    #[default]
    Offer,
    Deferred,
    Skipped,
    Transfer(DownloadId),
    Ready,
    Later,
    Failed,
}
#[derive(Default, serde::Deserialize, serde::Serialize)]
struct Choices {
    #[serde(default)]
    manual: bool,
    automatic: Option<bool>,
    #[serde(default)]
    components: std::collections::BTreeMap<String, String>,
    skipped: Option<String>,
    later: Option<Offer>,
}

type Discovery = crate::platform::tasks::Task<Result<Option<Offer>, String>>;
pub(crate) struct Updates {
    root: Option<PathBuf>,
    source: String,
    choices: Choices,
    check: Option<Discovery>,
    last: Option<Instant>,
    pub check_failed: bool,
    pub preference_error: Option<String>,
    pub prompt: bool,
    pub offer: Option<Offer>,
    pub state: Phase,
    pub status: String,
    pub error: String,
    pub install: bool,
    pub open: bool,
    pub busy: bool,
}
impl Updates {
    pub fn new(root: PathBuf, index: Option<&str>) -> Self {
        let source = index.unwrap_or(releases::API).to_string();
        let root = root.is_absolute().then(|| {
            root.join(if index.is_some() {
                "fixture-updates"
            } else {
                "launcher-updates"
            })
        });
        let mut choices: Choices = root
            .as_ref()
            .and_then(|root| fs::read(root.join("preferences.json")).ok())
            .and_then(|b| serde_json::from_slice(&b).ok())
            .unwrap_or_default();
        if choices.automatic.is_none() && choices.manual {
            choices.automatic = Some(false);
        }
        Self {
            root,
            source,
            check_failed: false,
            preference_error: None,
            choices,
            check: None,
            last: None,
            prompt: false,
            offer: None,
            state: Phase::Offer,
            status: "Not checked yet".into(),
            error: String::new(),
            install: false,
            open: false,
            busy: false,
        }
    }
    fn root(&self) -> io::Result<&Path> {
        self.root
            .as_deref()
            .ok_or_else(|| io::Error::other("Missing launcher data folder."))
    }
    fn persist(&self) -> io::Result<()> {
        let root = self.root()?;
        fs::create_dir_all(root)?;
        relift_cache::write_if_changed(
            &root.join("preferences.json"),
            &serde_json::to_vec(&self.choices)?,
        )?;
        Ok(())
    }
    pub fn needs_consent(&self) -> bool {
        SUPPORTED && self.choices.automatic.is_none()
    }
    pub fn auto(&self) -> bool {
        self.choices.automatic == Some(true)
    }
    pub fn automatic(&mut self, yes: bool) -> io::Result<()> {
        let before = self.choices.automatic.replace(yes);
        let prior_manual = std::mem::replace(&mut self.choices.manual, !yes);
        if let Err(error) = self.persist() {
            if yes {
                self.choices.automatic = before;
                self.choices.manual = prior_manual;
            }
            self.preference_error = Some(if yes {
                format!("Couldn’t save your choice: {error}")
            } else {
                format!(
                    "Automatic checks are off for this session. Couldn’t save your choice: {error}"
                )
            });
            return Err(error);
        }
        self.preference_error = None;
        if yes && before != Some(true) && !self.checking() {
            self.last = None;
            self.check();
        }
        Ok(())
    }
    pub fn hidden(&self, id: &str, version: &str) -> bool {
        self.choices
            .components
            .get(id)
            .is_some_and(|v| v == version)
    }
    pub fn hide_component(&mut self, id: &str, version: Option<&str>) -> io::Result<()> {
        if let Some(v) = version {
            self.choices.components.insert(id.into(), v.into());
        } else {
            self.choices.components.remove(id);
        }
        self.persist()
    }
    pub fn local(&self) -> bool {
        self.source != releases::API
    }
    pub fn checking(&self) -> bool {
        self.check.is_some()
    }
    pub fn due(&self) -> bool {
        self.auto() && self.last.is_none_or(|t| t.elapsed() >= PERIOD) && self.can_check()
    }
    pub fn can_check(&self) -> bool {
        SUPPORTED && !self.checking() && !self.pinned()
    }
    fn pinned(&self) -> bool {
        matches!(self.state, Phase::Ready | Phase::Later | Phase::Transfer(_))
    }
    pub fn check(&mut self) {
        if !self.can_check() {
            return;
        }
        self.status = "Checking for launcher updates…".into();
        self.check_failed = false;
        self.last = Some(Instant::now());
        let source = self.source.clone();
        self.check = Some(crate::platform::tasks::spawn(move || {
            releases::launcher(&source, &crate::own_host(), CURRENT)
        }));
    }
    fn discovered(&mut self, offer: Option<Offer>) {
        self.error.clear();
        self.offer = offer;
        self.status = if self.offer.is_some() {
            "Checked just now"
        } else {
            "No newer releases found"
        }
        .into();
        self.state = if self
            .offer
            .as_ref()
            .is_some_and(|o| Some(&o.version) == self.choices.skipped.as_ref())
        {
            Phase::Skipped
        } else {
            Phase::Offer
        };
        self.prompt = self.offer.is_some() && self.state == Phase::Offer && !self.open;
    }
    pub fn defer(&mut self) {
        self.prompt = false;
        self.state = Phase::Deferred;
        self.open = false;
    }
    pub fn skip(&mut self) -> io::Result<()> {
        self.choices.skipped = self.offer.as_ref().map(|o| o.version.clone());
        self.persist()?;
        self.state = Phase::Skipped;
        self.open = false;
        self.prompt = false;
        Ok(())
    }
    pub fn unskip(&mut self) -> io::Result<()> {
        self.choices.skipped = None;
        self.persist()?;
        self.state = Phase::Offer;
        Ok(())
    }
    fn package(&self) -> io::Result<PathBuf> {
        let name = releases::launcher_name(&crate::own_host()).map_err(io::Error::other)?;
        Ok(self.root()?.join("staged").join(name))
    }
    pub fn download(&mut self, manager: &mut Manager) -> io::Result<()> {
        let offer = self
            .offer
            .as_ref()
            .ok_or_else(|| io::Error::other("Check for updates first."))?;
        let dest = self.package()?;
        fs::create_dir_all(dest.parent().unwrap())?;
        self.prompt = false;
        self.error.clear();
        let id = manager.queue().add(Item {
            name: format!("Launcher · {}", offer.version),
            url: offer.url.clone(),
            size: Some(offer.size),
            sha256: Some(offer.hash.clone()),
            mirrors: vec![],
            dest,
        });
        self.state = Phase::Transfer(id);
        Ok(())
    }
    pub fn poll(&mut self, manager: &Manager) {
        if self.check.as_ref().is_some_and(|c| c.is_finished()) {
            match self
                .check
                .take()
                .unwrap()
                .join()
                .unwrap_or_else(|| Err("Could not check updates.".into()))
            {
                Ok(_) if self.pinned() => self.status = "Checked just now".into(),
                Ok(offer) => self.discovered(offer),
                Err(_) => {
                    self.check_failed = true;
                    self.status = "Couldn’t check for launcher updates.".into();
                }
            }
        }
        if let Phase::Transfer(id) = self.state {
            match manager
                .views()
                .into_iter()
                .find(|v| v.id == id)
                .map(|v| v.state)
            {
                Some(State::Done) => self.state = Phase::Ready,
                Some(State::Cancelled) | None => self.state = Phase::Offer,
                Some(State::Failed(e)) => {
                    self.error = e;
                    self.state = Phase::Failed;
                }
                _ => {}
            }
        }
    }
    pub fn schedule(&mut self, yes: bool) -> io::Result<()> {
        if yes && self.state != Phase::Ready {
            return Err(io::Error::other("Verify the download first."));
        }
        self.choices.later = if yes { self.offer.clone() } else { None };
        self.persist()?;
        self.state = if yes { Phase::Later } else { Phase::Ready };
        Ok(())
    }
    pub fn resume(&mut self, current: &str) -> io::Result<()> {
        if !self.scheduled() {
            return Ok(());
        }
        let Some(offer) = self.choices.later.take() else {
            return Ok(());
        };
        self.persist()?;
        let parse =
            |v: &str| semver::Version::parse(v.trim_start_matches('v')).map_err(io::Error::other);
        if parse(&offer.version)?
            .cmp_precedence(&parse(current)?)
            .is_gt()
        {
            self.offer = Some(offer);
            self.state = Phase::Ready;
            self.install = true;
        }
        Ok(())
    }
    pub fn scheduled(&self) -> bool {
        self.choices.later.is_some()
    }
    pub fn discard(&mut self) -> io::Result<()> {
        let package = self.package()?;
        self.schedule(false)?;
        if package.try_exists()? {
            fs::remove_file(package)?;
        }
        self.state = Phase::Offer;
        Ok(())
    }
}

mod replace;
#[cfg(target_os = "linux")]
pub use replace::stage_copy;
impl Updates {
    pub fn presented(&mut self) -> bool {
        static STARTED: std::sync::Once = std::sync::Once::new();
        STARTED.call_once(replace::presented);
        if !self.install || self.busy || self.state != Phase::Ready {
            return false;
        }
        self.install = false;
        let Some(offer) = &self.offer else {
            return false;
        };
        let installed = self
            .package()
            .and_then(|path| replace::install(&path, offer).map(|()| path));
        match installed {
            #[cfg(target_os = "android")]
            Ok(_) => {
                // The installer may still be waiting for confirmation. Keep
                // both the launcher and the verified package available.
                self.status = "Waiting for Android to install the update".into();
                false
            }
            #[cfg(not(target_os = "android"))]
            Ok(package) => {
                let _ = fs::remove_file(package);
                true
            }
            Err(e) => {
                self.error = e.to_string();
                self.open = true;
                self.state = Phase::Failed;
                false
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_tagged_builds_report_a_release_version() {
        let current = semver::Version::parse(CURRENT).unwrap();
        match option_env!("RELIFT_LAUNCHER_VERSION") {
            Some(tag) if !tag.is_empty() => assert_eq!(CURRENT, tag),
            _ => {
                assert_eq!(current.pre.as_str(), "dev");
                assert!(current < semver::Version::new(0, 0, 0));
            }
        }
    }
    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn update_consent_requires_an_absolute_data_folder() {
        let updates = Updates::new(PathBuf::from("relative-data"), None);
        assert!(updates.root().is_err());
        assert!(updates.needs_consent());
        assert!(!updates.due());
    }
    #[test]
    fn skip_component_is_scoped_to_the_exact_id_and_version() {
        let dir = tempfile::tempdir().unwrap();
        let mut u = Updates::new(dir.path().into(), None);
        u.hide_component("cli", Some("1.1.0")).unwrap();
        let mut u = Updates::new(dir.path().into(), None);
        assert!(u.hidden("cli", "1.1.0"));
        assert!(!u.hidden("cli", "1.2.0"));
        assert!(!u.hidden("gb", "1.1.0"));
        u.hide_component("cli", None).unwrap();
        assert!(!u.hidden("cli", "1.1.0"));
    }
    #[test]
    fn consent_on_next_start_is_consumed_once_and_never_downgrades() {
        let temp = tempfile::tempdir().unwrap();
        let mut u = Updates::new(temp.path().into(), None);
        u.offer = Some(Offer {
            version: "2.0.0".into(),
            note: String::new(),
            url: String::new(),
            hash: "a".repeat(64),
            size: 7,
        });
        u.state = Phase::Ready;
        u.schedule(true).unwrap();
        let mut next = Updates::new(temp.path().into(), None);
        next.resume("1.0.0").unwrap();
        assert!(next.install);
        assert!(!Updates::new(temp.path().into(), None).scheduled());
        next.schedule(true).unwrap();
        let mut current = Updates::new(temp.path().into(), None);
        current.resume("2.0.0").unwrap();
        assert!(!current.install);
    }
    #[test]
    fn check_and_download_are_not_install_consent() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("release");
        crate::fixture_file(&path, b"package").unwrap();
        let offer = Offer {
            version: "1.0.0".into(),
            note: String::new(),
            size: 7,
            url: path.to_str().unwrap().into(),
            hash: crate::downloads::sha256_of(&path).unwrap(),
        };
        let mut updates = Updates::new(dir.path().to_owned(), None);
        assert!(!updates.auto());
        assert!(!updates.due());
        let mut manager = crate::Manager::default();
        updates.discovered(Some(offer.clone()));
        assert!(manager.views().is_empty());
        assert!(updates.prompt);
        updates.defer();
        assert!(!updates.prompt);
        assert!(manager.views().is_empty());
        updates.skip().unwrap();
        let mut updates = Updates::new(dir.path().to_owned(), None);
        updates.discovered(Some(offer.clone()));
        assert!(!updates.prompt);
        updates.discovered(Some(Offer {
            version: "1.1.0".into(),
            ..offer
        }));
        assert!(updates.prompt);
        updates.download(&mut manager).unwrap();
        assert!(!updates.can_check());
        let pinned = updates.state;
        updates.check();
        assert!(!updates.checking());
        assert_eq!(updates.state, pinned);
        assert_eq!(manager.views().len(), 1);
        let deadline = web_time::Instant::now() + std::time::Duration::from_secs(4);
        while updates.state != Phase::Ready {
            manager.tick();
            updates.poll(&manager);
            assert!(web_time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert!(updates.package().unwrap().is_file());
        assert!(!updates.can_check());
        updates.check();
        assert!(!updates.checking());
        assert_eq!(updates.state, Phase::Ready);
        assert!(!updates.install);
        assert!(!updates.scheduled());
        updates.schedule(true).unwrap();
        assert!(updates.scheduled());
        updates.schedule(false).unwrap();
        assert!(!updates.scheduled());
    }
}
