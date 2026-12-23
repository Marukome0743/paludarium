//! What the sockets' buffers take of the session's memory limit
//! (`limits.memory`), as a cgroup counts them on Linux
//! (`mem_cgroup_sk_charge`, and `GFP_KERNEL_ACCOUNT` for `AF_UNIX`): the
//! bytes a socket holds count from when they are queued until they are read
//! or dropped, with what Linux's buffers take besides.
//!
//! A send that does not fit ends its process with `SIGKILL`, as a page that
//! does not fit does, and Linux's OOM killer. What no running process sent
//! (a timer's, the kernel's own answers) is dropped, as for a full buffer,
//! and what the host has for a connection waits there.

use std::cell::Cell;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, PoisonError, Weak};

use paludarium_host::net::{Memory, Stream};
use paludarium_mmu::MemoryMeter;
use paludarium_types::{Errno, PAGE_SIZE};

/// What connections to the host may hold past the limit, together, so that a
/// reader who waits for one goes on at the limit too.
const ALLOWANCE: usize = 1024 * 1024;

/// A session's memory limit, as its sockets count against it.
pub(crate) struct SocketMemory {
    meter: Arc<MemoryMeter>,
    lent: AtomicUsize,
    /// The connections whose bytes wait at the host for memory.
    starved: Mutex<Vec<Weak<Stream>>>,
    any_starved: AtomicBool,
    /// Memory was given back, or repaid, since they last tried.
    freed: AtomicBool,
}
impl SocketMemory {
    pub(crate) fn new(meter: Arc<MemoryMeter>) -> Self {
        Self {
            meter,
            lent: AtomicUsize::new(0),
            starved: Mutex::default(),
            any_starved: AtomicBool::new(false),
            freed: AtomicBool::new(false),
        }
    }
    /// Counts `bytes` until the guard goes; `None` where they do not fit.
    pub(crate) fn hold(self: &Arc<Self>, bytes: usize) -> Option<HeldBytes> {
        self.take(bytes).then(|| HeldBytes {
            memory: Some(Arc::clone(self)),
            bytes,
        })
    }
    /// Has the connections whose bytes wait for memory try again, if some
    /// was given back since they last did, or the limit has room for a page,
    /// the least one takes, as after the guest unmaps some. Every checkpoint and wait of the
    /// session's threads does this, a wait within 10 ms, whichever thread,
    /// the host's too, gave it back. Called with no lock held.
    pub(crate) fn relieve(&self) {
        if !self.any_starved.load(Ordering::SeqCst) {
            return;
        }
        let room = self.meter.max().saturating_sub(self.meter.used());
        if !self.freed.swap(false, Ordering::SeqCst) && room < PAGE_SIZE {
            return;
        }
        let starved = {
            let mut starved = self.starved.lock().unwrap_or_else(PoisonError::into_inner);
            self.any_starved.store(false, Ordering::SeqCst);
            std::mem::take(&mut *starved)
        };
        for stream in starved.iter().filter_map(Weak::upgrade) {
            stream.relieve();
        }
    }
    /// Memory was given back or repaid, which may do for one that waits.
    /// Its giver may hold any lock, so [`Self::relieve`] is left to others.
    fn freed(&self) {
        if self.any_starved.load(Ordering::SeqCst) {
            self.freed.store(true, Ordering::SeqCst);
        }
    }
}
impl Memory for SocketMemory {
    fn take(&self, bytes: usize) -> bool {
        self.meter.take(bytes as u64)
    }
    fn take_past(&self, bytes: usize) {
        self.meter.take_past(bytes as u64);
    }
    fn give(&self, bytes: usize) {
        self.meter.give(bytes as u64);
        self.freed();
    }
    fn lend(&self, bytes: usize) -> bool {
        self.lent
            .try_update(Ordering::SeqCst, Ordering::SeqCst, |lent| {
                lent.checked_add(bytes).filter(|&lent| lent <= ALLOWANCE)
            })
            .is_ok()
    }
    fn repay(&self, bytes: usize) {
        self.lent.fetch_sub(bytes, Ordering::SeqCst);
        self.freed();
    }
    fn starved(&self, stream: Weak<Stream>) {
        let mut starved = self.starved.lock().unwrap_or_else(PoisonError::into_inner);
        starved.retain(|known| known.strong_count() > 0);
        if !starved.iter().any(|known| known.ptr_eq(&stream)) {
            starved.push(stream);
        }
        self.any_starved.store(true, Ordering::SeqCst);
    }
}

