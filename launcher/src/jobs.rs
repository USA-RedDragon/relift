//! Launcher build queue core: ordered jobs, one active build, no progress or ETA (the queue
//! reports only states). A job holds an immutable snapshot of the CLI invocation (the relift
//! build command line, run by the one existing compiler) for one game at one pinned version.
use std::collections::BTreeSet;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct JobId(pub u64);

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum JobState {
    /// Waiting its turn (and, if `missing_tools` is non-empty in the view, for those tools).
    Waiting,
    Active,
    /// Cancel requested on the active build; the next build starts only after `acknowledge_cancel`.
    Cancelling,
    Done,
    Failed(String),
    Cancelled,
}

/// A reviewed import (when needed) and the builds that depend on it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BuildRequest {
    /// Output type, independent of the guest and the native add-on paths.
    pub kind: crate::platform::BuildKind,
    pub library: Option<crate::addons::Project>,
    pub inputs: Option<crate::rebuild::Inputs>,
    pub title: String,
    pub project: std::path::PathBuf,
    pub cache_namespace: Option<std::path::PathBuf>,
    pub commands: Vec<Vec<String>>,
    /// One preflight estimate per target, excluding the optional import.
    pub target_ms: Vec<u64>,
    pub host_dir: Option<std::path::PathBuf>,
    /// Human-readable targets, as the review step shows them.
    pub targets: String,
    /// Which runtime the build used, in plain words.
    pub runtime: String,
    /// The page's source, independent of any replacement project inputs.
    pub source: Option<std::path::PathBuf>,
    /// Selected original files or folders keyed by the manifest field they satisfy.
    pub originals: std::collections::BTreeMap<String, std::path::PathBuf>,
    /// Explicit worker limit for a browser build; zero keeps the usual default.
    pub web_jobs: u32,
}

impl BuildRequest {
    fn conflicts(&self, other: &Self) -> bool {
        if self.project == other.project {
            return true;
        }
        let native_game = |request: &Self| {
            request.kind == crate::platform::BuildKind::Game
                && request.source.is_none()
                && request.library.is_none()
        };
        if !native_game(self) || !native_game(other) {
            return false;
        }
        let identity = |namespace: &Option<std::path::PathBuf>| {
            namespace
                .as_deref()
                .filter(|path| path.is_absolute())
                .and_then(|path| relift_cache::directory_identity(path).ok())
        };
        match (
            identity(&self.cache_namespace),
            identity(&other.cache_namespace),
        ) {
            (Some(a), Some(b)) => a.as_os_str().eq_ignore_ascii_case(b.as_os_str()),
            _ => true,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, serde::Deserialize)]
pub(crate) struct Stage {
    pub row: String,
    pub stage: String,
    pub done: Option<u64>,
    pub total: Option<u64>,
    pub weights: Option<Weights>,
}

#[derive(Clone, Debug, PartialEq, Eq, serde::Deserialize)]
pub(crate) struct Weights {
    pub current: u64,
    pub later: u64,
}

impl Stage {
    pub fn fraction(&self) -> Option<f64> {
        let total = self.total.filter(|n| *n != 0)?;
        Some(self.done?.min(total) as f64 / total as f64)
    }
}

impl Progress {
    pub fn event(&mut self, line: &str) -> bool {
        if !line.starts_with('{') {
            return false;
        }
        let Ok(event) = serde_json::from_str::<Stage>(line) else {
            return false;
        };
        self.observe_stage(event);
        true
    }

