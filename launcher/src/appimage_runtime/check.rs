use super::AppImageRuntime;
use crate::platform::{ChildCli, Cli, CliCall, Pending};
use crate::{Backend, DownloadId, DownloadState, Manager};
use serde_json::Value;
use std::path::{Path, PathBuf};

enum Probe {
    Preview,
    Accepted(AppImageRuntime),
    Completed(Value),
}

enum Phase {
    Checking(Box<dyn Pending>, Probe),
    Offered(AppImageRuntime),
    Downloading(DownloadId, Value),
    Finished,
}

/// One Linux resource request, bound to the selected CLI and a caller-trusted
/// cache root, never to a path learned from CLI JSON. Drop to decline an offer.
pub struct AppImageCheck {
    cli: PathBuf,
    call: CliCall,
    cache: PathBuf,
    phase: Phase,
    resources: Option<Value>,
}

impl AppImageCheck {
    /// Pass the launcher's current settings --resources request (including its
    /// project directory) and the independently resolved absolute cache root.
    pub fn start(backend: &Backend, call: &CliCall, cache: &Path) -> Result<Self, String> {
        if !cache.is_absolute()
            || !matches!(&call.args[..], [cmd, arg, _, ..] if cmd == "settings" && arg == "--resources")
        {
            return Err("Expected a resource check and an absolute cache directory.".into());
        }
        let cli = backend.cli().ok_or("Select a CLI first.")?.to_owned();
        let pending = ChildCli::new(&cli).start(call.clone());
        Ok(Self {
            cli,
            call: call.clone(),
            cache: cache.to_owned(),
            phase: Phase::Checking(pending, Probe::Preview),
            resources: None,
        })
    }

    pub fn offer(&self) -> Option<&AppImageRuntime> {
        match &self.phase {
            Phase::Offered(offer) => Some(offer),
            _ => None,
        }
    }

    /// Only an explicit user decision may call this. Consent is consumed once.
    pub fn accept(&mut self) -> Result<(), String> {
        if self.offer().is_none() {
            return Err("No current AppImage runtime offer.".into());
        }
        if let Phase::Offered(offer) = std::mem::replace(&mut self.phase, Phase::Finished) {
            self.check(Probe::Accepted(offer));
        }
        Ok(())
    }

    fn check(&mut self, probe: Probe) {
        self.resources = None;
        self.phase = Phase::Checking(ChildCli::new(&self.cli).start(self.call.clone()), probe);
    }

    pub fn download(&self) -> Option<DownloadId> {
        match self.phase {
            Phase::Downloading(id, _) => Some(id),
            _ => None,
        }
    }

    /// Last successful raw answer; absent during revalidation or download.
    pub fn resources(&self) -> Option<&Value> {
        self.resources.as_ref()
    }

    /// Poll after ticking the same manager. False means still waiting, true
    /// means an offer, a newly queued download, or final resources are available.
    /// Keep polling during the download to trigger the completion check.
    /// Discard this check on error; retrying requires a new preview.
    pub fn poll(
        &mut self,
        backend: &Backend,
        call: &CliCall,
        cache: &Path,
        manager: &mut Manager,
    ) -> Result<bool, String> {
        if backend.cli() != Some(&self.cli) || call != &self.call || cache != self.cache {
            self.phase = Phase::Finished;
            self.resources = None;
            return Err("The CLI, settings or cache changed. Check resources again.".into());
        }
        let (mut pending, probe) = match std::mem::replace(&mut self.phase, Phase::Finished) {
            settled @ (Phase::Finished | Phase::Offered(_)) => {
                self.phase = settled;
                return Ok(true);
            }
            Phase::Downloading(id, pin) => {
                let view = manager.views().into_iter().find(|v| v.id == id);
                match view.map(|v| v.state) {
                    Some(DownloadState::Done) => self.check(Probe::Completed(pin)),
                    Some(DownloadState::Failed(reason)) => return Err(reason),
                    None | Some(DownloadState::Cancelled) => {
                        return Err("AppImage runtime download stopped.".into())
                    }
                    _ => self.phase = Phase::Downloading(id, pin),
                }
                return Ok(false);
            }
            Phase::Checking(pending, probe) => (pending, probe),
        };
        let Some(out) = pending.poll() else {
            self.phase = Phase::Checking(pending, probe);
            return Ok(false);
        };
        if let Some(error) = out.spawn_error {
            return Err(error);
        }
        if out.code != Some(0) {
            return Err(format!(
                "Resource check failed: {}",
                String::from_utf8_lossy(&out.stderr).trim()
            ));
        }
        let resources: Value = serde_json::from_slice(&out.stdout).map_err(|e| e.to_string())?;
        match probe {
            Probe::Preview => {
                if let Some(offer) = manager.appimage_runtime(cache, &resources)? {
                    self.phase = Phase::Offered(offer);
                }
            }
            Probe::Accepted(offer) => {
                let pin = offer.pin.clone();
                let id = manager
                    .download_appimage_runtime(offer, &resources)
                    .ok_or("AppImage runtime requirements changed. Check resources again.")?;
                self.phase = Phase::Downloading(id, pin);
                return Ok(true);
            }
            Probe::Completed(pin) => {
                if resources["tools"]["AppImage runtime"] != true
                    || resources["appimage_runtime"] != pin
                {
                    return Err(
                        "The selected CLI did not confirm the installed AppImage runtime.".into(),
                    );
                }
            }
        }
        self.resources = Some(resources);
        Ok(true)
    }
}
