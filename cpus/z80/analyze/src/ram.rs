use std::rc::Rc;

use crate::state::RAM;
use crate::val::Abs;

const PAGE: usize = 128;
const PAGES: usize = 0x2000 / PAGE;
const PAGES_64K: usize = 0x10000 / PAGE;

type Page = [Option<Abs>; PAGE];

#[derive(Clone, Debug)]
pub(crate) struct Ram {
    pages: Rc<[Option<Rc<Page>>]>,
}

impl Default for Ram {
    fn default() -> Ram {
        Ram::with_pages(PAGES)
    }
}

impl PartialEq for Ram {
    fn eq(&self, o: &Ram) -> bool {
        Rc::ptr_eq(&self.pages, &o.pages)
            || self
                .pages
                .iter()
                .zip(o.pages.iter())
                .all(|(a, b)| match (a, b) {
                    (None, None) => true,
                    (Some(a), Some(b)) => Rc::ptr_eq(a, b) || a == b,
                    _ => false,
                })
    }
}

impl Eq for Ram {}

impl Ram {
    fn with_pages(n: usize) -> Ram {
        Ram {
            pages: (0..n).map(|_| None).collect(),
        }
    }

    /// Cells for all 64 KiB, as the MSX1's RAM in slot 3.
    pub(crate) fn full() -> Ram {
        Ram::with_pages(PAGES_64K)
    }

    /// An empty RAM of the same size.
    pub(crate) fn empty_like(&self) -> Ram {
        Ram::with_pages(self.pages.len())
    }

    fn split(&self, c: u16) -> (usize, usize) {
        let i = usize::from(c.wrapping_sub(RAM)) & (self.pages.len() * PAGE - 1);
        (i / PAGE, i % PAGE)
    }

    pub(crate) fn get(&self, c: u16) -> Option<&Abs> {
        let (p, i) = self.split(c);
        self.pages[p].as_ref()?[i].as_ref()
    }

    pub(crate) fn contains_key(&self, c: u16) -> bool {
        self.get(c).is_some()
    }

    pub(crate) fn insert(&mut self, c: u16, v: Abs) {
        let (p, i) = self.split(c);
        if Rc::get_mut(&mut self.pages).is_none() {
            self.pages = self.pages.iter().cloned().collect();
        }
        let pages = Rc::get_mut(&mut self.pages).expect("a unique copy");
        let page = pages[p].get_or_insert_with(|| Rc::new(std::array::from_fn(|_| None)));
        if page[i].as_ref() != Some(&v) {
            Rc::make_mut(page)[i] = Some(v);
        }
    }

    pub(crate) fn merge(&self, o: &Ram, f: impl Fn(&Abs, &Abs) -> Abs) -> Ram {
        if Rc::ptr_eq(&self.pages, &o.pages) {
            return self.clone();
        }
        let pages: Rc<[Option<Rc<Page>>]> = (0..self.pages.len())
            .map(
                |p| match (&self.pages[p], o.pages.get(p).unwrap_or(&None)) {
                    (None, None) => None,
                    (Some(a), Some(b)) if Rc::ptr_eq(a, b) => Some(a.clone()),
                    (a, b) => {
                        let page: Page = std::array::from_fn(|i| {
                            let x = a.as_ref().and_then(|a| a[i].as_ref());
                            let y = b.as_ref().and_then(|b| b[i].as_ref());
                            match (x, y) {
                                (None, None) => None,
                                (Some(x), Some(y)) => Some(f(x, y)),
                                _ => Some(Abs::T),
                            }
                        });
                        Some(Rc::new(page))
                    }
                },
            )
            .collect();
        Ram { pages }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn copy_on_write() {
        let mut a = Ram::default();
        a.insert(0xC010, Abs::K(1));
        let b = a.clone();
        a.insert(0xC011, Abs::K(2));
        assert_eq!(b.get(0xC011), None);
        assert_eq!(a.get(0xC010), Some(&Abs::K(1)));
        let m = a.merge(&b, Abs::widen);
        assert_eq!(m.get(0xC011), Some(&Abs::T));
        assert_eq!(m.get(0xC010), Some(&Abs::K(1)));
        assert_ne!(a, b);
    }
}
