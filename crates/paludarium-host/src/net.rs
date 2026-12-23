//! Outbound TCP streams and name lookups that a host drives for the guest.
//!
//! The kernel never waits on the host network. It reads, writes and polls
//! a [`Stream`], whose buffers a host driver fills and drains on its own
//! (threads natively, the JavaScript event loop in WebAssembly), and asks a
//! [`Lookup`] whether its answer has come. Both call the kernel's waker
//! whenever the driver changes them.
use core::net::{IpAddr, SocketAddr};
use paludarium_types::Errno;
use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError, Weak};

/// The most bytes a stream holds in each direction before reads wait for
/// the guest (receiving) or writes wait for the host (sending), unless the
/// kernel sets other limits ([`Stream::set_limits`]).
pub const BUFFER: usize = 256 * 1024;

/// `ENETUNREACH`: what a host without a network answers.
pub const UNREACHABLE: Errno = Errno(101);

/// What the kernel asks of the driver of a [`Stream`].
pub trait Driver: Send + Sync {
    /// The kernel changed the stream: bytes to send, room to receive, a
    /// shutdown or the close.
    fn kick(&self);
    /// `TCP_NODELAY` turned on or off.
    fn set_nodelay(&self, _on: bool) {}
}

/// The bytes in a page, whole ones of which a stream's bytes count as.
const PAGE: usize = 4096;
/// The most bytes a stream takes from the host at a time.
const PIECE: usize = 64 * 1024;

/// What limits the memory the streams of a session hold together
/// ([`Stream::set_memory`]).
pub trait Memory: Send + Sync {
    /// Counts `bytes` more, unless they do not fit; whether they did.
    fn take(&self, bytes: usize) -> bool;
    /// Counts `bytes` more, past the limit if need be.
    fn take_past(&self, bytes: usize);
    /// Counts `bytes` no more.
    fn give(&self, bytes: usize);
    /// Lends `bytes` past the limit, out of a small allowance all streams
    /// share; whether it had them.
    fn lend(&self, bytes: usize) -> bool;
    /// `bytes` lent are given back.
    fn repay(&self, bytes: usize);
    /// `stream` could not take what came for it: its driver is to be
    /// kicked ([`Stream::relieve`]) once memory is given back or repaid.
    /// What was before this call is the caller's to find: it tries again.
    fn starved(&self, stream: Weak<Stream>);
}

/// Where a stream's connection stands.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Phase {
    Connecting,
    Open,
    /// The connection could not be made, or broke, with this error.
    Failed(Errno),
}

/// What a driver changed in a [`Stream`], as its waker is told.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Event {
    /// The connection opened.
    Connected,
    /// The connection could not be made, or broke.
    Failed,
    /// Bytes arrived.
    Received,
    /// Bytes arrived, the first of them at this time on the host's
    /// monotonic clock, before the emulator took them in
    /// ([`Stream::receive_arrived`]).
    ReceivedAt(u64),
    /// The peer ended its side.
    Ended,
    /// Queued bytes left for the host, freeing room.
    Sent,
}

/// What [`Stream::readiness`] finds: what a read or write would do now and
/// how often bytes have arrived and left, for edge-triggered waits.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Readiness {
    /// A read would not wait: bytes, the end of input or an error.
    pub readable: bool,
    /// A write would not wait: room, or an error.
    pub writable: bool,
    /// The peer has ended its side, or the connection failed.
    pub read_closed: bool,
    /// The guest has shut its sending down or closed the stream.
    pub write_closed: bool,
    /// The connection failed.
    pub failed: bool,
    pub arrivals: u64,
    pub departures: u64,
}

struct State {
    phase: Phase,
    local: Option<SocketAddr>,
    received: VecDeque<u8>,
    received_end: bool,
    sending: VecDeque<u8>,
    /// How many bytes were ever queued to send.
    queued_in_all: u64,
    /// The most bytes `received` and `sending` hold.
    receive_limit: usize,
    send_limit: usize,
    /// The window the sender last heard of ([`Stream::advertise`]), the
    /// bytes received when it heard it, and all the bytes received.
    told: usize,
    told_at: u64,
    came: u64,
    /// The receive window's scale, and the size of the segments that come.
    scale: u8,
    segment: usize,
    /// `tcp_shrink_window` of the connection's network namespace.
    shrink: Option<Arc<AtomicBool>>,
    send_shut: bool,
    closed: bool,
    arrivals: u64,
    departures: u64,
    /// When the last received bytes came, which all those unread take, as
    /// Linux's `tcp_try_coalesce` gives a segment joined to the unread one
    /// before it its time.
    stamp: Option<u64>,
    /// What limits the memory it holds, and what it counts there: whole
    /// pages of the bytes received and of those to send, and of the room
    /// kept for a piece its driver is about to read.
    memory: Option<Arc<dyn Memory>>,
    held: usize,
    kept: usize,
    /// What was lent for the bytes received, which then count nothing
    /// ([`Memory::lend`]).
    lent: usize,
    /// Its driver could not give it what came for want of memory.
    starved: bool,
    /// A read or a poll has found nothing since the last bytes came.
    looked: bool,
}

type Waker = Arc<dyn Fn() + Send + Sync>;
type StreamWaker = Arc<dyn Fn(Event) + Send + Sync>;
/// The real time, in nanoseconds since the epoch, that stamps what comes.
pub type Clock = Arc<dyn Fn() -> Option<u64> + Send + Sync>;

/// A TCP connection the guest opened: its phase, addresses and buffers.
pub struct Stream {
    this: Weak<Stream>,
    peer: SocketAddr,
    state: Mutex<State>,
    waker: Mutex<Option<StreamWaker>>,
    driver: Mutex<Option<Arc<dyn Driver>>>,
    clock: Mutex<Option<Clock>>,
    /// Whether the driver may place bytes at the time the host's network
    /// stack got them ([`Self::set_arrival_times`]).
    arrival_times: AtomicBool,
    /// Native drivers wait on this with the state lock.
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) signal: std::sync::Condvar,
}

