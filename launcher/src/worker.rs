//! Process adapter for the build queue: runs the active job's CLI invocation as a real child
//! process (no shell, explicit trusted program path, argument vector taken verbatim from the job
//! snapshot) and reports only what the process did: its captured output and exit status. No
//! progress is invented. Failure and cancel are recorded in the queue before the next job can start.
use crate::jobs::{BuildQueue, JobId, JobState, QueueError};
use crate::platform::{ChildRunner, Invocation, Runner};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

pub use crate::platform::{Outcome, Report};

#[derive(Debug)]
pub enum RunError {
    Queue(QueueError),
    /// `invocation[0]` is not the trusted CLI's file name, or the invocation is empty.
    Untrusted(JobId),
}

impl From<QueueError> for RunError {
    fn from(e: QueueError) -> Self {
        RunError::Queue(e)
    }
}

/// Runs queue jobs through one trusted CLI.
type Observer = Arc<dyn Fn(&str) + Send + Sync>;
pub struct CliAdapter {
    runner: Arc<dyn Runner>,
    cli: PathBuf,
    project: Option<PathBuf>,
    observer: Option<Observer>,
}

impl CliAdapter {
    /// `cli` is the explicit trusted path of the relift CLI; nothing is searched on `PATH`.
    pub fn new(cli: impl Into<PathBuf>) -> Self {
        let cli = cli.into();
        Self::with_runner(Arc::new(ChildRunner::new(cli.clone())), cli)
    }
    /// Drive the queue through any [`Runner`]; `cli` names the trusted program.
    pub fn with_runner(runner: Arc<dyn Runner>, cli: impl Into<PathBuf>) -> Self {
        Self {
            runner,
            cli: cli.into(),
            project: None,
            observer: None,
        }
    }
    pub(crate) fn in_project(mut self, dir: PathBuf, observe: Observer) -> Self {
        self.project = Some(dir);
        self.observer = Some(observe);
        self
    }
    pub fn cli(&self) -> &Path {
        &self.cli
    }

