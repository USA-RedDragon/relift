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
    pub library: Option<crate::addons::Project>,
    pub inputs: Option<crate::rebuild::Inputs>,
    pub title: String,
    pub project: std::path::PathBuf,
    pub commands: Vec<Vec<String>>,
    /// One preflight estimate per target, excluding the optional import.
    pub target_ms: Vec<u64>,
    pub host_dir: Option<std::path::PathBuf>,
    /// Human-readable targets, as the review step shows them.
    pub targets: String,
    /// Which runtime the build used, in plain words.
    pub runtime: String,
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
                self.stage_started = Some(std::time::Instant::now());
            }
            self.stage = Some(event);
        }
        true
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct Progress {
    pub started: Option<std::time::Instant>,
    pub finished: Option<std::time::Instant>,
    pub command: usize,
    pub stage: Option<Stage>,
    pub stage_started: Option<std::time::Instant>,
    pub lines: std::collections::VecDeque<String>,
    pub executable: Option<std::path::PathBuf>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Job {
    id: JobId,
    game: String,
    version: String,
    invocation: Vec<String>,
    required_tools: Vec<String>,
    state: JobState,
    pub(crate) request: Option<BuildRequest>,
    pub(crate) progress: Progress,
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
            request: None,
            progress: Progress::default(),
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
        if self.active_jobs().count() >= self.limit.max(1) {
            return None;
        }
        // Two builds in one project directory would write the same files.
        let busy: Vec<_> = self
            .active_jobs()
            .filter_map(|j| j.request.as_ref().map(|r| r.project.clone()))
            .collect();
        let tools = &self.tools;
        let j = self.jobs.iter_mut().find(|j| {
            j.state == JobState::Waiting
                && j.required_tools.iter().all(|t| tools.contains(t))
                && !j
                    .request
                    .as_ref()
                    .is_some_and(|r| busy.contains(&r.project))
        })?;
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

    /// The active build finished; the next `start_next` may start another.
    pub fn complete(&mut self, id: JobId) -> Result<(), QueueError> {
        let i = self.idx_active(id)?;
        self.jobs[i].state = JobState::Done;
        Ok(())
    }

    pub fn fail(&mut self, id: JobId, reason: &str) -> Result<(), QueueError> {
        let i = self.idx_active(id)?;
        self.jobs[i].state = JobState::Failed(reason.into());
        Ok(())
    }

    /// Ask to cancel. A waiting job is cancelled at once; the active job goes to `Cancelling` and
    /// blocks the next build until the runner calls `acknowledge_cancel`.
    pub fn request_cancel(&mut self, id: JobId) -> Result<(), QueueError> {
        let i = self.idx(id)?;
        match self.jobs[i].state {
            JobState::Waiting => self.jobs[i].state = JobState::Cancelled,
            JobState::Active => self.jobs[i].state = JobState::Cancelling,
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