impl State {
    /// What is left of the window the sender last heard of.
    fn window_left(&self) -> usize {
        let end = self.told_at + self.told as u64;
        usize::try_from(end.saturating_sub(self.came)).unwrap_or(usize::MAX)
    }
    /// The window to offer now, as Linux chooses it. While less than half
    /// the buffer is free, the free room is cut to the scale's steps, and
    /// none is offered if that is less than a segment or than a sixteenth
    /// of the buffer. With a scale the window is the room rounded up to a
    /// step; without one, whole segments of it, unless the window last
    /// offered is within a segment of the room, or a segment fills the
    /// buffer and half of it more is free.
    fn choose(&self) -> usize {
        let full = self.receive_limit;
        let mut room = full.saturating_sub(self.received.len());
        let segment = self.segment.min(full);
        if segment == 0 {
            return 0;
        }
        let step = 1usize << self.scale;
        if room < full / 2 {
            room -= room % step;
            if room < full / 16 || room < segment {
                return 0;
            }
        }
        if self.scale > 0 {
            return room.next_multiple_of(step);
        }
        let last = self.told;
        if last + segment <= room || last > room {
            room - room % segment
        } else if segment == full && room > last + full / 2 {
            room
        } else {
            last
        }
    }
}
impl State {
    /// The window to offer with `tcp_shrink_window` on: the free room cut
    /// to the scale's steps, and none while less than half the buffer is
    /// free and that is less than a segment, a sixteenth of the buffer, or
    /// a step. It may end before the one offered before.
    fn shrunk(&self) -> usize {
        let full = self.receive_limit;
        let segment = self.segment.min(full);
        if segment == 0 {
            return 0;
        }
        let step = 1usize << self.scale;
        let mut room = full.saturating_sub(self.received.len());
        room -= room % step;
        if room < full / 2 && (room < full / 16 || room < segment || room < step) {
            return 0;
        }
        room
    }
}
/// `bytes` in whole pages.
const fn pages(bytes: usize) -> usize {
    bytes.div_ceil(PAGE) * PAGE
}
impl State {
    /// What it counts of its memory now, with `more` bytes to send.
    fn counts(&self, more: usize) -> usize {
        let received = if self.lent > 0 {
            0
        } else {
            pages(self.received.len() + self.kept)
        };
        received + pages(self.sending.len() + more)
    }
    /// Counts what it holds now, more or less than before: bytes gone, or
    /// those the loopback moved here from the sender's.
    fn recount(&mut self) {
        let Some(memory) = &self.memory else { return };
        if self.lent > 0 && self.received.is_empty() && self.kept == 0 {
            memory.repay(std::mem::take(&mut self.lent));
        }
        let now = self.counts(0);
        if now < self.held {
            memory.give(self.held - now);
        } else if now > self.held {
            memory.take_past(now - self.held);
        }
        self.held = now;
    }
    /// Counts what it will hold, `now`, if that fits.
    fn fits(&mut self, now: usize) -> bool {
        let Some(memory) = &self.memory else {
            return true;
        };
        if now > self.held && !memory.take(now - self.held) {
            return false;
        }
        if now < self.held {
            memory.give(self.held - now);
        }
        self.held = now;
        true
    }
    /// Keeps memory for up to `want` bytes to come from the host, no more
    /// than the buffer has room for, and says for how many: fewer near the
    /// limit; at it one piece for a stream with nothing to read whose
    /// reader has looked, out of what all streams share, so that a reader
    /// always goes on; else none. The kernel never takes more from the host
    /// than counts, or is lent.
    fn keep(&mut self, want: usize) -> usize {
        let room = self.receive_limit.saturating_sub(self.received.len());
        let want = want.min(room);
        let Some(memory) = self.memory.clone() else {
            return want;
        };
        self.starved = false;
        if want <= self.kept {
            return want;
        }
        // What was lent is read before more comes.
        if self.lent == 0 {
            let before = self.kept;
            for piece in [PIECE, PIECE / 4, PAGE] {
                let piece = piece.min(want);
                self.kept = piece;
                if self.fits(self.counts(0)) {
                    return piece;
                }
            }
            self.kept = before;
            let piece = want.min(PIECE);
            if self.received.is_empty() && self.looked && memory.lend(piece) {
                self.lent = piece;
                self.kept = piece;
                self.recount();
                return piece;
            }
        }
        if want > 0 {
            self.starved = true;
        }
        0
    }
}
impl Drop for State {
    fn drop(&mut self) {
        if let Some(memory) = &self.memory {
            memory.give(self.held);
            memory.repay(self.lent);
        }
    }
}
impl Stream {
    /// A stream connecting to `peer`, for a driver to take.
    #[must_use]
    pub fn new(peer: SocketAddr) -> Arc<Self> {
        Arc::new_cyclic(|this| Self {
            this: Weak::clone(this),
            peer,
            state: Mutex::new(State {
                phase: Phase::Connecting,
                local: None,
                received: VecDeque::new(),
                received_end: false,
                sending: VecDeque::new(),
                queued_in_all: 0,
                receive_limit: BUFFER,
                send_limit: BUFFER,
                told: 0,
                told_at: 0,
                came: 0,
                scale: 0,
                segment: BUFFER,
                shrink: None,
                send_shut: false,
                closed: false,
                arrivals: 0,
                departures: 0,
                stamp: None,
                memory: None,
                held: 0,
                kept: 0,
                lent: 0,
                starved: false,
                looked: false,
            }),
            waker: Mutex::new(None),
            driver: Mutex::new(None),
            clock: Mutex::new(None),
            arrival_times: AtomicBool::new(false),
            #[cfg(not(target_arch = "wasm32"))]
            signal: std::sync::Condvar::new(),
        })
    }
    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }
    /// The most bytes the stream holds to send and received, [`BUFFER`]
    /// each until set. A larger limit lets the guest write or the driver
    /// deliver more at once.
    pub fn set_limits(&self, send: usize, receive: usize) {
        {
            let mut s = self.lock();
            s.send_limit = send;
            s.receive_limit = receive;
        }
        self.kick();
    }
    /// Counts the bytes it holds, both ways, in `memory`: a write that does
    /// not fit is `ENOMEM`, and bytes from the host wait there until they do.
    pub fn set_memory(&self, memory: Arc<dyn Memory>) {
        let mut s = self.lock();
        s.memory = Some(memory);
        s.recount();
    }
    /// There may be memory again for what its driver could not give it
    /// ([`Memory::starved`]).
    pub fn relieve(&self) {
        // A receiver that found no memory holds this until it waits.
        drop(self.lock());
        self.kick();
    }
    /// A read or a poll found nothing here: a driver that waits for memory
    /// may now have a piece lent ([`State::keep`]).
    fn look(&self, mut s: MutexGuard<'_, State>) {
        let wake = s.starved && !s.looked;
        s.looked = true;
        drop(s);
        if wake {
            self.kick();
        }
    }
    /// The driver the kernel tells of its changes.
    pub fn set_driver(&self, driver: Arc<dyn Driver>) {
        *self.driver.lock().unwrap_or_else(PoisonError::into_inner) = Some(driver);
    }
    /// What stamps the bytes as they come, which [`Self::read_stamped`]
    /// gives back. Bytes that came before it are stamped now, as the
    /// driver may deliver them as soon as the stream opens.
    pub fn set_clock(&self, clock: Clock) {
        *self.clock.lock().unwrap_or_else(PoisonError::into_inner) = Some(Arc::clone(&clock));
        let mut s = self.lock();
        if s.stamp.is_none() && !s.received.is_empty() {
            s.stamp = clock();
        }
    }
    /// Lets the driver place bytes at the time the host's network stack got
    /// them, where it can tell ([`Self::receive_arrived`]): only where the
    /// guest's clocks run with the host's real time, which a test host's
    /// virtual clock does not ([`crate::Host::clocks_are_real`]). Until
    /// then, bytes are placed as the driver reads them.
    pub fn set_arrival_times(&self, on: bool) {
        self.arrival_times.store(on, Ordering::SeqCst);
    }
    /// Whether [`Self::set_arrival_times`] allowed arrival times.
    pub fn arrival_times(&self) -> bool {
        self.arrival_times.load(Ordering::SeqCst)
    }
    /// What the driver calls after each change it makes, with the change.
    pub fn set_waker(&self, waker: Arc<dyn Fn(Event) + Send + Sync>) {
        *self.waker.lock().unwrap_or_else(PoisonError::into_inner) = Some(waker);
    }
    fn wake(&self, event: Event) {
        #[cfg(not(target_arch = "wasm32"))]
        self.signal.notify_all();
        let waker = self
            .waker
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clone();
        if let Some(waker) = waker {
            waker(event);
        }
    }
    fn kick(&self) {
        #[cfg(not(target_arch = "wasm32"))]
        self.signal.notify_all();
        let driver = self
            .driver
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clone();
        if let Some(driver) = driver {
            driver.kick();
        }
    }

    // The kernel's side.

    #[must_use]
    pub fn peer(&self) -> SocketAddr {
        self.peer
    }
    #[must_use]
    pub fn phase(&self) -> Phase {
        self.lock().phase
    }
    /// The host's address of the connection, once it is open.
    #[must_use]
    pub fn local(&self) -> Option<SocketAddr> {
        self.lock().local
    }
    /// Reads received bytes, keeping them with `peek`. `EAGAIN` while none
    /// have come; 0 at the end of input; the error of a failed connection.
    pub fn read(&self, buf: &mut [u8], peek: bool) -> Result<usize, Errno> {
        self.read_stamped(buf, peek).map(|(n, _)| n)
    }
    /// [`Self::read`], with the time the bytes read came, as Linux's
    /// `tcp_recvmsg` gives that of the segment it read from, even with an
    /// empty read; none at the end of input.
    pub fn read_stamped(&self, buf: &mut [u8], peek: bool) -> Result<(usize, Option<u64>), Errno> {
        let mut s = self.lock();
        if !s.received.is_empty() {
            let n = buf.len().min(s.received.len());
            for (to, from) in buf.iter_mut().zip(s.received.iter()) {
                *to = *from;
            }
            let stamp = s.stamp;
            if !peek {
                s.received.drain(..n);
                s.recount();
                let starved = s.starved;
                // A read tells the sender of the window it opens only once
                // that is at least twice what is left of the one it last
                // heard of, so that a slow reader does not open the window
                // a little at a time; until then the sender waits, or its
                // probe asks.
                let left = s.window_left();
                let grown = s.choose() >= left.saturating_mul(2);
                drop(s);
                if grown || starved {
                    self.kick();
                }
            }
            return Ok((n, stamp));
        }
        match s.phase {
            Phase::Failed(e) => Err(e),
            _ if s.received_end => Ok((0, None)),
            _ => {
                self.look(s);
                Err(Errno::EAGAIN)
            }
        }
    }
    /// Queues bytes to send: `EAGAIN` while connecting or full, `EPIPE`
    /// once this side is shut down, the error of a failed connection,
    /// `ENOMEM` where its memory has no room for them ([`Self::set_memory`]).
    pub fn write(&self, buf: &[u8]) -> Result<usize, Errno> {
        self.write_ended(buf).map(|(n, _)| n)
    }
    /// [`Self::write`], which also gives where the bytes it queued end in
    /// all this stream has queued to send, as one write sees it however
    /// others go at once.
    pub fn write_ended(&self, buf: &[u8]) -> Result<(usize, u64), Errno> {
        let mut s = self.lock();
        if let Phase::Failed(e) = s.phase {
            return Err(e);
        }
        if s.send_shut || s.closed {
            return Err(Errno::EPIPE);
        }
        let room = s.send_limit.saturating_sub(s.sending.len());
        if s.phase == Phase::Connecting || room == 0 {
            return Err(Errno::EAGAIN);
        }
        let n = buf.len().min(room);
        let now = s.counts(n);
        if !s.fits(now) {
            return Err(Errno::ENOMEM);
        }
        s.sending.extend(&buf[..n]);
        s.queued_in_all += n as u64;
        let end = s.queued_in_all;
        drop(s);
        self.kick();
        Ok((n, end))
    }
    /// Ends this side's sending once what is queued has gone.
    pub fn shutdown_write(&self) {
        self.lock().send_shut = true;
        self.kick();
    }
    /// Ends the guest's use of the stream; the driver sends what is queued
    /// and then closes the connection.
    pub fn close(&self) {
        self.lock().closed = true;
        self.kick();
    }
    #[must_use]
    pub fn readiness(&self) -> Readiness {
        let s = self.lock();
        let failed = matches!(s.phase, Phase::Failed(_));
        let open = s.phase == Phase::Open;
        // A write takes any room, but the stream reads as writable only
        // once the room is at least half of what waits to be sent, as
        // Linux's `tcp_poll` asks (`sk_stream_is_writeable`): an
        // acknowledgement of a little does not wake a writer.
        let waits = s.sending.len();
        let room = s.send_limit.saturating_sub(waits);
        let ready = Readiness {
            readable: !s.received.is_empty() || s.received_end || failed,
            writable: failed || (open && (s.send_shut || (room > 0 && room >= waits / 2))),
            read_closed: s.received_end || failed,
            write_closed: s.send_shut || s.closed,
            failed,
            arrivals: s.arrivals,
            departures: s.departures,
        };
        if s.starved && !ready.readable {
            self.look(s);
        }
        ready
    }
    /// The bytes waiting to be read and waiting to be sent.
    #[must_use]
    pub fn queued(&self) -> (usize, usize) {
        let s = self.lock();
        (s.received.len(), s.sending.len())
    }
    /// Passes `TCP_NODELAY` to the driver.
    pub fn set_nodelay(&self, on: bool) {
        let driver = self
            .driver
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clone();
        if let Some(driver) = driver {
            driver.set_nodelay(on);
        }
    }

    // The driver's side.

    /// The connection is open, from the host's address `local`.
    pub fn connected(&self, local: Option<SocketAddr>) {
        {
            let mut s = self.lock();
            if s.phase != Phase::Connecting {
                return;
            }
            s.phase = Phase::Open;
            s.local = local;
            s.departures += 1;
        }
        self.wake(Event::Connected);
    }
    /// The connection could not be made, or broke.
    pub fn fail(&self, error: Errno) {
        {
            let mut s = self.lock();
            if matches!(s.phase, Phase::Failed(_)) {
                return;
            }
            s.phase = Phase::Failed(error);
            s.sending.clear();
            s.kept = 0;
            s.recount();
            s.arrivals += 1;
            s.departures += 1;
        }
        self.wake(Event::Failed);
    }
    /// How many more received bytes the stream takes now.
    #[must_use]
    pub fn room(&self) -> usize {
        let s = self.lock();
        s.receive_limit.saturating_sub(s.received.len())
    }
    /// How many more received bytes a window may bring before what comes
    /// is dropped: the room, and less than a step of the window's scale
    /// past it, which a window rounded up to the steps may offer and
    /// Linux's memory has room for.
    #[must_use]
    pub fn room_rounded(&self) -> usize {
        let s = self.lock();
        let room = s.receive_limit.saturating_sub(s.received.len());
        room + (1 << s.scale) - 1
    }
    /// The window the sender is told, past the bytes received, for
    /// segments of `segment` bytes: see [`State::choose`]. It never ends
    /// before the one told before, though that may pass the free room
    /// after a smaller `SO_RCVBUF`; what then does not fit is dropped as
    /// it comes, for the sender to send again ([`Self::room_rounded`]). With `tcp_shrink_window` on and a scale, it is
    /// [`State::shrunk`] instead.
    pub fn advertise(&self, segment: usize) -> usize {
        let mut s = self.lock();
        s.segment = segment;
        let shrinks = s.scale > 0
            && s.shrink
                .as_ref()
                .is_some_and(|shrink| shrink.load(Ordering::SeqCst));
        let window = if shrinks {
            s.shrunk()
        } else {
            let left = s.window_left();
            let window = s.choose();
            if window < left {
                left.next_multiple_of(1 << s.scale)
            } else {
                window
            }
        };
        s.told = window;
        s.told_at = s.came;
        window
    }
    /// Sets the receive window's scale the connection's handshake offered.
    pub fn set_window_scale(&self, scale: u8) {
        self.lock().scale = scale.min(14);
    }
    /// Sets the switch, `tcp_shrink_window`, that lets the window shrink.
    pub fn set_shrink(&self, shrink: Arc<AtomicBool>) {
        self.lock().shrink = Some(shrink);
    }
    /// Bytes that came did not fit and were dropped: the window the sender
    /// heard of is forgotten, so the next is chosen afresh and none is
    /// kept for it, as Linux's acknowledgement then offers none
    /// (`ICSK_ACK_NOMEM`).
    pub fn refuse(&self) {
        let mut s = self.lock();
        s.told = 0;
        s.told_at = s.came;
    }
    /// Adds received bytes, stamped with the clock's time; returns how
    /// many fitted.
    pub fn receive(&self, bytes: &[u8]) -> usize {
        self.receive_late(bytes, 0)
    }
    /// [`Self::receive`] of bytes that came `ago` nanoseconds before now.
    pub fn receive_late(&self, bytes: &[u8], ago: u64) -> usize {
        self.take_in(bytes, ago, false)
    }
    /// [`Self::receive_late`] of bytes whose first came to the host at
    /// `first` on its monotonic clock, as a driver that notes when bytes
    /// came, before the stream has room for them, tells: their waiters are
    /// woken as at that time ([`Event::ReceivedAt`]).
    pub fn receive_arrived(&self, bytes: &[u8], ago: u64, first: u64) -> usize {
        let n = self.put_in(bytes, ago, false);
        if n > 0 {
            self.wake(Event::ReceivedAt(first));
        }
        n
    }
    /// [`Self::receive_late`] of bytes a driver has already taken in for
    /// the stream, as the loopback's segments have: all of them, past the
    /// limit if need be, as Linux takes a segment that comes while nothing
    /// waits to be read (`sk_forced_mem_schedule`).
    pub fn receive_all_late(&self, bytes: &[u8], ago: u64) -> usize {
        self.take_in(bytes, ago, true)
    }
    fn take_in(&self, bytes: &[u8], ago: u64, all: bool) -> usize {
        let n = self.put_in(bytes, ago, all);
        if n > 0 {
            self.wake(Event::Received);
        }
        n
    }
    /// Adds what fits of `bytes` (all of them with `all`), stamped `ago`
    /// nanoseconds before now; wakes no one.
    fn put_in(&self, bytes: &[u8], ago: u64, all: bool) -> usize {
        let clock = self
            .clock
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clone();
        let mut s = self.lock();
        let mut n = 0;
        if all {
            n = bytes.len();
            s.received.extend(bytes);
            s.kept = 0;
            s.recount();
        }
        // Piece by piece, as long as there is memory: the driver waits to be
        // kicked with what is left.
        let mut told = false;
        while n < bytes.len() {
            let kept = s.keep(bytes.len() - n);
            if kept > 0 {
                s.received.extend(&bytes[n..n + kept]);
                n += kept;
                s.kept = 0;
                s.recount();
            } else if told || !self.starves(&s) {
                break;
            } else {
                told = true;
            }
        }
        s.looked &= n == 0;
        s.came += n as u64;
        if n > 0 {
            s.arrivals += 1;
            // Read under the lock, so a later delivery's time is the
            // one kept; a failed clock keeps the stamp there was.
            s.stamp = clock
                .and_then(|clock| clock())
                .map(|now| now.saturating_sub(ago))
                .or(s.stamp);
        }
        n
    }
    /// Tells its memory that it is `starved`, if it is, for what is given
    /// back from then on to kick its driver; whether it did.
    fn starves(&self, s: &State) -> bool {
        let memory = s.memory.as_ref().filter(|_| s.starved);
        if let Some(memory) = memory {
            memory.starved(Weak::clone(&self.this));
        }
        memory.is_some()
    }
    /// The peer ended its side. It wakes every waiter, both ways, as
    /// Linux's `tcp_fin` wakes them with no key (`sk_state_change`): an
    /// edge-triggered wait for output alone hears it too.
    pub fn end(&self) {
        {
            let mut s = self.lock();
            s.kept = 0;
            s.recount();
            s.received_end = true;
            s.arrivals += 1;
            s.departures += 1;
        }
        self.wake(Event::Ended);
    }
    /// Takes up to `max` queued bytes to send.
    pub fn take(&self, max: usize) -> Vec<u8> {
        let taken: Vec<u8> = {
            let mut s = self.lock();
            let n = max.min(s.sending.len());
            let taken = s.sending.drain(..n).collect();
            s.recount();
            if n > 0 {
                s.departures += 1;
            }
            taken
        };
        if !taken.is_empty() {
            self.wake(Event::Sent);
        }
        taken
    }
    /// Up to `max` of the bytes queued to send, from `at` on, which stay.
    pub fn waiting(&self, at: usize, max: usize) -> Vec<u8> {
        let s = self.lock();
        let end = at.saturating_add(max).min(s.sending.len());
        s.sending.range(at.min(end)..end).copied().collect()
    }
    /// Whether nothing is queued and the guest has shut its sending down,
    /// and whether it has closed the stream.
    #[must_use]
    pub fn finished(&self) -> (bool, bool) {
        let s = self.lock();
        (s.sending.is_empty() && s.send_shut, s.closed)
    }

    /// For a native driver's sender: waits for bytes to send, for the
    /// shutdown (unless `shut` says it was seen) or for the close, once
    /// what is queued has gone.
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn wait_to_send(&self, shut: bool) -> Sending {
        let mut s = self.lock();
        loop {
            if matches!(s.phase, Phase::Failed(_)) {
                return Sending::Closed;
            }
            if !s.sending.is_empty() {
                let n = s.sending.len().min(64 * 1024);
                let bytes = s.sending.drain(..n).collect();
                s.recount();
                s.departures += 1;
                drop(s);
                self.wake(Event::Sent);
                return Sending::Bytes(bytes);
            }
            if s.closed {
                return Sending::Closed;
            }
            if s.send_shut && !shut {
                return Sending::Shut;
            }
            s = self.signal.wait(s).unwrap_or_else(PoisonError::into_inner);
        }
    }
    /// For a native driver's receiver: waits for room for received bytes;
    /// `None` once the guest has closed the stream or it failed.
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn wait_for_room(&self) -> Option<usize> {
        let mut s = self.lock();
        loop {
            if s.closed || matches!(s.phase, Phase::Failed(_)) {
                return None;
            }
            let room = s.receive_limit.saturating_sub(s.received.len());
            if room > 0 {
                return Some(room);
            }
            s = self.signal.wait(s).unwrap_or_else(PoisonError::into_inner);
        }
    }
    /// Whether what it holds is limited ([`Self::set_memory`]).
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn limited(&self) -> bool {
        self.lock().memory.is_some()
    }
    /// For a native driver's receiver that has bytes to read: waits for
    /// memory to be kept for up to `want` of them, and says for how many;
    /// `None` once the guest has closed the stream or it failed.
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn wait_for_memory(&self, want: usize) -> Option<usize> {
        let mut s = self.lock();
        let mut told = false;
        loop {
            if s.closed || matches!(s.phase, Phase::Failed(_)) {
                return None;
            }
            let n = s.keep(want);
            if n > 0 {
                return Some(n);
            }
            // It looks once more after it has told: what was given back
            // before that kicks nobody.
            if !told && self.starves(&s) {
                told = true;
                continue;
            }
            told = false;
            s = self.signal.wait(s).unwrap_or_else(PoisonError::into_inner);
        }
    }
}

