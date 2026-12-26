//! The extended attributes of the kernel's own files that keep some: the
//! nodes of `/dev`, `/sys` and its files, and what pidfs keeps of a task.
//! Linux limits neither how many one has nor how large they are together, so
//! what they take counts against the session's memory limit
//! (`limits.memory`): a value that does not fit ends its process, as a page
//! that does not fit does.
use crate::socket_memory::{HeldBytes, SocketMemory};
use paludarium_host::Xattrs;
use paludarium_types::Errno;
use std::cell::RefCell;
use std::collections::BTreeMap;
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

/// The memory limit, once there is one.
pub(crate) type Limit = OnceLock<Arc<SocketMemory>>;

/// What one attribute takes besides its name and its value.
const OVERHEAD: usize = 128;
/// What the attribute `name` of a value of `size` bytes takes.
fn cost(name: &[u8], size: usize) -> usize {
    OVERHEAD + name.len() + size
}

/// The attributes of one file.
#[derive(Debug, Default)]
pub(crate) struct KeptXattrs {
    map: Xattrs,
    held: HeldBytes,
}
thread_local! {
    /// What counts the attributes the `f` of [`KeptXattrs::with`] running
    /// now changes.
    static COUNTING: RefCell<Option<(Arc<SocketMemory>, HeldBytes)>> = const { RefCell::new(None) };
}
impl KeptXattrs {
    /// Runs `f` on them, which changes them by [`insert`] and [`remove`].
    pub(crate) fn with(&mut self, limit: &Limit, f: &mut dyn FnMut(&mut Xattrs)) {
        let Some(memory) = limit.get() else {
            return f(&mut self.map);
        };
        let counting = (Arc::clone(memory), std::mem::take(&mut self.held));
        let outer = COUNTING.replace(Some(counting));
        f(&mut self.map);
        if let Some((_, held)) = COUNTING.replace(outer) {
            self.held = held;
        }
    }
}
/// Puts the attribute `name` of `value` in `map`, one a `with_xattrs` runs
/// on. `ENOMEM`, and the process ends, where the memory limit has no room for
/// it.
pub(crate) fn insert(map: &mut Xattrs, name: &[u8], value: &[u8]) -> Result<(), Errno> {
    let old = map.get(name).map_or(0, |old| cost(name, old.len()));
    let new = cost(name, value.len());
    COUNTING.with_borrow_mut(|counting| match counting {
        Some((memory, held)) => held.resize(memory, old, new),
        None => Ok(()),
    })?;
    map.insert(name.to_vec(), value.to_vec());
    Ok(())
}
/// Takes the attribute `name` out of `map`, one a `with_xattrs` runs on:
/// whether it was there.
pub(crate) fn remove(map: &mut Xattrs, name: &[u8]) -> bool {
    let Some(old) = map.remove(name) else {
        return false;
    };
    COUNTING.with_borrow_mut(|counting| {
        if let Some((memory, held)) = counting {
            let _ = held.resize(memory, cost(name, old.len()), 0);
        }
    });
    true
}

/// The attributes of the files of one file system, by what tells one file
/// from another.
#[derive(Debug)]
pub(crate) struct KeptBy<K> {
    files: Mutex<BTreeMap<K, KeptXattrs>>,
    pub(crate) limit: Limit,
}
impl<K> Default for KeptBy<K> {
    fn default() -> Self {
        Self {
            files: Mutex::default(),
            limit: Limit::new(),
        }
    }
}
impl<K: Ord> KeptBy<K> {
    /// Runs `f` on those of the file `key`.
    pub(crate) fn with(&self, key: K, f: &mut dyn FnMut(&mut Xattrs)) {
        let mut files = self.files.lock().unwrap_or_else(PoisonError::into_inner);
        let mut kept = files.remove(&key).unwrap_or_default();
        kept.with(&self.limit, f);
        if !kept.map.is_empty() {
            files.insert(key, kept);
        }
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;
    use paludarium_mmu::MemoryMeter;

    /// What fits is counted until it goes; what does not ends the process
    /// and leaves what was there.
    #[test]
    fn attributes_count_against_the_memory_limit() {
        let meter = Arc::new(MemoryMeter::new(1000));
        let kept = KeptBy::default();
        assert!(
            kept.limit
                .set(Arc::new(SocketMemory::new(Arc::clone(&meter))))
                .is_ok()
        );
        let set = |file: u8, size: usize| {
            let mut result = Ok(());
            kept.with(file, &mut |map| {
                result = insert(map, b"trusted.a", &vec![7; size]);
            });
            result
        };
        let free = || {
            (0..=1000).rev().find(|&n| {
                let fits = meter.take(n);
                if fits {
                    meter.give(n);
                }
                fits
            })
        };
        let of = |size: usize| Some(1000 - (OVERHEAD + 9 + size) as u64);
        assert_eq!(set(1, 500), Ok(()));
        assert_eq!(free(), of(500));
        assert_eq!(set(1, 700), Ok(()));
        assert_eq!(free(), of(700));
        assert_eq!(set(1, 100), Ok(()));
        assert_eq!(free(), of(100));
        assert!(!crate::socket_memory::take_over());
        assert_eq!(set(2, 900), Err(Errno::ENOMEM));
        assert!(crate::socket_memory::take_over());
        assert_eq!(set(1, 900), Err(Errno::ENOMEM));
        assert!(crate::socket_memory::take_over());
        kept.with(1, &mut |map| assert_eq!(map[&b"trusted.a"[..]].len(), 100));
        assert_eq!(free(), of(100));
        kept.with(1, &mut |map| {
            assert!(remove(map, b"trusted.a"));
            assert!(!remove(map, b"trusted.a"));
        });
        assert_eq!(free(), Some(1000));
        assert!(kept.files.lock().unwrap().is_empty());
        assert_eq!(set(1, 500), Ok(()));
        drop(kept);
        assert_eq!(meter.take(1000), true);
    }
}
