//! The one place that decides how many worker threads a stage may use.
//!
//! The `jobs` setting is resolved once by [`set_jobs`]; every parallel stage
//! of a build (analysis, emit, prediction, hashing, the compile) reads it
//! through [`jobs`] instead of asking the machine for its CPU count, so
//! `-j 2` bounds all of them, and many builds side by side stay inside a
//! task limit. A thread that cannot start is not an error: the workers that
//! did start, or the calling thread, do the work.

use std::sync::atomic::{AtomicUsize, Ordering};

static JOBS: AtomicUsize = AtomicUsize::new(0);

/// The CPU count, 1 when unknown.
fn cpus() -> usize {
    std::thread::available_parallelism().map_or(1, std::num::NonZero::get)
}

/// Fixes the worker count for this process: `jobs`, or one per CPU for 0.
pub fn set_jobs(jobs: u32) {
    JOBS.store(
        usize::try_from(jobs).unwrap_or(usize::MAX),
        Ordering::Relaxed,
    );
}

/// The worker count for a stage: what [`set_jobs`] set, else one per CPU.
pub fn jobs() -> usize {
    match JOBS.load(Ordering::Relaxed) {
        0 => cpus(),
        n => n,
    }
}

/// Runs `f` on the calling thread and on up to `n - 1` more scoped threads
/// (fewer when the system refuses to start them), and gives what each
/// returned. `f` must pull its work from shared state, so any number of
/// copies finishes the job.
pub fn run<R: Send>(n: usize, f: impl Fn() -> R + Sync) -> Vec<R> {
    let f = &f;
    std::thread::scope(|s| {
        let mut started = Vec::new();
        for _ in 1..n.max(1) {
            match std::thread::Builder::new().spawn_scoped(s, f) {
                Ok(h) => started.push(h),
                Err(_) => break,
            }
        }
        let mut out = vec![f()];
        for h in started {
            out.push(h.join().unwrap_or_else(|e| std::panic::resume_unwind(e)));
        }
        out
    })
}

/// `f` of every item of `items`, in order, on up to `n` threads.
pub fn parallel_with<T: Sync, R: Send>(
    n: usize,
    items: &[T],
    f: impl Fn(&T) -> R + Sync,
) -> Vec<R> {
    let n = n.min(items.len());
    if n <= 1 {
        return items.iter().map(f).collect();
    }
    let next = AtomicUsize::new(0);
    let mut out: Vec<(usize, R)> = run(n, || {
        let mut mine = Vec::new();
        loop {
            let i = next.fetch_add(1, Ordering::Relaxed);
            let Some(item) = items.get(i) else { break };
            mine.push((i, f(item)));
        }
        mine
    })
    .into_iter()
    .flatten()
    .collect();
    out.sort_unstable_by_key(|r| r.0);
    out.into_iter().map(|r| r.1).collect()
}

/// [`parallel_with`] on [`jobs`] threads.
pub fn parallel<T: Sync, R: Send>(items: &[T], f: impl Fn(&T) -> R + Sync) -> Vec<R> {
    parallel_with(jobs(), items, f)
}

/// What the workers of [`ordered_with`] share.
struct Line<R> {
    /// The next item to start.
    next: usize,
    /// How many results the caller has taken.
    taken: usize,
    /// Finished results not yet taken, by item.
    ready: std::collections::BTreeMap<usize, R>,
    failed: bool,
}

struct Unwind<'a, R>(&'a std::sync::Mutex<Line<R>>, &'a std::sync::Condvar);

impl<R> Drop for Unwind<'_, R> {
    fn drop(&mut self) {
        if std::thread::panicking() {
            self.0
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .failed = true;
            self.1.notify_all();
        }
    }
}

/// Gives `take` the result of `f` for every item of `items`, in order, on
/// the calling thread, while up to `n` worker threads compute them. A
/// worker starts an item only while fewer than `ahead` (at least `n`)
/// items are started and not yet taken, so at most `ahead` results plus
/// the one `take` has are held at once, whatever the speed of `take`.
pub fn ordered_with<T: Sync, R: Send>(
    n: usize,
    items: &[T],
    ahead: usize,
    f: impl Fn(&T) -> R + Sync,
    mut take: impl FnMut(R),
) {
    use std::sync::{Condvar, Mutex, PoisonError};
    let n = n.min(items.len());
    if n <= 1 {
        for item in items {
            take(f(item));
        }
        return;
    }
    let ahead = ahead.max(n);
    let line = Mutex::new(Line {
        next: 0,
        taken: 0,
        ready: std::collections::BTreeMap::new(),
        failed: false,
    });
    let moved = Condvar::new();
    let lock = || line.lock().unwrap_or_else(PoisonError::into_inner);
    let (line, moved, f) = (&line, &moved, &f);
    std::thread::scope(|s| {
        let _consumer_unwind = Unwind(line, moved);
        let work = move || {
            let _unwind = Unwind(line, moved);
            loop {
                let i = {
                    let mut l = line.lock().unwrap_or_else(PoisonError::into_inner);
                    while !l.failed && l.next < items.len() && l.next >= l.taken + ahead {
                        l = moved.wait(l).unwrap_or_else(PoisonError::into_inner);
                    }
                    if l.failed || l.next >= items.len() {
                        return;
                    }
                    l.next += 1;
                    l.next - 1
                };
                let r = f(&items[i]);
                line.lock()
                    .unwrap_or_else(PoisonError::into_inner)
                    .ready
                    .insert(i, r);
                moved.notify_all();
            }
        };
        let mut started = 0;
        for _ in 0..n {
            if std::thread::Builder::new().spawn_scoped(s, work).is_ok() {
                started += 1;
            }
        }
        if started == 0 {
            // No thread would start: the caller does the work.
            let mut l = lock();
            l.failed = true;
            let from = l.next;
            drop(l);
            for item in &items[from..] {
                take(f(item));
            }
            return;
        }
        for i in 0..items.len() {
            let r = {
                let mut l = lock();
                loop {
                    if let Some(r) = l.ready.remove(&i) {
                        break Some(r);
                    }
                    if l.failed {
                        break None;
                    }
                    l = moved.wait(l).unwrap_or_else(PoisonError::into_inner);
                }
                .inspect(|_| l.taken = i + 1)
            };
            let Some(r) = r else { return };
            moved.notify_all();
            take(r);
        }
    });
}