/// What a native driver's sender is to do next.
#[cfg(not(target_arch = "wasm32"))]
pub(crate) enum Sending {
    Bytes(Vec<u8>),
    Shut,
    Closed,
}

/// A name lookup the host answers in its own time.
pub struct Lookup {
    state: Mutex<LookupState>,
}
#[derive(Default)]
struct LookupState {
    result: Option<Result<Vec<IpAddr>, Errno>>,
    wakers: Vec<Waker>,
}
impl Lookup {
    #[must_use]
    pub fn new() -> Arc<Self> {
        Arc::new(Self {
            state: Mutex::default(),
        })
    }
    /// Adds what is called once the host has the answer; `false`, and
    /// nothing added, when it has it already.
    pub fn add_waker(&self, waker: Arc<dyn Fn() + Send + Sync>) -> bool {
        let mut state = self.state.lock().unwrap_or_else(PoisonError::into_inner);
        if state.result.is_some() {
            return false;
        }
        state.wakers.push(waker);
        true
    }
    /// The answer: the addresses (none for a name that does not exist), or
    /// the error that kept the host from finding them.
    pub fn finish(&self, result: Result<Vec<IpAddr>, Errno>) {
        let wakers = {
            let mut state = self.state.lock().unwrap_or_else(PoisonError::into_inner);
            state.result = Some(result);
            std::mem::take(&mut state.wakers)
        };
        for waker in wakers {
            waker();
        }
    }
    /// The answer, once it has come.
    #[must_use]
    pub fn result(&self) -> Option<Result<Vec<IpAddr>, Errno>> {
        self.state
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .result
            .clone()
    }
}

