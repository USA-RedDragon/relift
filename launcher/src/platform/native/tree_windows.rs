use std::collections::HashMap;
use std::io;
use std::mem::offset_of;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::os::windows::process::CommandExt;
use std::process::{Child, Command};
use std::{ptr, thread, time::Duration};
use windows_sys::Win32::Foundation::{
    ERROR_INVALID_PARAMETER, ERROR_MORE_DATA, ERROR_NO_MORE_FILES, HANDLE, INVALID_HANDLE_VALUE,
    WAIT_OBJECT_0,
};
use windows_sys::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Thread32First, Thread32Next, TH32CS_SNAPTHREAD, THREADENTRY32,
};
use windows_sys::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, IsProcessInJob,
    JobObjectBasicAccountingInformation, JobObjectBasicProcessIdList,
    JobObjectExtendedLimitInformation, QueryInformationJobObject, SetInformationJobObject,
    TerminateJobObject, JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, JOBOBJECT_BASIC_PROCESS_ID_LIST,
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
};
use windows_sys::Win32::System::Threading::{
    GetProcessIdOfThread, OpenProcess, OpenThread, ResumeThread, SuspendThread,
    WaitForSingleObject, CREATE_SUSPENDED, PROCESS_QUERY_LIMITED_INFORMATION,
    THREAD_QUERY_LIMITED_INFORMATION, THREAD_SUSPEND_RESUME, THREAD_SYNCHRONIZE,
};

pub(super) struct Tree {
    job: OwnedHandle,
    suspended: HashMap<u32, OwnedHandle>,
}

pub(super) fn spawn(command: &mut Command) -> io::Result<(Child, Tree)> {
    let mut child = command.creation_flags(CREATE_SUSPENDED).spawn()?;
    match Tree::attach(&child) {
        Ok(tree) => Ok((child, tree)),
        Err(error) => {
            let _ = child.kill();
            let _ = child.wait();
            Err(error)
        }
    }
}

fn thread_snapshot(mut visit: impl FnMut(THREADENTRY32) -> io::Result<bool>) -> io::Result<()> {
    let mut entry = THREADENTRY32 {
        dwSize: size_of::<THREADENTRY32>() as u32,
        ..THREADENTRY32::default()
    };
    unsafe {
        let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if snapshot == INVALID_HANDLE_VALUE {
            return Err(io::Error::last_os_error());
        }
        let snapshot = OwnedHandle::from_raw_handle(snapshot);
        let mut present = Thread32First(snapshot.as_raw_handle(), &mut entry);
        while present != 0 {
            if !visit(entry)? {
                return Ok(());
            }
            entry.dwSize = size_of::<THREADENTRY32>() as u32;
            present = Thread32Next(snapshot.as_raw_handle(), &mut entry);
        }
        let error = io::Error::last_os_error();
        if error.raw_os_error() == Some(ERROR_NO_MORE_FILES as i32) {
            Ok(())
        } else {
            Err(error)
        }
    }
}

fn open_handle(raw: HANDLE) -> io::Result<Option<OwnedHandle>> {
    if !raw.is_null() {
        return Ok(Some(unsafe { OwnedHandle::from_raw_handle(raw) }));
    }
    let error = io::Error::last_os_error();
    if error.raw_os_error() == Some(ERROR_INVALID_PARAMETER as i32) {
        Ok(None)
    } else {
        Err(error)
    }
}

fn exited(handle: &OwnedHandle) -> bool {
    unsafe { WaitForSingleObject(handle.as_raw_handle(), 0) == WAIT_OBJECT_0 }
}

impl Tree {
    fn attach(child: &Child) -> io::Result<Self> {
        let mut limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        let job = unsafe {
            let raw = CreateJobObjectW(ptr::null(), ptr::null());
            if raw.is_null() {
                return Err(io::Error::last_os_error());
            }
            let job = OwnedHandle::from_raw_handle(raw);
            if SetInformationJobObject(
                job.as_raw_handle(),
                JobObjectExtendedLimitInformation,
                ptr::from_ref(&limits).cast(),
                size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32,
            ) == 0
                || AssignProcessToJobObject(job.as_raw_handle(), child.as_raw_handle()) == 0
            {
                return Err(io::Error::last_os_error());
            }
            job
        };
        let mut started = false;
        thread_snapshot(|entry| {
            if entry.th32OwnerProcessID != child.id() {
                return Ok(true);
            }
            let thread =
                open_handle(unsafe { OpenThread(THREAD_SUSPEND_RESUME, 0, entry.th32ThreadID) })?
                    .ok_or_else(|| io::Error::other("Build process has no live initial thread"))?;
            if unsafe { ResumeThread(thread.as_raw_handle()) } == u32::MAX {
                return Err(io::Error::last_os_error());
            }
            started = true;
            Ok(false)
        })?;
        if !started {
            return Err(io::Error::other("Build process has no initial thread"));
        }
        Ok(Self {
            job,
            suspended: HashMap::new(),
        })
    }

    fn process_ids(&self) -> io::Result<Vec<usize>> {
        let header_words =
            offset_of!(JOBOBJECT_BASIC_PROCESS_ID_LIST, ProcessIdList) / size_of::<usize>();
        let mut words = vec![0usize; header_words + 16];
        loop {
            let bytes = u32::try_from(size_of_val(words.as_slice()))
                .map_err(|_| io::Error::other("Too many processes in build job"))?;
            if unsafe {
                QueryInformationJobObject(
                    self.job.as_raw_handle(),
                    JobObjectBasicProcessIdList,
                    words.as_mut_ptr().cast(),
                    bytes,
                    ptr::null_mut(),
                )
            } != 0
            {
                let header = unsafe { &*words.as_ptr().cast::<JOBOBJECT_BASIC_PROCESS_ID_LIST>() };
                let end = header_words + header.NumberOfProcessIdsInList as usize;
                return Ok(words[header_words..end].to_vec());
            }
            let error = io::Error::last_os_error();
            if error.raw_os_error() != Some(ERROR_MORE_DATA as i32) {
                return Err(error);
            }
            words.resize(words.len() * 2, 0);
        }
    }