/// [`ordered_with`] on [`jobs`] threads.
pub fn ordered<T: Sync, R: Send>(
    items: &[T],
    ahead: usize,
    f: impl Fn(&T) -> R + Sync,
    take: impl FnMut(R),
) {
    ordered_with(jobs(), items, ahead, f, take);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;
    use std::sync::Mutex;

    fn threads_used(n: usize) -> (Vec<u64>, usize) {
        let ids = Mutex::new(HashSet::new());
        let items: Vec<u64> = (0..200).collect();
        let out = parallel_with(n, &items, |&x| {
            ids.lock()
                .expect("lock")
                .insert(std::thread::current().id());
            std::thread::sleep(std::time::Duration::from_micros(200));
            x * 3
        });
        (out, ids.into_inner().expect("lock").len())
    }

    #[test]
    fn same_output_for_any_worker_count() {
        let (one, _) = threads_used(1);
        let (eight, _) = threads_used(8);
        assert_eq!(one, eight);
        assert_eq!(one[199], 597);
    }

    #[test]
    fn never_more_threads_than_asked() {
        assert_eq!(threads_used(1).1, 1);
        assert!(threads_used(2).1 <= 2);
        assert!(threads_used(3).1 <= 3);
    }

    #[test]
    fn run_gives_one_result_per_started_worker() {
        let r = run(4, || 7);
        assert!(!r.is_empty() && r.len() <= 4);
        assert_eq!(run(0, || 1).len(), 1);
    }

    #[test]
    fn ordered_takes_in_order_and_holds_at_most_ahead() {
        use std::sync::atomic::AtomicIsize;
        for n in [1, 2, 4, 8] {
            let items: Vec<u64> = (0..300).collect();
            // Started and not yet taken.
            let open = AtomicIsize::new(0);
            let most = AtomicIsize::new(0);
            let mut got = Vec::new();
            ordered_with(
                n,
                &items,
                6,
                |&x| {
                    let o = open.fetch_add(1, Ordering::SeqCst) + 1;
                    most.fetch_max(o, Ordering::SeqCst);
                    std::thread::sleep(std::time::Duration::from_micros(50 + (x % 7) * 30));
                    x * 3
                },
                |r| {
                    open.fetch_sub(1, Ordering::SeqCst);
                    std::thread::sleep(std::time::Duration::from_micros(20));
                    got.push(r);
                },
            );
            assert_eq!(got, items.iter().map(|x| x * 3).collect::<Vec<_>>());
            // The one `take` holds plus `ahead` started after it.
            assert!(
                most.load(Ordering::SeqCst) <= 6.max(n as isize) + 1,
                "n {n}"
            );
        }
    }

    #[test]
    fn ordered_passes_a_consumer_panic_on() {
        let (done, complete) = std::sync::mpsc::channel();
        std::thread::spawn(move || {
            let result = std::panic::catch_unwind(|| {
                ordered_with(2, &[0, 1, 2, 3], 2, |&n| n, |_| panic!("consumer"));
            });
            done.send(result).expect("send panic result");
        });
        let payload = complete
            .recv_timeout(std::time::Duration::from_secs(5))
            .expect("scoped workers must stop when the consumer panics")
            .expect_err("consumer panic must propagate");
        assert_eq!(payload.downcast_ref::<&str>(), Some(&"consumer"));
    }

    #[test]
    fn ordered_passes_a_worker_panic_on() {
        let items: Vec<u32> = (0..50).collect();
        let r = std::panic::catch_unwind(|| {
            ordered_with(4, &items, 4, |&x| assert!(x != 20, "boom"), |()| {});
        });
        assert!(r.is_err());
    }

    #[test]
    fn jobs_follows_the_setting() {
        set_jobs(3);
        assert_eq!(jobs(), 3);
        set_jobs(0);
        assert!(jobs() >= 1);
    }
}
