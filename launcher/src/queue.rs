/// Requests the UI raises for the queue module.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum QueueEvent {
    NewBuild,
    OpenQueue,
    OpenSettings,
    Launch(String),
    GameSettings(String),
    Mods(String),
    Rebuild(String),
    BuildSettings(String),
    Runtime(String),
}

/// Receives queue requests. A separate queue module implements this.
pub trait QueueSink {
    fn late_archive(
        &mut self,
        _manager: &mut crate::Manager,
        _answer: Option<(crate::JobId, crate::Component)>,
    ) -> Option<(crate::JobId, crate::Component)> {
        None
    }
    fn send(&mut self, event: QueueEvent);
    /// Only a confirmed mismatch warrants a browser rebuild.
    fn browser_update(&self, _id: &str) -> bool {
        false
    }
    /// Browser launches are consumed by the next UI frame, never by a subprocess.
    fn take_stored_launch(&mut self) -> Option<String> {
        None
    }
    fn submit(&mut self, _request: &crate::BuildRequest) -> Result<crate::JobId, String> {
        Err("No build worker is connected.".into())
    }
    /// Replace only this browser entry. Never fall back to an ordinary import.
    fn submit_replacement(
        &mut self,
        _id: &str,
        _request: &crate::BuildRequest,
    ) -> Result<crate::JobId, String> {
        Err("No browser replacement worker is connected.".into())
    }
    fn job(&self, _id: crate::JobId) -> Option<crate::Job> {
        None
    }
    /// Every build this session knows, oldest first, finished ones included.
    fn jobs(&self) -> Vec<crate::Job> {
        Vec::new()
    }
    fn move_job_up(&mut self, _id: crate::JobId) -> bool {
        false
    }
    fn remove_job(&mut self, _id: crate::JobId) -> bool {
        false
    }
    fn dismiss_job(&mut self, _id: crate::JobId) -> bool {
        false
    }
    fn cancel_job(&mut self, _id: crate::JobId) {}
    fn can_pause_job(&self, _id: crate::JobId) -> bool {
        false
    }
    fn pause_job(&mut self, _id: crate::JobId, _on: bool) {}
    fn register_output(&mut self, _path: &std::path::Path) -> Option<(String, Option<String>)> {
        None
    }
    fn playing(&self) -> bool {
        false
    }
    fn pending(&self) -> usize {
        0
    }
}

#[derive(Default)]
pub struct Recorder(pub Vec<QueueEvent>);

impl QueueSink for Recorder {
    fn send(&mut self, event: QueueEvent) {
        self.0.push(event);
    }
}
