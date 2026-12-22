use std::rc::Rc;

use crate::state::RAM;
use crate::val::Abs;

const PAGE: usize = 128;
const PAGES: usize = 0x2000 / PAGE;

type Page = [Option<Abs>; PAGE];

#[derive(Clone, Debug)]
pub(crate) struct Ram {
    pages: Rc<[Option<Rc<Page>>; PAGES]>,
}

impl Default for Ram {
    fn default() -> Ram {
        Ram {
            pages: Rc::new(std::array::from_fn(|_| None)),
        }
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

fn split(c: u16) -> (usize, usize) {
    let i = usize::from(c.wrapping_sub(RAM) & 0x1FFF);
    (i / PAGE, i % PAGE)
}

impl Ram {
    pub(crate) fn get(&self, c: u16) -> Option<&Abs> {
        let (p, i) = split(c);
        self.pages[p].as_ref()?[i].as_ref()
    }

    pub(crate) fn contains_key(&self, c: u16) -> bool {
        self.get(c).is_some()
    }

    pub(crate) fn insert(&mut self, c: u16, v: Abs) {
        let (p, i) = split(c);
        let pages = Rc::make_mut(&mut self.pages);
        let page = pages[p].get_or_insert_with(|| Rc::new(std::array::from_fn(|_| None)));
        if page[i].as_ref() != Some(&v) {
            Rc::make_mut(page)[i] = Some(v);
        }
    }

    pub(crate) fn merge(&self, o: &Ram, f: impl Fn(&Abs, &Abs) -> Abs) -> Ram {
        if Rc::ptr_eq(&self.pages, &o.pages) {
            return self.clone();
        }
        let pages: [Option<Rc<Page>>; PAGES] =
            std::array::from_fn(|p| match (&self.pages[p], &o.pages[p]) {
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
            });
        Ram {
            pages: Rc::new(pages),
        }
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
