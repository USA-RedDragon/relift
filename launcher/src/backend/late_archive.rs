use super::{installed_cli_version, Backend};
use crate::components::Tool;
use crate::downloads::State;
use crate::platform::{Outcome, Report};
use crate::{Component, JobId, JobState, Manager};

pub(super) fn missing(report: &Report) -> Option<Tool> {
    if report.outcome != Outcome::Failed(Some(79)) {
        return None;
    }
    let text = std::str::from_utf8(&report.stderr).ok()?;
    let mut signals = text
        .lines()
        .filter_map(|line| line.strip_prefix("relift-rustlib-required "));
    let tool = Tool::from_slug(signals.next()?)?;
    (signals.next().is_none() && tool.rust_archive().is_some()).then_some(tool)
}

impl Backend {
    pub(super) fn poll_late_archive(
        &mut self,
        manager: &mut Manager,
        answer: Option<(JobId, Component)>,
    ) -> Option<(JobId, Component)> {
        let mut prompt = None;
        let mut resumed = false;
        let root = self.component_root.clone()?;
        let pending: Vec<_> = self
            .queue
            .lock()
            .unwrap()
            .jobs()
            .iter()
            .filter_map(|job| {
                if *job.state() != JobState::Waiting {
                    return None;
                }
                Some((
                    job.id(),
                    job.late_archive?,
                    installed_cli_version(&root, job.cli.as_deref()?)?.to_owned(),
                    job.late_offer.clone(),
                ))
            })
            .collect();
        for (id, tool, version, started) in pending {
            let fail = |reason| self.queue.lock().unwrap().archive_failed(id, reason);
            let Some(offer) = started.or_else(|| manager.archive_offer(tool, &version).cloned())
            else {
                manager.discover();
                if !manager.checking() {
                    fail(format!(
                        "No {} is available for relift {version}.",
                        tool.label()
                    ));
                }
                continue;
            };
            if offer.verified_archive(&root).is_some() {
                resumed |= self.queue.lock().unwrap().archive_ready(id, offer);
                continue;
            }
            if let Some((_, state)) = manager.archived_state(&offer) {
                match state {
                    State::Failed(error) => fail(error),
                    State::Cancelled => fail(format!("{} download cancelled.", tool.label())),
                    State::Done => fail(format!("{} failed verification.", tool.label())),
                    _ => {}
                }
                continue;
            }
            if manager.archive_consent(&offer) || answer.as_ref() == Some(&(id, offer.clone())) {
                match manager.download_late_archive(&offer) {
                    Ok(()) => {
                        if let Some(job) = self.queue.lock().unwrap().job_mut(id) {
                            job.late_offer = Some(offer);
                        }
                    }
                    Err(error) => fail(error),
                }
            } else if prompt.is_none() {
                prompt = Some((id, offer));
            }
        }
        if resumed {
            self.start_worker();
        }
        prompt
    }
}
