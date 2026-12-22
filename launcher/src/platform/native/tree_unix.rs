use rustix::process::{kill_process_group, Pid, Signal};
use std::io;
use std::os::unix::process::CommandExt;
use std::process::{Child, Command};

pub(super) struct Tree {
    group: Option<Pid>,
    held: bool,
}

pub(super) fn spawn(command: &mut Command) -> io::Result<(Child, Tree)> {
    let child = command.process_group(0).spawn()?;
    let group = i32::try_from(child.id()).ok().and_then(Pid::from_raw);
    Ok((child, Tree { group, held: false }))
}

impl Tree {
    pub(super) fn pause(&mut self, paused: bool) -> bool {
        if self.held == paused {
            return true;
        }
        let signal = if paused { Signal::STOP } else { Signal::CONT };
        if !self
            .group
            .is_some_and(|group| kill_process_group(group, signal).is_ok())
        {
            return false;
        }
        self.held = paused;
        true
    }

    pub(super) fn stop(self) {
        if let Some(group) = self.group {
            let _ = kill_process_group(group, Signal::KILL);
        }
    }
}
