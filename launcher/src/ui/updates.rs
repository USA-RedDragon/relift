//! Scan receipts off the paint thread. A missing receipt is an unmanaged build.
use super::*;
use std::{
    collections::{BTreeMap, BTreeSet},
    path::{Path, PathBuf},
    time::{Duration, Instant},
};

type Changes = BTreeMap<String, Vec<String>>;

#[derive(Default)]
pub(super) struct Updates {
    projects: BTreeMap<String, PathBuf>,
    changes: Changes,
    pending: BTreeSet<String>,
    scan: Option<std::thread::JoinHandle<Changes>>,
    next: Option<Instant>,
    back_to: Option<String>,
    titles: BTreeMap<String, String>,
}

impl Updates {
    pub fn tick(
        &mut self,
        ctx: &Context,
        lib: &dyn LibrarySource,
        entries: &[Entry],
        cli: Option<&Path>,
        components: &crate::Manager,
        queue: &dyn QueueSink,
    ) {
        let Some(cli) = cli else {
            return;
        };
        if self.scan.as_ref().is_some_and(|s| s.is_finished()) {
            self.changes = self.scan.take().unwrap().join().unwrap_or_default();
        }
        if self.scan.is_some() {
            ctx.request_repaint_after(Duration::from_millis(100));
            return;
        }
        let now = Instant::now();
        if self.next.is_some_and(|t| t > now)
            && entries.iter().all(|e| self.projects.contains_key(&e.id))
        {
            return;
        }
        self.next = Some(now + Duration::from_secs(4));
        self.titles = entries
            .iter()
            .map(|e| (e.id.clone(), e.title.clone()))
            .collect();
        self.projects = entries
            .iter()
            .filter_map(|e| Some((e.id.clone(), lib.project(&e.id)?)))
            .collect();
        if self.projects.is_empty() {
            return;
        }
        let jobs = queue.jobs();
        self.pending = self
            .projects
            .iter()
            .filter(|(_, dir)| {
                jobs.iter().any(|j| {
                    matches!(
                        j.state(),
                        crate::JobState::Waiting
                            | crate::JobState::Active
                            | crate::JobState::Cancelling
                    ) && j.request.as_ref().is_some_and(|r| r.project == **dir)
                })
            })
            .map(|(id, _)| id.clone())
            .collect();
        let mut work = Vec::new();
        for e in entries {
            let Some(project) = self.projects.get(&e.id) else {
                continue;
            };
            if self.pending.contains(&e.id) {
                continue;
            }
            let Ok(Some(built)) = crate::rebuild::load(project) else {
                continue;
            };
            let runtime = components
                .runtime_for(&built.inputs.guest, components.host(), &e.title)
                .map(|r| r.version);
            work.push((e.id.clone(), project.clone(), built, runtime));
        }
        let cli = cli.to_owned();
        self.scan = Some(std::thread::spawn(move || {
            work.into_iter()
                .map(|(id, dir, built, runtime)| {
                    let changes = built
                        .reasons(&cli, &dir, runtime.as_deref())
                        .unwrap_or_else(|e| vec![e.to_string()]);
                    (id, changes)
                })
                .collect()
        }));
        ctx.request_repaint_after(Duration::from_millis(100));
    }

    pub fn title(&self, id: &str) -> Option<&str> {
        self.titles.get(id).map(String::as_str)
    }
    pub fn take_return(&mut self) -> Option<String> {
        self.back_to.take()
    }
    pub fn reasons(&self, id: &str) -> &[String] {
        self.changes.get(id).map_or(&[], Vec::as_slice)
    }
    pub fn badge(&self, id: &str) -> Option<&'static str> {
        if self.pending.contains(id) {
            Some("Build queued")
        } else if self.reasons(id).is_empty() {
            None
        } else {
            Some("Update")
        }
    }
    pub fn menu(&self, id: &str) -> Vec<Action> {
        let mut actions = ACTIONS.to_vec();
        if !self.reasons(id).is_empty() && !self.pending.contains(id) {
            actions.insert(1, ("Review rebuild", QueueEvent::Rebuild));
        }
        actions
    }
}

impl Launcher {
    pub(super) fn project_action(
        &mut self,
        id: String,
        event: QueueEvent,
        queue: &mut dyn QueueSink,
    ) {
        queue.send(event.clone());
        let (Some(cli), Some(project)) = (&self.relift, self.updates.projects.get(&id)) else {
            return;
        };
        if matches!(event, QueueEvent::Runtime(_)) {
            self.queue_open = true;
            self.queue_view.open_tab(components_view::Tab::Installed);
            return;
        }
        self.updates.back_to = Some(id.clone());
        let game = self.updates.title(&id).unwrap_or_default().to_owned();
        self.source = Some(source_view::SourceView::existing(
            cli,
            project,
            &event,
            &self.components,
        ));
        if let Some(view) = &mut self.source {
            view.game = game;
            view.retitle();
        }
        self.updates.next = None;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_changed_game_gets_a_badge_and_a_rebuild_action_unless_queued() {
        let mut u = Updates::default();
        assert_eq!(u.badge("a"), None);
        assert!(u.menu("a").iter().all(|(n, _)| *n != "Review rebuild"));
        u.changes
            .insert("a".into(), vec!["Game file changed".into()]);
        assert_eq!(u.badge("a"), Some("Update"));
        assert_eq!(u.menu("a")[1].0, "Review rebuild");
        u.pending.insert("a".into());
        assert_eq!(u.badge("a"), Some("Build queued"));
        assert!(u.menu("a").iter().all(|(n, _)| *n != "Review rebuild"));
    }
}