    pub(crate) fn observe_stage(&mut self, event: Stage) {
        let previous = self
            .stage
            .as_ref()
            .filter(|e| e.row == event.row && e.stage == event.stage);
        if event.done.is_none() {
            if previous.is_some() {
                self.stage = None;
                self.stage_started = None;
            }
        } else {
            if previous.is_none_or(|e| e.total != event.total || e.done > event.done) {
                self.stage_started = Some(web_time::Instant::now());
            }
            self.stage = Some(event);
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(crate) enum BuildPause {
    #[default]
    Running,
    Requested,
    Held,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct Progress {
    pub resume_saved: bool,
    pub started: Option<web_time::Instant>,
    pub finished: Option<web_time::Instant>,
    pub command: usize,
    pub stage: Option<Stage>,
    pub stage_started: Option<web_time::Instant>,
    pub lines: std::collections::VecDeque<String>,
    pub executable: Option<std::path::PathBuf>,
    pub appimage: Option<std::path::PathBuf>,
    pub pause: BuildPause,
    pub out_of_memory: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Job {
    id: JobId,
    game: String,
    version: String,
    invocation: Vec<String>,
    required_tools: Vec<String>,
    state: JobState,
    publication_started: bool,
    pub(crate) request: Option<BuildRequest>,
    pub(crate) cli: Option<std::path::PathBuf>,
    pub(crate) progress: Progress,
    pub(crate) late_archive: Option<crate::components::Tool>,
    pub(crate) late_offer: Option<crate::Component>,
    pub(crate) resumed_archives: Vec<crate::Component>,
    pub(crate) resume_command: usize,
}

impl Job {
    pub fn id(&self) -> JobId {
        self.id
    }
    pub fn game(&self) -> &str {
        &self.game
    }
    /// The pinned version this job builds.
    pub fn version(&self) -> &str {
        &self.version
    }
    /// Snapshot of the CLI invocation taken at enqueue; never changes afterwards.
    pub fn invocation(&self) -> &[String] {
        &self.invocation
    }
    pub fn required_tools(&self) -> &[String] {
        &self.required_tools
    }
    pub fn state(&self) -> &JobState {
        &self.state
    }
    pub(crate) fn can_pause(&self) -> bool {
        self.state == JobState::Active && !self.publication_started
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum QueueError {
    UnknownJob(JobId),
    /// The operation needs a waiting job (move/remove) or the active job (complete/fail/cancel ack).
    WrongState(JobId),
}

#[derive(Default, Debug)]
pub struct BuildQueue {
    next_id: u64,
    jobs: Vec<Job>,
    tools: BTreeSet<String>,
    /// Builds allowed to run at the same time (at least one).
    limit: usize,
}

impl BuildQueue {
    pub fn new() -> Self {
        Self::default()
    }

    /// A queue that runs up to `limit` builds at once (never fewer than one).
    pub fn with_limit(limit: usize) -> Self {
        Self {
            limit,
            ..Self::default()
        }
    }

    /// Replace the set of tools currently installed (a waiting job becomes startable when all of its tools are present).
    pub fn set_available_tools<I: IntoIterator<Item = String>>(&mut self, tools: I) {
        self.tools = tools.into_iter().collect();
    }

    pub fn enqueue(
        &mut self,
        game: &str,
        version: &str,
        invocation: &[String],
        required_tools: &[String],
    ) -> JobId {
        let id = JobId(self.next_id);
        self.next_id += 1;
        self.jobs.push(Job {
            id,
            game: game.into(),
            version: version.into(),
            invocation: invocation.to_vec(),
            required_tools: required_tools.to_vec(),
            state: JobState::Waiting,
            publication_started: false,
            request: None,
            cli: None,
            progress: Progress::default(),
            late_archive: None,
            late_offer: None,
            resumed_archives: Vec::new(),
            resume_command: 0,
        });
        id
    }

    pub(crate) fn job_mut(&mut self, id: JobId) -> Option<&mut Job> {
        self.jobs.iter_mut().find(|j| j.id == id)
    }

    pub fn job(&self, id: JobId) -> Option<&Job> {
        self.jobs.iter().find(|j| j.id == id)
    }
    /// All jobs in order, finished ones included.
    pub fn jobs(&self) -> &[Job] {
        &self.jobs
    }
    pub fn waiting(&self) -> impl Iterator<Item = &Job> {
        self.jobs.iter().filter(|j| j.state == JobState::Waiting)
    }
    /// The active build (running or being cancelled), if any.
    pub fn active(&self) -> Option<&Job> {
        self.jobs
            .iter()
            .find(|j| matches!(j.state, JobState::Active | JobState::Cancelling))
    }
    /// Every running build (including ones being cancelled), in queue order.
    pub fn active_jobs(&self) -> impl Iterator<Item = &Job> {
        self.jobs
            .iter()
            .filter(|j| matches!(j.state, JobState::Active | JobState::Cancelling))
    }
    /// Tools a job still needs and that are not available.
    pub fn missing_tools(&self, id: JobId) -> Vec<String> {
        self.job(id)
            .map(|j| {
                j.required_tools
                    .iter()
                    .filter(|t| !self.tools.contains(*t))
                    .cloned()
                    .collect()
            })
            .unwrap_or_default()
    }

    /// Start the first waiting job whose tools are all present, if fewer than `limit` builds run. Jobs
    /// missing tools keep their place and wait; later ready jobs may start ahead of them.
    pub fn start_next(&mut self) -> Option<JobId> {
        self.start_next_matching(|_| true)
    }

    pub(crate) fn start_next_matching(&mut self, ready: impl Fn(JobId) -> bool) -> Option<JobId> {
        if self.active_jobs().count() >= self.limit.max(1) {
            return None;
        }
        let next = self.jobs.iter().position(|j| {
            j.state == JobState::Waiting
                && j.late_archive.is_none()
                && ready(j.id)
                && j.required_tools.iter().all(|t| self.tools.contains(t))
                && !j.request.as_ref().is_some_and(|request| {
                    self.active_jobs()
                        .filter_map(|job| job.request.as_ref())
                        .any(|active| request.conflicts(active))
                })
        })?;
        let j = &mut self.jobs[next];
        j.state = JobState::Active;
        Some(j.id)
    }

    fn idx(&self, id: JobId) -> Result<usize, QueueError> {
        self.jobs
            .iter()
            .position(|j| j.id == id)
            .ok_or(QueueError::UnknownJob(id))
    }
    fn idx_waiting(&self, id: JobId) -> Result<usize, QueueError> {
        let i = self.idx(id)?;
        if self.jobs[i].state == JobState::Waiting {
            Ok(i)
        } else {
            Err(QueueError::WrongState(id))
        }
    }
    fn idx_active(&self, id: JobId) -> Result<usize, QueueError> {
        let i = self.idx(id)?;
        if self.jobs[i].state == JobState::Active {
            Ok(i)
        } else {
            Err(QueueError::WrongState(id))
        }
    }

    /// Move a waiting job ahead of the previous waiting job. Returns whether it moved.
    pub fn move_up(&mut self, id: JobId) -> Result<bool, QueueError> {
        let i = self.idx_waiting(id)?;
        let Some(p) = (0..i)
            .rev()
            .find(|&p| self.jobs[p].state == JobState::Waiting)
        else {
            return Ok(false);
        };
        self.jobs.swap(p, i);
        Ok(true)
    }

    /// Remove a waiting job entirely.
    pub fn remove(&mut self, id: JobId) -> Result<Job, QueueError> {
        let i = self.idx_waiting(id)?;
        Ok(self.jobs.remove(i))
    }

    pub(crate) fn wait_for_archive(
        &mut self,
        id: JobId,
        tool: crate::components::Tool,
        command: usize,
    ) -> Result<(), QueueError> {
        let i = self.idx_active(id)?;
        let job = &mut self.jobs[i];
        job.late_archive = Some(tool);
        job.resume_command = command;
        job.state = JobState::Waiting;
        Ok(())
    }

    pub(crate) fn archive_ready(&mut self, id: JobId, offer: crate::Component) -> bool {
        let Ok(i) = self.idx_waiting(id) else {
            return false;
        };
        let job = &mut self.jobs[i];
        if job.late_archive.is_none() || job.late_archive != offer.native_tool() {
            return false;
        }
        job.late_archive = None;
        job.late_offer = None;
        job.resumed_archives.push(offer);
        true
    }

    pub(crate) fn archive_failed(&mut self, id: JobId, reason: String) {
        if let Ok(i) = self.idx_waiting(id) {
            self.jobs[i].late_archive = None;
            self.jobs[i].state = JobState::Failed(reason);
        }
    }

    /// The active build finished; the next `start_next` may start another.
    pub fn complete(&mut self, id: JobId) -> Result<(), QueueError> {
        let i = self.idx_active(id)?;
        self.jobs[i].state = JobState::Done;
        self.jobs[i].progress.pause = BuildPause::Running;
        Ok(())
    }

    pub(crate) fn dismiss(&mut self, id: JobId) -> Result<Job, QueueError> {
        let i = self.idx(id)?;
        if self.jobs[i].state != JobState::Done {
            return Err(QueueError::WrongState(id));
        }
        Ok(self.jobs.remove(i))
    }

    pub fn fail(&mut self, id: JobId, reason: &str) -> Result<(), QueueError> {
        let i = self.idx_active(id)?;
        self.jobs[i].state = JobState::Failed(reason.into());
        self.jobs[i].progress.pause = BuildPause::Running;
        Ok(())
    }

    /// Claim publication under the same queue lock as `request_cancel`. The job stays
    /// active until the worker completes or fails, keeping its project reserved during I/O.
    pub(crate) fn begin_publication(&mut self, id: JobId) -> Result<(), QueueError> {
        let i = self.idx_active(id)?;
        self.jobs[i].publication_started = true;
        Ok(())
    }

    /// Ask to cancel before publication starts. A waiting job is cancelled at once;
    /// an active job still open to cancellation goes to `Cancelling` and
    /// blocks the next build until the runner calls `acknowledge_cancel`.
    pub fn request_cancel(&mut self, id: JobId) -> Result<(), QueueError> {
        let i = self.idx(id)?;
        match self.jobs[i].state {
            JobState::Waiting => self.jobs[i].state = JobState::Cancelled,
            JobState::Active if !self.jobs[i].publication_started => {
                self.jobs[i].state = JobState::Cancelling
            }
            _ => return Err(QueueError::WrongState(id)),
        }
        Ok(())
    }

    /// The runner confirms the build process has stopped.
    pub fn acknowledge_cancel(&mut self, id: JobId) -> Result<(), QueueError> {
        let i = self.idx(id)?;
        if self.jobs[i].state != JobState::Cancelling {
            return Err(QueueError::WrongState(id));
        }
        self.jobs[i].state = JobState::Cancelled;
        self.jobs[i].progress.pause = BuildPause::Running;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn s(v: &[&str]) -> Vec<String> {
        v.iter().map(|x| x.to_string()).collect()
    }
    fn add(q: &mut BuildQueue, g: &str, tools: &[&str]) -> JobId {
        q.enqueue(g, "v1", &s(&["relift", "build", g]), &s(tools))
    }

    #[test]
    fn cancelling_a_paused_build_clears_pause_only_on_acknowledgement() {
        for pause in [BuildPause::Requested, BuildPause::Held] {
            let mut q = BuildQueue::new();
            let held = add(&mut q, "held", &[]);
            let waiting = add(&mut q, "waiting", &[]);
            assert_eq!(q.start_next(), Some(held));
            q.job_mut(held).unwrap().progress.pause = pause;
            q.request_cancel(held).unwrap();
            assert!(!q.job(held).unwrap().can_pause());
            assert_eq!(q.job(held).unwrap().progress.pause, pause);
            assert_eq!(q.start_next(), None);
            q.acknowledge_cancel(held).unwrap();
            assert_eq!(q.job(held).unwrap().progress.pause, BuildPause::Running);
            assert_eq!(q.start_next(), Some(waiting));
        }
    }

    #[test]
    fn a_build_that_finishes_before_pause_acknowledgement_drops_the_request() {
        for completed in [true, false] {
            let mut q = BuildQueue::new();
            let job = add(&mut q, "build", &[]);
            assert_eq!(q.start_next(), Some(job));
            q.job_mut(job).unwrap().progress.pause = BuildPause::Requested;
            if completed {
                q.complete(job).unwrap();
            } else {
                q.fail(job, "build stopped").unwrap();
            }
            assert!(!q.job(job).unwrap().can_pause());
            assert_eq!(q.job(job).unwrap().progress.pause, BuildPause::Running);
        }
    }

    #[test]
    fn one_active_and_completion_advances() {
        let mut q = BuildQueue::new();
        let a = add(&mut q, "a", &[]);
        let b = add(&mut q, "b", &[]);
        assert_eq!(q.start_next(), Some(a));
        assert_eq!(q.start_next(), None);
        q.complete(a).unwrap();
        assert_eq!(q.start_next(), Some(b));
        q.fail(b, "boom").unwrap();
        assert_eq!(q.job(b).unwrap().state(), &JobState::Failed("boom".into()));
        assert_eq!(q.start_next(), None);
    }

    #[test]
    fn missing_tools_wait_then_start() {
        let mut q = BuildQueue::new();
        let a = add(&mut q, "a", &["zig"]);
        let b = add(&mut q, "b", &[]);
        assert_eq!(q.missing_tools(a), s(&["zig"]));
        assert_eq!(q.start_next(), Some(b));
        q.complete(b).unwrap();
        assert_eq!(q.start_next(), None);
        q.set_available_tools(s(&["zig"]));
        assert!(q.missing_tools(a).is_empty());
        assert_eq!(q.start_next(), Some(a));
    }

    #[test]
    fn move_up_and_remove_only_waiting() {
        let mut q = BuildQueue::new();
        let a = add(&mut q, "a", &[]);
        let b = add(&mut q, "b", &[]);
        let c = add(&mut q, "c", &[]);
        assert_eq!(q.start_next(), Some(a));
        assert_eq!(q.move_up(c), Ok(true));
        assert_eq!(q.move_up(c), Ok(false)); // first waiting; the active job is not passed
        let order: Vec<_> = q.waiting().map(|j| j.id()).collect();
        assert_eq!(order, vec![c, b]);
        assert_eq!(q.move_up(a), Err(QueueError::WrongState(a)));
        assert_eq!(q.remove(a), Err(QueueError::WrongState(a)));
        assert_eq!(q.remove(c).unwrap().game(), "c");
        assert_eq!(q.remove(c), Err(QueueError::UnknownJob(c)));
        q.complete(a).unwrap();
        assert_eq!(q.start_next(), Some(b));
    }

    #[test]
    fn cancellation_and_publication_are_mutually_exclusive() {
        let mut q = BuildQueue::new();
        let first = add(&mut q, "a", &[]);
        let retry = add(&mut q, "a", &[]);
        let next = add(&mut q, "b", &[]);
        assert_eq!(q.start_next(), Some(first));
        q.request_cancel(first).unwrap();
        assert_eq!(
            q.begin_publication(first),
            Err(QueueError::WrongState(first))
        );
        q.acknowledge_cancel(first).unwrap();

        assert_eq!(q.start_next(), Some(retry));
        q.begin_publication(retry).unwrap();
        assert_eq!(q.request_cancel(retry), Err(QueueError::WrongState(retry)));
        assert_eq!(q.start_next(), None);
        q.fail(retry, "copy failed").unwrap();
        assert_eq!(q.start_next(), Some(next));
        q.begin_publication(next).unwrap();
        assert_eq!(q.request_cancel(next), Err(QueueError::WrongState(next)));
        q.complete(next).unwrap();
    }

    #[test]
    fn cancel_acknowledged_before_next() {
        let mut q = BuildQueue::new();
        let a = add(&mut q, "a", &[]);
        let b = add(&mut q, "b", &[]);
        q.start_next();
        q.request_cancel(a).unwrap();
        assert_eq!(q.start_next(), None);
        assert_eq!(q.complete(a), Err(QueueError::WrongState(a)));
        q.acknowledge_cancel(a).unwrap();
        assert_eq!(q.job(a).unwrap().state(), &JobState::Cancelled);
        assert_eq!(q.start_next(), Some(b));
        // waiting job cancels at once, needs no ack
        let c = add(&mut q, "c", &[]);
        q.request_cancel(c).unwrap();
        assert_eq!(q.job(c).unwrap().state(), &JobState::Cancelled);
        assert_eq!(q.acknowledge_cancel(c), Err(QueueError::WrongState(c)));
    }

    #[test]
    fn invocation_is_a_snapshot() {
        let mut q = BuildQueue::new();
        let mut inv = s(&["relift", "build", "g"]);
        let id = q.enqueue("g", "1.2.3", &inv, &[]);
        inv[2] = "other".into();
        let j = q.job(id).unwrap();
        assert_eq!(j.invocation(), &s(&["relift", "build", "g"])[..]);
        assert_eq!(j.version(), "1.2.3");
    }

    fn in_project(q: &mut BuildQueue, g: &str, dir: &str) -> JobId {
        let id = add(q, g, &[]);
        q.job_mut(id).unwrap().request = Some(BuildRequest {
            cache_namespace: std::path::absolute(dir).ok(),
            source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
            library: None,
            inputs: None,
            title: g.into(),
            project: dir.into(),
            commands: vec![],
            target_ms: vec![],
            host_dir: None,
            targets: String::new(),
            runtime: String::new(),
        });
        id
    }

    #[test]
    fn several_builds_run_at_once_up_to_the_limit() {
        let mut q = BuildQueue::with_limit(2);
        let (a, b, c) = (
            add(&mut q, "a", &[]),
            add(&mut q, "b", &[]),
            add(&mut q, "c", &[]),
        );
        assert_eq!(q.start_next(), Some(a));
        assert_eq!(q.start_next(), Some(b));
        assert_eq!(q.start_next(), None);
        let live: Vec<_> = q.active_jobs().map(|j| j.id()).collect();
        assert_eq!(live, vec![a, b]);
        q.complete(a).unwrap();
        assert_eq!(q.start_next(), Some(c));
    }

    #[test]
    fn cancelling_one_build_releases_the_next_only_after_the_stop_is_confirmed() {
        let mut q = BuildQueue::with_limit(2);
        let (a, b, c) = (
            add(&mut q, "a", &[]),
            add(&mut q, "b", &[]),
            add(&mut q, "c", &[]),
        );
        q.start_next();
        q.start_next();
        q.request_cancel(a).unwrap();
        assert_eq!(
            q.start_next(),
            None,
            "the cancelled build still holds its place"
        );
        assert_eq!(q.job(b).unwrap().state(), &JobState::Active);
        q.acknowledge_cancel(a).unwrap();
        assert_eq!(q.start_next(), Some(c));
        assert_eq!(
            q.job(b).unwrap().state(),
            &JobState::Active,
            "b was never touched"
        );
    }

    #[test]
    fn first_use_cache_aliases_do_not_overlap() {
        let root = tempfile::tempdir().unwrap();
        let mut q = BuildQueue::with_limit(2);
        let mut submit = |name: &str| {
            let project = root.path().join(name).join("game");
            std::fs::create_dir_all(&project).unwrap();
            let id = in_project(&mut q, name, project.to_str().unwrap());
            q.job_mut(id)
                .unwrap()
                .request
                .as_mut()
                .unwrap()
                .cache_namespace = Some(project.join("../../shared/projects/game"));
            id
        };
        let first = submit("one");
        let second = submit("two");
        assert!(!root.path().join("shared").exists());
        assert_eq!(q.start_next(), Some(first));
        assert_eq!(q.start_next(), None);
        q.complete(first).unwrap();
        assert_eq!(q.start_next(), Some(second));
    }

    #[test]
    fn unresolved_cache_identity_serializes_game_builds() {
        let root = tempfile::tempdir().unwrap();
        let blocked = root.path().join("not-a-directory");
        crate::fixture_file(&blocked, b"not a directory").unwrap();
        let mut q = BuildQueue::with_limit(2);
        let jobs = [
            ("one", blocked.join("projects/game")),
            ("two", root.path().join("another/projects/game")),
        ]
        .map(|(name, namespace)| {
            let id = in_project(&mut q, name, name);
            q.job_mut(id)
                .unwrap()
                .request
                .as_mut()
                .unwrap()
                .cache_namespace = Some(namespace);
            id
        });
        assert_eq!(q.start_next(), Some(jobs[0]));
        assert_eq!(q.start_next(), None);
    }

    #[cfg(unix)]
    #[test]
    fn cache_aliases_resolve_symlinks_before_parent_steps() {
        let root = tempfile::tempdir().unwrap();
        let physical = root.path().join("outer/nested");
        std::fs::create_dir_all(&physical).unwrap();
        let alias = root.path().join("alias");
        std::os::unix::fs::symlink(&physical, &alias).unwrap();
        let mut q = BuildQueue::with_limit(2);
        let jobs = [
            ("one", alias.join("../future/tail/../projects/game")),
            ("two", root.path().join("outer/future/projects/game")),
        ]
        .map(|(name, namespace)| {
            let id = in_project(&mut q, name, name);
            q.job_mut(id)
                .unwrap()
                .request
                .as_mut()
                .unwrap()
                .cache_namespace = Some(namespace);
            id
        });
        assert_eq!(q.start_next(), Some(jobs[0]));
        assert_eq!(q.start_next(), None);
    }

    #[test]
    fn two_builds_in_one_project_never_overlap() {
        let mut q = BuildQueue::with_limit(3);
        let a = in_project(&mut q, "a", "/p/one");
        let b = in_project(&mut q, "b", "/p/one");
        let c = in_project(&mut q, "c", "/p/two");
        assert_eq!(q.start_next(), Some(a));
        assert_eq!(
            q.start_next(),
            Some(c),
            "b waits for its project, c goes ahead"
        );
        assert_eq!(q.start_next(), None);
        q.complete(a).unwrap();
        assert_eq!(q.start_next(), Some(b));
    }
}
