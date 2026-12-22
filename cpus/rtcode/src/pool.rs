pub const POOL_MAX: usize = 64 << 10;
const POOL_MIN: usize = 16;
const CLASSES: usize = (POOL_MAX / POOL_MIN).trailing_zeros() as usize + 1;
const SLAB: usize = 256 << 10;

struct Pool {
    free: usize,
    next: usize,
    end: usize,
}

static POOLS: [std::sync::Mutex<Pool>; CLASSES] = [const {
    std::sync::Mutex::new(Pool {
        free: 0,
        next: 0,
        end: 0,
    })
}; CLASSES];

fn class_of(l: std::alloc::Layout) -> Option<usize> {
    if l.size() > POOL_MAX || l.align() > POOL_MIN {
        return None;
    }
    let size = l.size().max(POOL_MIN).next_power_of_two();
    Some((size / POOL_MIN).trailing_zeros() as usize)
}

fn pool_alloc(class: usize) -> *mut u8 {
    let size = POOL_MIN << class;
    let mut p = POOLS[class]
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if p.free != 0 {
        let b = p.free;
        p.free = unsafe { *(b as *const usize) };
        return b as *mut u8;
    }
    if p.end - p.next < size {
        let slab = SLAB.max(size);
        let s = unsafe {
            std::alloc::GlobalAlloc::alloc(
                &std::alloc::System,
                std::alloc::Layout::from_size_align_unchecked(slab, POOL_MIN),
            )
        };
        if s.is_null() {
            return s;
        }
        p.next = s as usize;
        p.end = s as usize + slab;
    }
    let b = p.next;
    p.next += size;
    b as *mut u8
}

fn pool_free(class: usize, b: *mut u8) {
    let mut p = POOLS[class]
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    unsafe { *(b as *mut usize) = p.free };
    p.free = b as usize;
}

use std::alloc::{GlobalAlloc, Layout, System};
pub(crate) struct Pooled;
unsafe impl GlobalAlloc for Pooled {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        match class_of(l) {
            Some(c) => pool_alloc(c),
            None => unsafe { System.alloc(l) },
        }
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        match class_of(l) {
            Some(c) => pool_free(c, p),
            None => unsafe { System.dealloc(p, l) },
        }
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        let nl = unsafe { std::alloc::Layout::from_size_align_unchecked(n, l.align()) };
        match (class_of(l), class_of(nl)) {
            (Some(a), Some(b)) if a == b => p,
            (None, None) => unsafe { std::alloc::System.realloc(p, l, n) },
            _ => {
                let q = unsafe { self.alloc(nl) };
                if !q.is_null() {
                    unsafe {
                        std::ptr::copy_nonoverlapping(p, q, l.size().min(n));
                        self.dealloc(p, l);
                    }
                }
                q
            }
        }
    }
}

#[cfg(not(test))]
pub(crate) mod accounting {
    use super::*;
    use std::sync::atomic::{AtomicBool, AtomicU64, Ordering::Relaxed};
    static ACTIVE: AtomicBool = AtomicBool::new(false);
    static ALLOCS: AtomicU64 = AtomicU64::new(0);
    static BYTES: AtomicU64 = AtomicU64::new(0);

    pub(crate) fn enable() {
        ACTIVE.store(true, Relaxed);
    }

    struct Counting;
    #[global_allocator]
    static ALLOCATOR: Counting = Counting;

    fn count(size: usize) {
        if ACTIVE.load(Relaxed) {
            ALLOCS.fetch_add(1, Relaxed);
            BYTES.fetch_add(size as u64, Relaxed);
        }
    }

    unsafe impl GlobalAlloc for Counting {
        unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
            count(layout.size());
            unsafe { Pooled.alloc(layout) }
        }
        unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
            count(layout.size());
            unsafe { Pooled.alloc_zeroed(layout) }
        }
        unsafe fn realloc(&self, p: *mut u8, layout: Layout, size: usize) -> *mut u8 {
            count(size);
            unsafe { Pooled.realloc(p, layout, size) }
        }
        unsafe fn dealloc(&self, p: *mut u8, layout: Layout) {
            unsafe { Pooled.dealloc(p, layout) }
        }
    }

    pub(crate) fn counts() -> (u64, u64) {
        (ALLOCS.load(Relaxed), BYTES.load(Relaxed))
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn the_pooled_allocator_reuses_blocks_and_keeps_contents() {
        use std::alloc::{GlobalAlloc, Layout};
        let a = Pooled;
        for size in [1usize, 15, 16, 17, 100, 4096, 5000, POOL_MAX, POOL_MAX + 1] {
            let l = Layout::from_size_align(size, 8).expect("layout");
            unsafe {
                let p = a.alloc(l);
                assert!(!p.is_null() && (p as usize).is_multiple_of(8), "{size}");
                std::ptr::write_bytes(p, 0xa5, size);
                if size <= POOL_MAX {
                    a.dealloc(p, l);
                    let q = a.alloc(l);
                    assert_eq!(p, q, "{size}: a freed block is reused");
                    a.dealloc(q, l);
                } else {
                    a.dealloc(p, l);
                }
            }
        }
        unsafe {
            let l = Layout::from_size_align(24, 8).expect("layout");
            let p = a.alloc(l);
            for i in 0..24 {
                *p.add(i) = i as u8;
            }
            let q = a.realloc(p, l, 30);
            let r = a.realloc(q, Layout::from_size_align(30, 8).expect("layout"), 200);
            for i in 0..24 {
                assert_eq!(*r.add(i), i as u8);
            }
            let big = a.realloc(
                r,
                Layout::from_size_align(200, 8).expect("layout"),
                POOL_MAX * 2,
            );
            for i in 0..24 {
                assert_eq!(*big.add(i), i as u8);
            }
            a.dealloc(
                big,
                Layout::from_size_align(POOL_MAX * 2, 8).expect("layout"),
            );
        }
    }
}