/// Bytes a queue holds, which count against the limit until they go with it.
/// A copy, as a peek takes, counts nothing; nor does one without a limit.
#[derive(Default)]
pub(crate) struct HeldBytes {
    memory: Option<Arc<SocketMemory>>,
    bytes: usize,
}
impl HeldBytes {
    /// Counts `bytes` from now on, of the more it did.
    pub(crate) fn shrink(&mut self, bytes: usize) {
        if let Some(memory) = &self.memory
            && bytes < self.bytes
        {
            memory.give(self.bytes - bytes);
            self.bytes = bytes;
        }
    }
}
impl Clone for HeldBytes {
    fn clone(&self) -> Self {
        Self::default()
    }
}
impl std::fmt::Debug for HeldBytes {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.memory.as_ref().map(|_| self.bytes).fmt(f)
    }
}
impl Drop for HeldBytes {
    fn drop(&mut self) {
        if let Some(memory) = &self.memory {
            memory.give(self.bytes);
        }
    }
}

thread_local! {
    /// The call this thread runs sent what did not fit.
    static OVER: Cell<bool> = const { Cell::new(false) };
    /// What this thread does now is no send of the running process.
    static NOBODYS: Cell<bool> = const { Cell::new(false) };
}
/// The running process sent what did not fit: it ends before it runs again
/// ([`take_over`]). `ENOMEM`, for the call to give up with.
pub(crate) fn over() -> Errno {
    if !NOBODYS.get() {
        OVER.set(true);
    }
    Errno::ENOMEM
}
/// Whether the call this thread ran sent what did not fit.
pub(crate) fn take_over() -> bool {
    OVER.replace(false)
}
/// Whether it did, which stays to be taken ([`take_over`]): the call waits
/// for nothing more.
pub(crate) fn is_over() -> bool {
    OVER.get()
}
/// Runs `f`, which sends for no running process: what a timer sends, or a
/// neighbour that answers lets go.
pub(crate) fn for_nobody<R>(f: impl FnOnce() -> R) -> R {
    struct Restore(bool);
    impl Drop for Restore {
        fn drop(&mut self) {
            NOBODYS.set(self.0);
        }
    }
    let _restore = Restore(NOBODYS.replace(true));
    f()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicU64;

    struct Kicks(AtomicU64);
    impl paludarium_host::net::Driver for Kicks {
        fn kick(&self) {
            self.0.fetch_add(1, Ordering::SeqCst);
        }
    }
    /// A stream with something to come that found no memory for it.
    fn starved(memory: &Arc<SocketMemory>) -> (Arc<Stream>, Arc<Kicks>) {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        stream.set_memory(Arc::clone(memory) as Arc<dyn Memory>);
        stream.connected(None);
        let kicks = Arc::new(Kicks(AtomicU64::new(0)));
        stream.set_driver(Arc::clone(&kicks) as Arc<dyn paludarium_host::net::Driver>);
        assert_eq!(stream.receive(b"x"), 0);
        (stream, kicks)
    }

    #[test]
    fn what_was_lent_and_is_repaid_relieves_one_that_waits() {
        let memory = Arc::new(SocketMemory::new(Arc::new(MemoryMeter::new(0))));
        assert!(memory.lend(ALLOWANCE));
        let (_stream, kicks) = starved(&memory);
        let kicked = || kicks.0.swap(0, Ordering::SeqCst);
        memory.relieve();
        assert_eq!(kicked(), 0);
        // The limit itself has no room yet.
        memory.repay(ALLOWANCE);
        assert_eq!(kicked(), 0);
        memory.relieve();
        assert_eq!(kicked(), 1);
        memory.relieve();
        assert_eq!(kicked(), 0);
    }
    #[test]
    fn pages_the_guest_gives_back_relieve_one_that_waits() {
        let meter = Arc::new(MemoryMeter::new(8192));
        let memory = Arc::new(SocketMemory::new(Arc::clone(&meter)));
        assert!(meter.take(8192));
        let (_stream, kicks) = starved(&memory);
        memory.relieve();
        assert_eq!(kicks.0.load(Ordering::SeqCst), 0);
        // As `munmap` does.
        meter.give(4096);
        memory.relieve();
        assert_eq!(kicks.0.load(Ordering::SeqCst), 1);
        memory.relieve();
        assert_eq!(kicks.0.load(Ordering::SeqCst), 1);
    }
    #[test]
    fn a_stream_that_went_is_not_kept_to_be_relieved() {
        let memory = Arc::new(SocketMemory::new(Arc::new(MemoryMeter::new(0))));
        for _ in 0..3 {
            drop(starved(&memory));
        }
        let (_stream, _kicks) = starved(&memory);
        assert_eq!(memory.starved.lock().unwrap().len(), 1);
    }
}