/// The errno of a host network error, as Linux numbers it.
#[must_use]
pub fn errno_from_net(error: &std::io::Error) -> Errno {
    use std::io::ErrorKind as K;
    Errno(match error.kind() {
        K::ConnectionRefused => 111,
        K::ConnectionReset => 104,
        K::ConnectionAborted => 103,
        K::NotConnected => 107,
        K::AddrInUse => 98,
        K::AddrNotAvailable => 99,
        K::TimedOut => 110,
        K::HostUnreachable => 113,
        K::NetworkUnreachable => 101,
        K::NetworkDown => 100,
        K::BrokenPipe => 32,
        K::PermissionDenied => 13,
        _ => 5,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    fn counted(stream: &Stream) -> Arc<AtomicUsize> {
        let wakes = Arc::new(AtomicUsize::new(0));
        let seen = Arc::clone(&wakes);
        stream.set_waker(Arc::new(move |_| {
            seen.fetch_add(1, Ordering::SeqCst);
        }));
        wakes
    }

    /// A limit of `max` bytes, with `allowance` more to lend.
    struct Limit {
        max: usize,
        used: AtomicUsize,
        allowance: usize,
        lent: AtomicUsize,
        starved: AtomicUsize,
    }
    impl Limit {
        fn new(max: usize, allowance: usize) -> Arc<Self> {
            Arc::new(Self {
                max,
                used: AtomicUsize::new(0),
                allowance,
                lent: AtomicUsize::new(0),
                starved: AtomicUsize::new(0),
            })
        }
        fn counts(&self) -> (usize, usize) {
            (
                self.used.load(Ordering::SeqCst),
                self.lent.load(Ordering::SeqCst),
            )
        }
    }
    impl Memory for Limit {
        fn take(&self, bytes: usize) -> bool {
            let fits = self.used.load(Ordering::SeqCst) + bytes <= self.max;
            if fits {
                self.take_past(bytes);
            }
            fits
        }
        fn take_past(&self, bytes: usize) {
            self.used.fetch_add(bytes, Ordering::SeqCst);
        }
        fn give(&self, bytes: usize) {
            self.used.fetch_sub(bytes, Ordering::SeqCst);
        }
        fn lend(&self, bytes: usize) -> bool {
            let has = self.lent.load(Ordering::SeqCst) + bytes <= self.allowance;
            if has {
                self.lent.fetch_add(bytes, Ordering::SeqCst);
            }
            has
        }
        fn repay(&self, bytes: usize) {
            self.lent.fetch_sub(bytes, Ordering::SeqCst);
        }
        fn starved(&self, _: Weak<Stream>) {
            self.starved.fetch_add(1, Ordering::SeqCst);
        }
    }
    struct Kicks(AtomicUsize);
    impl Driver for Kicks {
        fn kick(&self) {
            self.0.fetch_add(1, Ordering::SeqCst);
        }
    }
    fn open_under(limit: &Arc<Limit>) -> Arc<Stream> {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        stream.set_memory(Arc::clone(limit) as Arc<dyn Memory>);
        stream.connected(None);
        stream
    }

    #[test]
    fn a_stream_counts_whole_pages_of_what_it_holds() {
        let limit = Limit::new(3 * PAGE, 0);
        let stream = open_under(&limit);
        assert_eq!(limit.counts(), (0, 0));
        assert_eq!(stream.write(b"x"), Ok(1));
        assert_eq!(stream.write(&[7; PAGE - 1]), Ok(PAGE - 1));
        assert_eq!(limit.counts(), (PAGE, 0));
        assert_eq!(stream.receive(&[7; PAGE + 1]), PAGE + 1);
        assert_eq!(limit.counts(), (3 * PAGE, 0));
        // Nothing of a write that does not fit is queued.
        assert_eq!(stream.write(b"x"), Err(Errno::ENOMEM));
        assert_eq!(stream.queued(), (PAGE + 1, PAGE));
        assert_eq!(limit.counts(), (3 * PAGE, 0));
        // A peek leaves it, a read gives it back.
        assert_eq!(stream.read(&mut [0; 2], true), Ok(2));
        assert_eq!(limit.counts(), (3 * PAGE, 0));
        assert_eq!(stream.read(&mut [0; 1], false), Ok(1));
        assert_eq!(limit.counts(), (2 * PAGE, 0));
        assert_eq!(stream.take(PAGE).len(), PAGE);
        assert_eq!(limit.counts(), (PAGE, 0));
        // What the loopback moves here counts past the limit.
        stream.receive_all_late(&[7; 4 * PAGE], 0);
        assert_eq!(limit.counts(), (5 * PAGE, 0));
        drop(stream);
        assert_eq!(limit.counts(), (0, 0));
    }

    #[test]
    fn a_stream_takes_all_that_there_is_memory_for() {
        let limit = Limit::new(1000 * PAGE, 0);
        let stream = open_under(&limit);
        assert_eq!(stream.receive(&[7; 2 * PIECE + 1]), 2 * PIECE + 1);
        assert_eq!(limit.starved.load(Ordering::SeqCst), 0);
        // Told of what it could not take, its driver is kicked for it.
        let limit = Limit::new(6 * PAGE, 0);
        let stream = open_under(&limit);
        assert_eq!(stream.receive(&[7; 2 * PIECE]), 6 * PAGE);
        assert_eq!(limit.starved.load(Ordering::SeqCst), 1);
    }

    /// Memory another gives back just before it hears who waits for some.
    struct Late(std::sync::atomic::AtomicBool);
    impl Memory for Late {
        fn take(&self, bytes: usize) -> bool {
            bytes == 0 || self.0.load(Ordering::SeqCst)
        }
        fn take_past(&self, _: usize) {}
        fn give(&self, _: usize) {}
        fn lend(&self, _: usize) -> bool {
            false
        }
        fn repay(&self, _: usize) {}
        fn starved(&self, _: Weak<Stream>) {
            self.0.store(true, Ordering::SeqCst);
        }
    }
    #[test]
    fn memory_given_back_as_a_stream_starts_to_wait_is_found() {
        let open = || {
            let stream = Stream::new("127.0.0.1:80".parse().unwrap());
            stream.set_memory(Arc::new(Late(false.into())));
            stream.connected(None);
            stream
        };
        assert_eq!(open().receive(b"late"), 4);
        #[cfg(not(target_arch = "wasm32"))]
        {
            let (tell, told) = std::sync::mpsc::channel();
            let stream = open();
            std::thread::spawn(move || tell.send(stream.wait_for_memory(4)));
            let kept = told.recv_timeout(std::time::Duration::from_secs(10));
            assert_eq!(kept, Ok(Some(4)));
        }
    }
    #[test]
    fn a_relief_waits_for_a_receiver_about_to_wait() {
        let kicks = Arc::new(Kicks(AtomicUsize::new(0)));
        let stream = open_under(&Limit::new(0, 0));
        stream.set_driver(Arc::clone(&kicks) as Arc<dyn Driver>);
        let looking = stream.lock();
        let relieved = {
            let stream = Arc::clone(&stream);
            std::thread::spawn(move || stream.relieve())
        };
        std::thread::sleep(std::time::Duration::from_millis(50));
        assert_eq!(kicks.0.load(Ordering::SeqCst), 0);
        drop(looking);
        relieved.join().unwrap();
        assert_eq!(kicks.0.load(Ordering::SeqCst), 1);
    }

    #[test]
    fn a_waiting_reader_is_lent_a_piece_at_the_limit() {
        let limit = Limit::new(0, PIECE + 100);
        let kicks = Arc::new(Kicks(AtomicUsize::new(0)));
        let kicked = || kicks.0.swap(0, Ordering::SeqCst);
        let stream = open_under(&limit);
        stream.set_driver(Arc::clone(&kicks) as Arc<dyn Driver>);
        let bytes = vec![7; 2 * PIECE];
        // Nobody reads: it waits at the host.
        assert_eq!(stream.receive(&bytes), 0);
        assert_eq!(limit.starved.load(Ordering::SeqCst), 1);
        assert_eq!(kicked(), 0);
        // One who finds nothing has the driver try again, once.
        let mut read = vec![0; PIECE];
        assert_eq!(stream.read(&mut read, false), Err(Errno::EAGAIN));
        assert_eq!(kicked(), 1);
        assert_eq!(stream.read(&mut read, false), Err(Errno::EAGAIN));
        assert_eq!(kicked(), 0);
        assert_eq!(stream.receive(&bytes), PIECE);
        assert_eq!(limit.counts(), (0, PIECE));
        // One piece at a time, and as many as the allowance has.
        assert_eq!(stream.receive(&bytes), 0);
        let other = open_under(&limit);
        assert_eq!(other.read(&mut read, false), Err(Errno::EAGAIN));
        assert_eq!(other.receive(&bytes), 0);
        assert_eq!(other.receive(&bytes[..100]), 100);
        assert_eq!(limit.counts(), (0, PIECE + 100));
        // Read, it is given back, and the driver tries again.
        assert_eq!(stream.read(&mut read, false), Ok(PIECE));
        assert_eq!(limit.counts(), (0, 100));
        assert_eq!(kicked(), 1);
        // A poll that finds nothing waits for it as well, once bytes wait.
        assert_eq!(stream.receive(&bytes[..10]), 0);
        assert_eq!(kicked(), 0);
        assert!(!stream.readiness().readable);
        assert_eq!(kicked(), 1);
        assert_eq!(stream.receive(&bytes[..10]), 10);
        assert_eq!(limit.counts(), (0, 110));
        drop(other);
        assert_eq!(limit.counts(), (0, 10));
        drop(stream);
        assert_eq!(limit.counts(), (0, 0));
    }

    #[test]
    fn a_stream_waits_to_connect_then_carries_bytes_both_ways() {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        let wakes = counted(&stream);
        assert_eq!(stream.write(b"x"), Err(Errno::EAGAIN));
        assert_eq!(stream.read(&mut [0; 4], false), Err(Errno::EAGAIN));
        assert!(!stream.readiness().writable);
        stream.connected(Some("127.0.0.1:5000".parse().unwrap()));
        assert_eq!(stream.phase(), Phase::Open);
        assert_eq!(stream.local(), Some("127.0.0.1:5000".parse().unwrap()));
        assert!(stream.readiness().writable);
        assert_eq!(stream.write(b"hello"), Ok(5));
        assert_eq!(stream.queued(), (0, 5));
        assert_eq!(stream.take(3), b"hel");
        assert_eq!(stream.take(9), b"lo");
        assert_eq!(stream.receive(b"abc"), 3);
        let mut buf = [0; 2];
        assert_eq!(stream.read(&mut buf, true), Ok(2));
        assert_eq!(stream.read(&mut buf, false), Ok(2));
        assert_eq!(&buf, b"ab");
        assert_eq!(stream.read(&mut buf, false), Ok(1));
        assert_eq!(stream.read(&mut buf, false), Err(Errno::EAGAIN));
        stream.end();
        assert!(stream.readiness().read_closed);
        assert_eq!(stream.read(&mut buf, false), Ok(0));
        assert!(wakes.load(Ordering::SeqCst) >= 5);
    }

    /// A full stream reads as writable again only once the room is at
    /// least half of what waits, though a write takes any room.
    #[test]
    fn a_full_stream_is_writable_once_a_third_is_free() {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        stream.connected(None);
        assert_eq!(stream.write(&vec![7; BUFFER]), Ok(BUFFER));
        assert!(!stream.readiness().writable);
        let _ = stream.take(BUFFER / 4);
        assert!(!stream.readiness().writable);
        assert_eq!(stream.write(b"x"), Ok(1));
        let _ = stream.take(BUFFER / 8);
        assert!(stream.readiness().writable);
    }

    /// The window offered: whole segments without a scale, the room
    /// rounded up to a step with one, none while less than half the buffer
    /// and less than a segment is free, and never less than what is left
    /// of the one offered before.
    #[test]
    fn the_window_offered_follows_linux_steps() {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        stream.connected(None);
        stream.set_limits(BUFFER, 10000);
        assert_eq!(stream.advertise(3000), 9000);
        assert_eq!(stream.receive(&[0; 9000]), 9000);
        // 1000 free and 0 left: none.
        assert_eq!(stream.advertise(3000), 0);
        let mut buf = [0; 9000];
        assert_eq!(stream.read(&mut buf[..3000], false), Ok(3000));
        // 4000 free, less than half but more than a segment: one.
        assert_eq!(stream.advertise(3000), 3000);
        assert_eq!(stream.read(&mut buf[..2000], false), Ok(2000));
        assert_eq!(stream.advertise(3000), 6000);
        // Bytes that come take from the window, which does not shrink.
        assert_eq!(stream.receive(&[0; 1000]), 1000);
        assert_eq!(stream.advertise(3000), 5000);
        // With a scale of 3, less than half free is cut to 8 bytes.
        let scaled = Stream::new("127.0.0.1:80".parse().unwrap());
        scaled.connected(None);
        scaled.set_limits(BUFFER, 10000);
        scaled.set_window_scale(3);
        assert_eq!(scaled.receive(&[0; 6003]), 6003);
        assert_eq!(scaled.advertise(3000), 3992);
        // A smaller buffer set later keeps the window offered; with
        // `tcp_shrink_window` and a scale, the window shrinks to the room,
        // cut to the scale's steps.
        let kept = Stream::new("127.0.0.1:80".parse().unwrap());
        kept.connected(None);
        kept.set_limits(BUFFER, 10000);
        kept.set_window_scale(3);
        assert_eq!(kept.advertise(1000), 10000);
        kept.set_limits(BUFFER, 6003);
        assert_eq!(kept.advertise(1000), 10000);
        let on = Arc::new(AtomicBool::new(true));
        kept.set_shrink(Arc::clone(&on));
        assert_eq!(kept.advertise(1000), 6000);
        // Less than half free, and less than a segment: none.
        assert_eq!(kept.receive(&[0; 5000]), 5000);
        assert_eq!(kept.advertise(2000), 0);
        // A drop forgets the window told: without shrinking, the next is
        // chosen afresh.
        on.store(false, Ordering::SeqCst);
        kept.refuse();
        assert_eq!(kept.advertise(2000), 0);
        // What a driver has taken in is all kept, past the limit.
        assert_eq!(kept.receive(&[0; 7000]), 1003);
        assert_eq!(kept.receive_all_late(&[0; 7000], 0), 7000);
    }

    #[test]
    fn a_write_ends_where_all_queued_so_far_ends() {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        assert_eq!(stream.write_ended(b"x"), Err(Errno::EAGAIN));
        stream.connected(None);
        assert_eq!(stream.write_ended(b"hello"), Ok((5, 5)));
        assert_eq!(stream.take(3), b"hel");
        assert_eq!(stream.write(b"abc"), Ok(3));
        assert_eq!(stream.write_ended(b"de"), Ok((2, 10)));
        // A write past the room queues and counts what fits; a full
        // buffer takes none.
        let big = vec![7; BUFFER];
        assert_eq!(
            stream.write_ended(&big),
            Ok((BUFFER - 7, BUFFER as u64 + 3))
        );
        assert_eq!(stream.write_ended(b"x"), Err(Errno::EAGAIN));
    }

    #[test]
    fn buffers_hold_at_most_their_size() {
        let stream = Stream::new("127.0.0.1:80".parse().unwrap());
        stream.connected(None);
        let big = vec![7; BUFFER + 10];
        assert_eq!(stream.write(&big), Ok(BUFFER));
        assert_eq!(stream.write(b"x"), Err(Errno::EAGAIN));
        assert!(!stream.readiness().writable);
        assert_eq!(stream.receive(&big), BUFFER);
        assert_eq!(stream.room(), 0);
        assert_eq!(stream.receive(b"x"), 0);
    }

    #[test]
    fn shutdown_close_and_failure() {
        let stream = Stream::new("[::1]:80".parse().unwrap());
        stream.connected(None);
        stream.write(b"ab").unwrap();
        stream.shutdown_write();
        assert_eq!(stream.write(b"c"), Err(Errno::EPIPE));
        assert_eq!(stream.finished(), (false, false));
        stream.take(2);
        assert_eq!(stream.finished(), (true, false));
        stream.close();
        assert_eq!(stream.finished(), (true, true));
        stream.fail(Errno(104));
        assert_eq!(stream.read(&mut [0], false), Err(Errno(104)));
        assert_eq!(stream.write(b"x"), Err(Errno(104)));
        let ready = stream.readiness();
        assert!(ready.readable && ready.writable && ready.failed && ready.read_closed);
    }

    #[test]
    fn a_lookup_answers_once_the_host_has() {
        let lookup = Lookup::new();
        let wakes = Arc::new(AtomicUsize::new(0));
        let seen = Arc::clone(&wakes);
        for _ in 0..2 {
            let seen = Arc::clone(&seen);
            assert!(lookup.add_waker(Arc::new(move || {
                seen.fetch_add(1, Ordering::SeqCst);
            })));
        }
        assert_eq!(lookup.result(), None);
        lookup.finish(Ok(vec!["192.0.2.1".parse().unwrap()]));
        assert!(!lookup.add_waker(Arc::new(|| {})));
        assert_eq!(
            lookup.result(),
            Some(Ok(vec!["192.0.2.1".parse().unwrap()]))
        );
        assert_eq!(wakes.load(Ordering::SeqCst), 2);
    }

    #[test]
    fn host_network_errors_take_linux_numbers() {
        use std::io::{Error, ErrorKind};
        for (kind, errno) in [
            (ErrorKind::ConnectionRefused, 111),
            (ErrorKind::ConnectionReset, 104),
            (ErrorKind::TimedOut, 110),
            (ErrorKind::Other, 5),
        ] {
            assert_eq!(errno_from_net(&Error::from(kind)), Errno(errno));
        }
    }
    #[test]
    fn reads_give_the_time_the_last_bytes_came() {
        use std::sync::atomic::{AtomicU64, Ordering};
        let stream = Stream::new(SocketAddr::from(([127, 0, 0, 1], 1)));
        let now = Arc::new(AtomicU64::new(1));
        let time = Arc::clone(&now);
        stream.set_clock(Arc::new(move || Some(time.load(Ordering::SeqCst))));
        stream.receive(b"ab");
        now.store(2, Ordering::SeqCst);
        stream.receive(b"cde");
        // The unread bytes all take the time the last came, an empty read
        // too.
        let mut buf = [0; 8];
        assert_eq!(stream.read_stamped(&mut buf[..1], true), Ok((1, Some(2))));
        assert_eq!(stream.read_stamped(&mut [], false), Ok((0, Some(2))));
        assert_eq!(stream.read_stamped(&mut buf[..2], false), Ok((2, Some(2))));
        now.store(3, Ordering::SeqCst);
        stream.receive(b"f");
        assert_eq!(stream.read_stamped(&mut buf, false), Ok((4, Some(3))));
        assert_eq!(&buf[..4], b"cdef");
        stream.end();
        assert_eq!(stream.read_stamped(&mut buf, false), Ok((0, None)));
    }
    #[test]
    fn bytes_before_the_clock_take_its_time_and_a_failed_clock_keeps_a_stamp() {
        use std::sync::atomic::{AtomicU64, Ordering};
        let stream = Stream::new(SocketAddr::from(([127, 0, 0, 1], 1)));
        stream.receive(b"ab");
        let now = Arc::new(AtomicU64::new(5));
        let time = Arc::clone(&now);
        stream.set_clock(Arc::new(move || {
            Some(time.load(Ordering::SeqCst)).filter(|&t| t != 0)
        }));
        let mut buf = [0; 8];
        assert_eq!(stream.read_stamped(&mut buf[..1], false), Ok((1, Some(5))));
        now.store(0, Ordering::SeqCst);
        stream.receive(b"c");
        assert_eq!(stream.read_stamped(&mut buf, false), Ok((2, Some(5))));
    }

    #[test]
    fn bytes_that_came_earlier_wake_with_their_time_and_are_stamped_then() {
        let stream = Stream::new(SocketAddr::from(([127, 0, 0, 1], 1)));
        let events = Arc::new(Mutex::new(Vec::new()));
        let seen = Arc::clone(&events);
        stream.set_waker(Arc::new(move |event| {
            seen.lock().unwrap().push(event);
        }));
        stream.set_clock(Arc::new(|| Some(10_000)));
        stream.set_limits(BUFFER, 2);
        // The first came at 7 000 on the monotonic clock, the last 1 000
        // before now on the realtime one.
        assert_eq!(stream.receive_arrived(b"abc", 1_000, 7_000), 2);
        assert_eq!(*events.lock().unwrap(), [Event::ReceivedAt(7_000)]);
        let mut buf = [0; 8];
        assert_eq!(stream.read_stamped(&mut buf, false), Ok((2, Some(9_000))));
        // None fits: no one is woken.
        stream.set_limits(BUFFER, 0);
        assert_eq!(stream.receive_arrived(b"c", 0, 8_000), 0);
        assert_eq!(events.lock().unwrap().len(), 1);
    }
}
