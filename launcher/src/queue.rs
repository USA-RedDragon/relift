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
    fn send(&mut self, event: QueueEvent);
    fn submit(&mut self, _request: &crate::BuildRequest) -> Result<crate::JobId, String> {
        Err("No build worker is connected.".into())
    }
    fn job(&self, _id: crate::JobId) -> Option<crate::Job> {
        None
    }
    /// Every build this session knows, oldest first, finished ones included.
    fn jobs(&self) -> Vec<crate::Job> {
        Vec::new()
    }
    fn cancel_job(&mut self, _id: crate::JobId) {}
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
