use crate::Inst;

pub struct Layout<'a> {
    program: &'a [Inst],
    starts: Vec<usize>,
}

pub(crate) fn is_branch(name: &str) -> bool {
    name == "S_BRANCH" || name.starts_with("S_CBRANCH_")
}

fn destination(i: &Inst, next: usize) -> Option<usize> {
    if !is_branch(i.name()) {
        return None;
    }
    next.checked_add_signed(i.field("SIMM16")? as i16 as isize)
}

impl<'a> Layout<'a> {
    pub fn new(program: &'a [Inst]) -> Option<Self> {
        let mut starts = Vec::with_capacity(program.len().checked_add(1)?);
        let mut next = 0usize;
        starts.push(next);
        for i in program {
            next = next.checked_add(i.words())?;
            starts.push(next);
        }
        Some(Self { program, starts })
    }

    /// The one-past-end sentinel is valid for the compute dispatch loop.
    pub fn target(&self, index: usize) -> Option<usize> {
        let i = self.program.get(index)?;
        let word = destination(i, self.starts[index + 1])?;
        self.starts.binary_search(&word).ok()
    }
}