    fn suspend_pass(&mut self) -> io::Result<bool> {
        let mut members = HashMap::new();
        let mut pids = self.process_ids()?;
        for pid in pids.iter().map(|&id| id as u32) {
            let Some(process) =
                open_handle(unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid) })?
            else {
                continue;
            };
            let mut in_job = 0;
            if unsafe {
                IsProcessInJob(
                    process.as_raw_handle(),
                    self.job.as_raw_handle(),
                    &mut in_job,
                )
            } == 0
            {
                return Err(io::Error::last_os_error());
            }
            if in_job != 0 {
                members.insert(pid, process);
            }
        }
        self.suspended.retain(|_, handle| !exited(handle));
        let mut stable = true;
        thread_snapshot(|entry| {
            let id = entry.th32ThreadID;
            if !members.contains_key(&entry.th32OwnerProcessID) || self.suspended.contains_key(&id)
            {
                return Ok(true);
            }
            stable = false;
            let access =
                THREAD_SUSPEND_RESUME | THREAD_QUERY_LIMITED_INFORMATION | THREAD_SYNCHRONIZE;
            let Some(handle) = open_handle(unsafe { OpenThread(access, 0, id) })? else {
                return Ok(true);
            };
            if unsafe { GetProcessIdOfThread(handle.as_raw_handle()) } != entry.th32OwnerProcessID {
                return Ok(true);
            }
            if unsafe { SuspendThread(handle.as_raw_handle()) } == u32::MAX {
                let error = io::Error::last_os_error();
                if !exited(&handle) {
                    return Err(error);
                }
            } else {
                self.suspended.insert(id, handle);
            }
            Ok(true)
        })?;
        if !stable {
            return Ok(false);
        }
        let mut latest = self.process_ids()?;
        pids.sort_unstable();
        latest.sort_unstable();
        Ok(pids == latest)
    }

    pub(super) fn pause(&mut self, paused: bool) -> bool {
        if paused {
            self.suspend_pass().unwrap_or(false)
        } else {
            self.suspended.retain(|_, handle| {
                !exited(handle) && unsafe { ResumeThread(handle.as_raw_handle()) } == u32::MAX
            });
            self.suspended.is_empty()
        }
    }

    pub(super) fn stop(self) {
        let mut state = JOBOBJECT_BASIC_ACCOUNTING_INFORMATION::default();
        unsafe {
            if TerminateJobObject(self.job.as_raw_handle(), 1) != 0 {
                while QueryInformationJobObject(
                    self.job.as_raw_handle(),
                    JobObjectBasicAccountingInformation,
                    ptr::from_mut(&mut state).cast(),
                    size_of::<JOBOBJECT_BASIC_ACCOUNTING_INFORMATION>() as u32,
                    ptr::null_mut(),
                ) != 0
                    && state.ActiveProcesses != 0
                {
                    thread::sleep(Duration::from_millis(10));
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::Stdio;
    use std::time::Instant;

    #[test]
    fn late_job_member_is_suspended_without_taking_its_initial_suspend_count() {
        let (mut root, mut tree) = spawn(
            Command::new("cmd.exe")
                .args(["/d", "/c", "pause"])
                .stdin(Stdio::piped())
                .stdout(Stdio::null()),
        )
        .unwrap();
        let deadline = Instant::now() + Duration::from_secs(5);
        while !tree.pause(true) {
            assert!(Instant::now() < deadline, "initial pause did not settle");
            thread::sleep(Duration::from_millis(10));
        }
        let mut late = Command::new("cmd.exe")
            .args(["/d", "/c", "exit 0"])
            .creation_flags(CREATE_SUSPENDED)
            .spawn()
            .unwrap();
        if unsafe { AssignProcessToJobObject(tree.job.as_raw_handle(), late.as_raw_handle()) } == 0
        {
            let error = io::Error::last_os_error();
            let _ = late.kill();
            let _ = late.wait();
            panic!("assign late fixture: {error}");
        }
        let mut initial = None;
        thread_snapshot(|entry| {
            if entry.th32OwnerProcessID == late.id() {
                initial = open_handle(unsafe {
                    OpenThread(THREAD_SUSPEND_RESUME, 0, entry.th32ThreadID)
                })?;
                return Ok(false);
            }
            Ok(true)
        })
        .unwrap();
        let initial = initial.unwrap();
        assert!(
            !tree.pause(true),
            "a new job member must trigger another pass"
        );
        assert!(tree.pause(true), "the newly suspended member must settle");
        assert_eq!(unsafe { SuspendThread(initial.as_raw_handle()) }, 2);
        assert_eq!(unsafe { ResumeThread(initial.as_raw_handle()) }, 3);
        assert!(tree.pause(false));
        assert_eq!(unsafe { ResumeThread(initial.as_raw_handle()) }, 1);
        assert_eq!(
            unsafe { WaitForSingleObject(late.as_raw_handle(), 5000) },
            WAIT_OBJECT_0
        );
        assert!(late.wait().unwrap().success());
        tree.stop();
        assert_eq!(
            unsafe { WaitForSingleObject(root.as_raw_handle(), 5000) },
            WAIT_OBJECT_0
        );
        let _ = root.wait().unwrap();
    }
}
