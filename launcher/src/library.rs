/// One installed or built project shown in the library.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    pub id: String,
    pub title: String,
    pub detail: String,
}

/// The three library layouts. Grid is the default.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum LibraryView {
    #[default]
    Grid,
    List,
    Details,
}

impl LibraryView {
    pub const ALL: [LibraryView; 3] = [LibraryView::Grid, LibraryView::List, LibraryView::Details];

    pub fn label(self) -> &'static str {
        match self {
            LibraryView::Grid => "Grid",
            LibraryView::List => "List",
            LibraryView::Details => "Details",
        }
    }
}

/// Supplies library entries. A separate library module implements this.
pub trait LibrarySource {
    fn entries(&self) -> Vec<Entry>;
    fn project(&self, _id: &str) -> Option<std::path::PathBuf> {
        None
    }

    /// The same build the library will launch, without running it.
    fn build_info(&self, _id: &str) -> Option<&relift_info::Info> {
        None
    }

    /// The game's embedded icon, or `None` when unavailable. Repeated lookups
    /// share the same pixels until the library is rescanned.
    fn artwork(&self, _id: &str) -> Option<std::sync::Arc<egui::ColorImage>> {
        None
    }
}

impl LibrarySource for () {
    fn entries(&self) -> Vec<Entry> {
        Vec::new()
    }
}
