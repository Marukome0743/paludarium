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
}
impl SocketMemory {
    pub(crate) fn new(meter: Arc<MemoryMeter>) -> Self {
        Self {
            meter,
            lent: AtomicUsize::new(0),
            starved: Mutex::default(),
            any_starved: AtomicBool::new(false),
        }
    }
    /// Counts `bytes` until the guard goes; `None` where they do not fit.
    pub(crate) fn hold(self: &Arc<Self>, bytes: usize) -> Option<HeldBytes> {
        self.take(bytes).then(|| HeldBytes {
            memory: Some(Arc::clone(self)),
            bytes,
        })
    }
    /// Has the connections whose bytes wait for memory try again, if there
    /// may be some. Called with no lock held.
    pub(crate) fn relieve(&self) {
        // A stream takes a page at least.
        let room = || self.meter.max().saturating_sub(self.meter.used());
        if !self.any_starved.load(Ordering::SeqCst) || room() < PAGE_SIZE {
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
    }
    fn starved(&self, stream: Weak<Stream>) {
        let mut starved = self.starved.lock().unwrap_or_else(PoisonError::into_inner);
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
