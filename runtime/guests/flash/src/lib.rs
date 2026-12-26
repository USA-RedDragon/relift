//! The Flash runtime: Ruffle's player core, built with its `aot` feature
//! and without a renderer, so that lifted AVM2 code can run in place of
//! the bytecode.
//!
//! For now this crate only proves the wiring: it runs a SWF on Ruffle's
//! null backends and collects what the movie traces.

use std::cell::RefCell;
use std::rc::Rc;

pub use ruffle_core;
pub use ruffle_core::aot;

use ruffle_core::backend::log::LogBackend;
use ruffle_core::limits::ExecutionLimit;
use ruffle_core::tag_utils::SwfMovieData;
use ruffle_core::{PlayerBuilder, PlayerMode};

/// A log backend that keeps every `trace` message.
#[derive(Clone, Default)]
pub struct TraceLog(Rc<RefCell<Vec<String>>>);

impl TraceLog {
    /// Takes the messages traced so far.
    pub fn take(&self) -> Vec<String> {
        self.0.take()
    }
}

impl LogBackend for TraceLog {
    fn avm_trace(&self, message: &str) {
        self.0.borrow_mut().push(message.to_string());
    }

    fn avm_warning(&self, _message: &str) {}
}

/// Errors from [`run_swf`].
#[derive(Debug)]
pub enum RunError {
    /// The data is not a SWF movie Ruffle can read.
    Movie(String),
    /// The movie did not finish preloading.
    Preload,
}

/// Runs `frames` frames of the SWF movie `swf` on Ruffle's null renderer,
/// audio and navigator, with `aot` supplying native code for its ABC
/// methods, and returns the messages it traced.
pub fn run_swf(
    swf: &[u8],
    frames: usize,
    aot: Option<Rc<dyn aot::AotMethodSource>>,
) -> Result<Vec<String>, RunError> {
    let log = TraceLog::default();
    let movie = SwfMovieData::from_data(swf, "file:///movie.swf".to_string(), None, None)
        .map_err(|error| RunError::Movie(error.to_string()))?;
    let mut builder = PlayerBuilder::new()
        .with_movie(movie)
        .with_log(log.clone())
        .with_player_mode(PlayerMode::Debug);
    if let Some(aot) = aot {
        builder = builder.with_aot_method_source(aot);
    }
    let player = builder.build();
    let mut player = player.lock().expect("the player is not poisoned");
    if !player.preload(&mut ExecutionLimit::none()) {
        return Err(RunError::Preload);
    }
    for _ in 0..frames {
        player.run_frame();
    }
    Ok(log.take())
}
