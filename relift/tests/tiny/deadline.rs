fn drain(
    mut pipe: impl std::io::Read + Send + 'static,
) -> std::sync::mpsc::Receiver<std::io::Result<Vec<u8>>> {
    let (send, recv) = std::sync::mpsc::sync_channel(1);
    std::thread::spawn(move || {
        let mut bytes = Vec::new();
        let result = pipe.read_to_end(&mut bytes).map(|_| bytes);
        let _ = send.send(result);
    });
    recv
}

/// Capture both streams and bound the wait for the child and any inherited pipes.
pub fn child_output(
    command: &mut std::process::Command,
    timeout: std::time::Duration,
) -> std::io::Result<std::process::Output> {
    use std::io::{Error, ErrorKind};
    use std::process::{Output, Stdio};
    use std::sync::mpsc::RecvTimeoutError;
    use std::time::{Duration, Instant};

    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        command.process_group(0);
    }

    let started = Instant::now();
    let remaining = || timeout.saturating_sub(started.elapsed());
    let label = format!("{command:?}");
    let expired = || Error::new(ErrorKind::TimedOut, format!("{label} exceeded {timeout:?}"));
    let mut child = command
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()?;
    let stdout = drain(child.stdout.take().expect("stdout is piped"));
    let stderr = drain(child.stderr.take().expect("stderr is piped"));
    let receive = |pipe: std::sync::mpsc::Receiver<std::io::Result<Vec<u8>>>| {
        pipe.recv_timeout(remaining()).map_err(|err| match err {
            RecvTimeoutError::Timeout => expired(),
            RecvTimeoutError::Disconnected => Error::other("output reader disconnected"),
        })?
    };
    let result = (|| {
        let status = loop {
            if let Some(status) = child.try_wait()? {
                break status;
            }
            let left = remaining();
            if left.is_zero() {
                return Err(expired());
            }
            std::thread::sleep(left.min(Duration::from_millis(10)));
        };
        Ok(Output {
            status,
            stdout: receive(stdout)?,
            stderr: receive(stderr)?,
        })
    })();
    if result.is_err() {
        #[cfg(unix)]
        if let Some(group) = rustix::process::Pid::from_raw(child.id() as i32) {
            let _ = rustix::process::kill_process_group(group, rustix::process::Signal::KILL);
        }
        if child.try_wait()?.is_none() {
            if let Err(err) = child.kill()
                && child.try_wait()?.is_none()
            {
                return Err(err);
            }
            child.wait()?;
        }
    }
    result
}
