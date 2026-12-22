//! Background work. Natively each task is a thread. A single-threaded host (the
//! browser page) runs a task to completion when it is spawned; blocking work
//! there goes through async platform services instead.

/// Runs the closure on a thread of its own.
pub fn threaded<T: Send + 'static>(work: impl FnOnce() -> T + Send + 'static) -> Threaded<T> {
    Threaded(std::thread::spawn(work))
}

pub struct Threaded<T>(std::thread::JoinHandle<T>);

impl<T> Threaded<T> {
    pub fn is_finished(&self) -> bool {
        self.0.is_finished()
    }
    pub fn join(self) -> Option<T> {
        self.0.join().ok()
    }
}

/// Runs the closure now, on the calling thread.
pub fn inline<T: Send + 'static>(work: impl FnOnce() -> T + Send + 'static) -> Inline<T> {
    Inline(Some(work()))
}

pub struct Inline<T>(Option<T>);

impl<T> Inline<T> {
    pub fn is_finished(&self) -> bool {
        true
    }
    pub fn join(self) -> Option<T> {
        self.0
    }
}

#[cfg(not(target_arch = "wasm32"))]
pub use self::{threaded as spawn, Threaded as Task};

#[cfg(target_arch = "wasm32")]
pub use self::{inline as spawn, Inline as Task};
