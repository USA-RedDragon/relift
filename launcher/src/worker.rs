//! Process adapter for the build queue: runs the active job's CLI invocation as a real child
//! process (no shell, explicit trusted program path, argument vector taken verbatim from the job
//! snapshot) and reports only what the process did: its captured output and exit status. No
//! progress is invented. Failure and cancel are recorded in the queue before the next job can start.
use crate::jobs::{BuildQueue, JobId, JobState, QueueError};
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;

/// What the child did, as observed.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Outcome {
    /// Exited with status 0.
    Success,
    /// Exited non-zero (`Some(code)`) or was killed by a signal (`None`).
    Failed(Option<i32>),
    /// Could not be started (the message is the OS error).
    SpawnFailed(String),
    /// Stopped by a cancel request and reaped.
    Cancelled,
}

#[derive(Clone, Debug)]
pub struct Report {
    pub outcome: Outcome,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
}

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

/// Runs queue jobs through one trusted CLI executable.
type Observer = Arc<dyn Fn(&str) + Send + Sync>;
pub struct CliAdapter {
    cli: PathBuf,
    project: Option<PathBuf>,
    observer: Option<Observer>,
}

impl CliAdapter {
    /// `cli` is the explicit trusted path of the relift CLI; nothing is searched on `PATH`.
    pub fn new(cli: impl Into<PathBuf>) -> Self {
        Self {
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
            if inv.first().map(String::as_str) != trusted.as_deref() {
                q.fail(id, "untrusted invocation: program is not the trusted CLI")?;
                return Err(RunError::Untrusted(id));
            }
            inv[1..].to_vec()
        };
        let report = self.spawn_and_wait(&args, cancelled);
        match &report.outcome {
            Outcome::Success => q.complete(id)?,
            Outcome::Failed(Some(c)) => q.fail(id, &format!("exit status {c}"))?,
            Outcome::Failed(None) => q.fail(id, "terminated by signal")?,
            Outcome::SpawnFailed(e) => q.fail(id, &format!("spawn failed: {e}"))?,
            Outcome::Cancelled => {
                // Cancel is requested on the queue first (state Cancelling), then acknowledged
                // here only after the child has been reaped.
                if q.job(id).map(|j| j.state()) == Some(&JobState::Active) {
                    q.request_cancel(id)?;
                }
                q.acknowledge_cancel(id)?;
            }
        }
        Ok(Some((id, report)))
    }

    fn spawn_and_wait(&self, args: &[String], cancelled: impl Fn() -> bool) -> Report {
        let mut cmd = relift_proc::command(&self.cli);
        if let Some(dir) = &self.project {
            cmd.current_dir(dir);
        }
        #[cfg(unix)]
        std::os::unix::process::CommandExt::process_group(&mut cmd, 0);
        let mut child = match cmd
            .args(args)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
        {
            Ok(c) => c,
            Err(e) => {
                return Report {
                    outcome: Outcome::SpawnFailed(e.to_string()),
                    stdout: vec![],
                    stderr: vec![],
                };
            }
        };
        let drain = |r: Box<dyn Read + Send>| {
            let observer = self.observer.clone();
            std::thread::spawn(move || {
                let mut b = Vec::new();
                let mut reader = BufReader::new(r);
                loop {
                    let start = b.len();
                    match reader.read_until(b'\n', &mut b) {
                        Ok(0) | Err(_) => break,
                        Ok(_) => {
                            if let Some(observe) = &observer {
                                observe(String::from_utf8_lossy(&b[start..]).trim());
                                if b.len() > 65536 {
                                    b.drain(..start);
                                }
                            }
                        }
                    }
                }
                b
            })
        };
        let out = drain(Box::new(child.stdout.take().expect("piped")));
        let err = drain(Box::new(child.stderr.take().expect("piped")));
        let outcome = loop {
            if cancelled() {
                #[cfg(unix)]
                if let Some(pid) = rustix::process::Pid::from_raw(child.id() as i32) {
                    let _ = rustix::process::kill_process_group(pid, rustix::process::Signal::KILL);
                }
                let _ = child.kill();
                let _ = child.wait();
                break Outcome::Cancelled;
            }
            match child.try_wait() {
                Ok(Some(st)) if st.success() => break Outcome::Success,
                Ok(Some(st)) => break Outcome::Failed(st.code()),
                Ok(None) => std::thread::sleep(Duration::from_millis(10)),
                Err(e) => break Outcome::SpawnFailed(e.to_string()),
            }
        };
        Report {
            outcome,
            stdout: out.join().unwrap_or_default(),
            stderr: err.join().unwrap_or_default(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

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
        let t = std::time::Instant::now();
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
        let now = std::time::Instant::now();
        let (_, report) = adapter.run_next(&mut queue, &cancel).unwrap().unwrap();
        assert_eq!(report.outcome, Outcome::Cancelled);
        assert!(
            now.elapsed() < Duration::from_secs(3),
            "descendant kept the build pipes open"
        );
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
}