    /// Start the next ready job, run it to the end (or until `cancel` is set) and record the
    /// result in the queue. Returns `None` when nothing could start. On cancel the child is
    /// killed and reaped before `acknowledge_cancel`, so the next job never overlaps it.
    pub fn run_next(
        &self,
        q: &mut BuildQueue,
        cancel: &AtomicBool,
    ) -> Result<Option<(JobId, Report)>, RunError> {
        self.run_until(q, || cancel.load(Ordering::SeqCst))
    }
    pub(crate) fn run_until(
        &self,
        q: &mut BuildQueue,
        cancelled: impl Fn() -> bool,
    ) -> Result<Option<(JobId, Report)>, RunError> {
        let Some(id) = q.start_next() else {
            return Ok(None);
        };
        let args: Vec<String> = {
            let inv = q.job(id).expect("started job exists").invocation();
            let trusted = self
                .cli
                .file_name()
                .map(|n| n.to_string_lossy().into_owned());
            if !self.cli.is_absolute() || inv.first().map(String::as_str) != trusted.as_deref() {
                q.fail(id, "untrusted invocation: program is not the trusted CLI")?;
                return Err(RunError::Untrusted(id));
            }
            inv[1..].to_vec()
        };
        let report = self.runner.run(
            &Invocation {
                args: &args,
                project: self.project.as_deref(),
                observe: self.observer.as_deref(),
            },
            &cancelled,
        );
        match &report.outcome {
            Outcome::Success => q.complete(id)?,
            Outcome::Failed(Some(c)) => q.fail(id, &format!("exit status {c}"))?,
            Outcome::Failed(None) => q.fail(id, "terminated by signal")?,
            Outcome::SpawnFailed(e) => q.fail(id, &format!("spawn failed: {e}"))?,
            Outcome::Cancelled => {
                if q.job(id).map(|j| j.state()) == Some(&JobState::Active) {
                    q.request_cancel(id)?;
                }
                q.acknowledge_cancel(id)?;
            }
        }
        Ok(Some((id, report)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    const SHELL: &str = "/bin/sh";

    fn s(v: &[&str]) -> Vec<String> {
        v.iter().map(|x| x.to_string()).collect()
    }

    // Execute only the installed shell: a concurrent fork can retain a writable descriptor
    // to a freshly written executable even after rename, causing ETXTBSY. Pass the fixed
    // script as data and keep the synthetic CLI's arguments separate from shell syntax.
    fn fixture(args: &[&str]) -> Vec<String> {
        const SCRIPT: &str = r#"
            printf 'out:%s\n' "$*"
            printf 'err:%s\n' "$1" >&2
            case "$1" in
                fail) exit 3 ;;
                hang) kill -STOP "$$" ;;
            esac
        "#;
        let mut invocation = s(&["sh", "-c", SCRIPT, "fixture"]);
        invocation.extend(s(args));
        invocation
    }

    #[cfg(unix)]
    #[test]
    fn child_adapter_rejects_program_names_without_an_absolute_path() {
        let mut queue = BuildQueue::new();
        let id = queue.enqueue("g", "v1", &fixture(&["build"]), &[]);
        let result = CliAdapter::new("sh").run_next(&mut queue, &AtomicBool::new(false));
        assert!(matches!(result, Err(RunError::Untrusted(job)) if job == id));
        assert!(matches!(
            queue.job(id).unwrap().state(),
            JobState::Failed(_)
        ));
    }

    #[test]
    fn success_captures_output_and_args_verbatim() {
        let mut q = BuildQueue::new();
        let id = q.enqueue("g", "v1", &fixture(&["build", "a b;$(x)"]), &[]);
        let r = CliAdapter::new(SHELL)
            .run_next(&mut q, &AtomicBool::new(false))
            .unwrap()
            .unwrap()
            .1;
        assert_eq!(r.outcome, Outcome::Success);
        assert_eq!(String::from_utf8(r.stdout).unwrap(), "out:build a b;$(x)\n");
        assert_eq!(String::from_utf8(r.stderr).unwrap(), "err:build\n");
        assert_eq!(q.job(id).unwrap().state(), &JobState::Done);
    }

    #[test]
    fn failure_is_recorded_and_next_job_then_starts() {
        let mut q = BuildQueue::new();
        let a = q.enqueue("a", "v1", &fixture(&["fail"]), &[]);
        let b = q.enqueue("b", "v1", &fixture(&["ok"]), &[]);
        let ad = CliAdapter::new(SHELL);
        let no = AtomicBool::new(false);
        let (_, r) = ad.run_next(&mut q, &no).unwrap().unwrap();
        assert_eq!(r.outcome, Outcome::Failed(Some(3)));
        assert_eq!(
            q.job(a).unwrap().state(),
            &JobState::Failed("exit status 3".into())
        );
        let (id, _) = ad.run_next(&mut q, &no).unwrap().unwrap();
        assert_eq!(id, b);
    }

    #[test]
    fn cancel_kills_acknowledges_before_next() {
        let mut q = BuildQueue::new();
        let a = q.enqueue("a", "v1", &fixture(&["hang"]), &[]);
        let b = q.enqueue("b", "v1", &fixture(&["ok"]), &[]);
        let ad = CliAdapter::new(SHELL);
        let cancel = AtomicBool::new(true);
        let t = web_time::Instant::now();
        let (id, r) = ad.run_next(&mut q, &cancel).unwrap().unwrap();
        assert!(t.elapsed() < Duration::from_secs(10));
        assert_eq!((id, r.outcome), (a, Outcome::Cancelled));
        assert_eq!(q.job(a).unwrap().state(), &JobState::Cancelled);
        assert_eq!(q.start_next(), Some(b));
    }

    #[cfg(unix)]
    #[test]
    fn cancelling_a_build_does_not_wait_for_its_compiler() {
        let mut queue = BuildQueue::new();
        let command = s(&["sh", "-c", "sleep 4 & printf 'started\\n'; wait"]);
        queue.enqueue("test", "", &command, &[]);
        let cancel = Arc::new(AtomicBool::new(false));
        let flag = cancel.clone();
        let adapter = CliAdapter::new(SHELL).in_project(
            std::env::current_dir().unwrap(),
            Arc::new(move |line| {
                if line == "started" {
                    flag.store(true, Ordering::Release);
                }
            }),
        );
        let now = web_time::Instant::now();
        let (_, report) = adapter.run_next(&mut queue, &cancel).unwrap().unwrap();
        assert_eq!(report.outcome, Outcome::Cancelled);
        assert!(
            now.elapsed() < Duration::from_secs(3),
            "descendant kept the build pipes open"
        );
    }

    #[cfg(unix)]
    #[test]
    fn cancellation_stops_descendants_even_after_the_cli_exits() {
        let mut queue = BuildQueue::new();
        let command = s(&["sh", "-c", "sleep 4 & printf 'started\\n'"]);
        queue.enqueue("test", "", &command, &[]);
        let ready = Arc::new(std::sync::OnceLock::new());
        let signal = ready.clone();
        let adapter = CliAdapter::new(SHELL).in_project(
            std::env::current_dir().unwrap(),
            Arc::new(move |line| {
                if line == "started" {
                    let _ = signal.set(web_time::Instant::now());
                }
            }),
        );
        let (_, report) = adapter
            .run_until(&mut queue, || {
                ready
                    .get()
                    .is_some_and(|started| started.elapsed() > Duration::from_millis(300))
            })
            .unwrap()
            .unwrap();
        assert_eq!(report.outcome, Outcome::Cancelled);
    }

    #[cfg(windows)]
    #[test]
    #[ignore = "child process fixture"]
    fn windows_tree_leaf() {
        std::thread::park_timeout(Duration::from_secs(5));
    }

    #[cfg(windows)]
    #[test]
    #[ignore = "child process fixture"]
    fn windows_tree_root() {
        let mut leaf = relift_proc::command(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "worker::tests::windows_tree_leaf",
                "--ignored",
                "--nocapture",
            ])
            .spawn()
            .unwrap();
        assert_ne!(leaf.id(), 0);
        let _reap = std::thread::spawn(move || leaf.wait());
        println!("\ndescendant started");
    }

