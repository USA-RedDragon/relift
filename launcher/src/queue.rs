/// Requests the UI raises for the queue module.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum QueueEvent {
    NewBuild,
    OpenQueue,
    OpenSettings,
    Launch(String),
    Mods(String),
    BuildSettings(String),
    Runtime(String),
}

/// Receives queue requests. A separate queue module implements this.
pub trait QueueSink {
    fn send(&mut self, event: QueueEvent);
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