    #[cfg(windows)]
    #[test]
    fn windows_cancellation_ends_the_job_object_and_drains_its_pipes() {
        let exe = std::env::current_exe().unwrap();
        let mut queue = BuildQueue::new();
        let invocation = s(&[
            exe.file_name().unwrap().to_str().unwrap(),
            "--exact",
            "worker::tests::windows_tree_root",
            "--ignored",
            "--nocapture",
        ]);
        let id = queue.enqueue("test", "", &invocation, &[]);
        let ready = Arc::new(std::sync::OnceLock::new());
        let signal = ready.clone();
        let adapter = CliAdapter::new(exe).in_project(
            std::env::current_dir().unwrap(),
            Arc::new(move |line| {
                if line == "descendant started" {
                    let _ = signal.set(web_time::Instant::now());
                }
            }),
        );
        let start = web_time::Instant::now();
        let (_, report) = adapter
            .run_until(&mut queue, || {
                ready
                    .get()
                    .is_some_and(|started| started.elapsed() > Duration::from_millis(300))
            })
            .unwrap()
            .unwrap();
        assert_eq!(report.outcome, Outcome::Cancelled, "{report:?}");
        assert!(start.elapsed() < Duration::from_secs(4));
        assert_eq!(queue.job(id).unwrap().state(), &JobState::Cancelled);
    }

    #[test]
    fn untrusted_program_and_missing_cli_fail_the_job() {
        let mut q = BuildQueue::new();
        let a = q.enqueue("a", "v1", &s(&["/bin/sh", "-c", "echo hi"]), &[]);
        let no = AtomicBool::new(false);
        assert!(matches!(
            CliAdapter::new(SHELL).run_next(&mut q, &no),
            Err(RunError::Untrusted(_))
        ));
        assert!(matches!(q.job(a).unwrap().state(), JobState::Failed(_)));
        let b = q.enqueue("b", "v1", &s(&["nope", "x"]), &[]);
        let (_, r) = CliAdapter::new("/nonexistent/nope")
            .run_next(&mut q, &no)
            .unwrap()
            .unwrap();
        assert!(matches!(r.outcome, Outcome::SpawnFailed(_)));
        assert!(matches!(q.job(b).unwrap().state(), JobState::Failed(_)));
    }

    /// Real CLI: only runs when RELIFT_CLI names a built relift binary; passes `--help` as an
    /// explicit argument (not guessed: the test fails if the CLI does not accept it).
    #[test]
    fn real_cli_help() {
        let Some(cli) = std::env::var_os("RELIFT_CLI") else {
            return;
        };
        let mut q = BuildQueue::new();
        let id = q.enqueue("g", "v1", &s(&["relift", "--help"]), &[]);
        let r = CliAdapter::new(cli)
            .run_next(&mut q, &AtomicBool::new(false))
            .unwrap()
            .unwrap()
            .1;
        assert_eq!(
            r.outcome,
            Outcome::Success,
            "{}",
            String::from_utf8_lossy(&r.stderr)
        );
        assert!(!r.stdout.is_empty());
        assert_eq!(q.job(id).unwrap().state(), &JobState::Done);
    }

    #[test]
    fn a_non_process_runner_completes_and_fails_queue_jobs() {
        struct Fake(Outcome);
        impl Runner for Fake {
            fn program(&self) -> String {
                "relift".into()
            }
            fn run(&self, job: &Invocation<'_>, _: &dyn Fn() -> bool) -> Report {
                Report {
                    outcome: self.0.clone(),
                    stdout: job.args.join(" ").into_bytes(),
                    stderr: vec![],
                }
            }
        }
        let mut q = BuildQueue::new();
        let ok = q.enqueue("g", "v1", &s(&["relift", "build", "x"]), &[]);
        let bad = q.enqueue("h", "v1", &s(&["relift", "build", "y"]), &[]);
        let no = AtomicBool::new(false);
        let cli = std::env::current_dir().unwrap().join("relift");
        let good = CliAdapter::with_runner(Arc::new(Fake(Outcome::Success)), &cli);
        let (_, report) = good.run_next(&mut q, &no).unwrap().unwrap();
        assert_eq!(report.stdout, b"build x");
        assert_eq!(q.job(ok).unwrap().state(), &JobState::Done);
        let fails = CliAdapter::with_runner(Arc::new(Fake(Outcome::Failed(Some(2)))), &cli);
        fails.run_next(&mut q, &no).unwrap();
        assert_eq!(
            q.job(bad).unwrap().state(),
            &JobState::Failed("exit status 2".into())
        );
    }
}
