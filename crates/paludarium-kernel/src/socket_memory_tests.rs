//! What sockets hold against the memory limit (`limits.memory`), through
//! the system call interface.
use super::*;
use crate::socket_memory;
use paludarium_mmu::MemoryMeter;

const SENDTO: u64 = 44;
const RECVFROM: u64 = 45;
const CLOSE: u64 = 3;
const MSG_PEEK: u64 = 2;
const NONBLOCK: u64 = 0x800;
/// More than any of these sockets holds here.
const PLENTY: u64 = 1 << 30;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Kind {
    Unix(u64),
    Udp,
    Tcp,
}
const KINDS: [Kind; 5] = [
    Kind::Unix(1),
    Kind::Unix(2),
    Kind::Unix(5),
    Kind::Udp,
    Kind::Tcp,
];

fn limited(allow: &[&str], max: u64) -> (Fixture, Arc<MemoryMeter>) {
    let f = network_fixture(allow);
    let meter = Arc::new(MemoryMeter::new(max));
    f.kernel.count_sockets(Arc::clone(&meter));
    (f, meter)
}
/// A sender and its receiver, connected, neither blocking.
fn connected(f: &mut Fixture, kind: Kind) -> (u64, u64) {
    match kind {
        Kind::Unix(kind) => pair(f, 53, [1, kind | NONBLOCK, 0, DATA, 0, 0]),
        Kind::Udp => {
            let to = f.ret(41, [2, 2 | NONBLOCK, 0, 0, 0, 0]);
            inet_address(f, DATA + 0x100, [127, 0, 0, 1], 0);
            assert_eq!(f.ret(49, [to, DATA + 0x100, 16, 0, 0, 0]), 0);
            let name = name_of(f, 51, to);
            let from = f.ret(41, [2, 2 | NONBLOCK, 0, 0, 0, 0]);
            let port = u16::from_be_bytes([name[2], name[3]]);
            inet_address(f, DATA + 0x100, [127, 0, 0, 1], port);
            assert_eq!(f.ret(42, [from, DATA + 0x100, 16, 0, 0, 0]), 0);
            (from, to)
        }
        Kind::Tcp => {
            let (listener, port) = loopback_listener(f, 5);
            let from = loopback_client(f, port);
            let to = f.ret(288, [listener, 0, 0, NONBLOCK, 0, 0]);
            assert_eq!(f.ret(CLOSE, [listener, 0, 0, 0, 0, 0]), 0);
            assert_eq!(f.ret(72, [from, 4, NONBLOCK, 0, 0, 0]), 0);
            (from, to)
        }
    }
}
fn send(f: &mut Fixture, fd: u64, len: u64) -> u64 {
    f.ret(SENDTO, [fd, DATA + 0x1000, len, 0, 0, 0])
}
fn receive_bytes(f: &mut Fixture, fd: u64, len: u64, flags: u64) -> u64 {
    f.ret(RECVFROM, [fd, DATA + 0x2000, len, flags, 0, 0])
}
/// Whether a send of `len` bytes ends the process.
fn send_ends(f: &mut Fixture, fd: u64, len: u64) -> bool {
    match f.next(SENDTO, [fd, DATA + 0x1000, len, 0, 0, 0]) {
        Next::Resume => false,
        next => {
            assert_eq!(next, Next::Exit(ExitStatus::Signaled(9)));
            true
        }
    }
}

#[test]
fn a_send_that_does_not_fit_the_memory_limit_ends_its_process() {
    for kind in KINDS {
        let (mut f, meter) = limited(&[], PLENTY);
        let (from, _to) = connected(&mut f, kind);
        assert_eq!(meter.used(), 0, "{kind:?}");
        assert_eq!(send(&mut f, from, 1000), 1000);
        let one = meter.used();
        assert!(one >= 1000, "{kind:?}: {one}");

        // What it takes and no more fits.
        let (mut f, meter) = limited(&[], one);
        let (from, _to) = connected(&mut f, kind);
        assert_eq!(send(&mut f, from, 1000), 1000);
        assert_eq!(meter.used(), one, "{kind:?}");
        assert!(send_ends(&mut f, from, 4000), "{kind:?}");
        assert_eq!(meter.used(), one, "{kind:?}");
        // It is told once.
        assert!(!socket_memory::take_over());

        let (mut f, meter) = limited(&[], one - 1);
        let (from, _to) = connected(&mut f, kind);
        assert!(send_ends(&mut f, from, 1000), "{kind:?}");
        assert_eq!(meter.used(), 0, "{kind:?}");
    }
}

#[test]
fn what_leaves_a_socket_counts_no_more() {
    for kind in KINDS {
        let (mut f, meter) = limited(&[], PLENTY);
        let (from, to) = connected(&mut f, kind);
        for _ in 0..3 {
            assert_eq!(send(&mut f, from, 1000), 1000);
        }
        let held = meter.used();
        assert!(held >= 3000, "{kind:?}: {held}");
        // Neither a peek nor another descriptor counts it again, nor does
        // closing that one give it back.
        assert_eq!(receive_bytes(&mut f, to, 1000, MSG_PEEK), 1000);
        assert_eq!(meter.used(), held, "{kind:?}");
        let copy = f.ret(32, [to, 0, 0, 0, 0, 0]);
        assert_eq!(meter.used(), held, "{kind:?}");
        assert_eq!(f.ret(CLOSE, [copy, 0, 0, 0, 0, 0]), 0);
        assert_eq!(meter.used(), held, "{kind:?}");
        // Nor does a fork, or that child's end.
        assert!((f.ret(57, [0; 6]) as i64) > 0);
        assert_eq!(meter.used(), held, "{kind:?}");
        drop(f.kernel.take_child());
        assert_eq!(meter.used(), held, "{kind:?}");
        for _ in 0..3 {
            assert_eq!(receive_bytes(&mut f, to, 1000, 0), 1000);
        }
        assert_eq!(meter.used(), 0, "{kind:?}");

        // Closed unread, it goes with the sockets.
        assert_eq!(send(&mut f, from, 1000), 1000);
        assert!(meter.used() > 0);
        assert_eq!(f.ret(CLOSE, [to, 0, 0, 0, 0, 0]), 0);
        assert_eq!(f.ret(CLOSE, [from, 0, 0, 0, 0, 0]), 0);
        assert_eq!(meter.used(), 0, "{kind:?}");
    }
}

#[test]
fn a_netlink_socket_at_the_memory_limit_is_as_one_with_a_full_buffer() {
    let (mut f, meter) = limited(&[], 0);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    // RTM_GETLINK, a dump.
    let len = netlink_request(&f, DATA + 0x1000, 18, 0x301, 1, &[0; 16]);
    assert_eq!(send(&mut f, fd, len), len);
    assert_eq!(meter.used(), 0);
    assert_eq!(
        receive_bytes(&mut f, fd, 0x1000, 0),
        Errno(105).to_syscall_return()
    );
}

#[test]
fn what_the_host_has_waits_for_room_under_the_memory_limit() {
    let (mut f, meter) = limited(&["127.0.0.1"], 8192);
    let fd = f.ret(41, [2, 1 | NONBLOCK, 0, 0, 0, 0]);
    inet_address(&f, DATA + 0x100, [127, 0, 0, 1], 80);
    assert_eq!(
        f.ret(42, [fd, DATA + 0x100, 16, 0, 0, 0]),
        Errno(115).to_syscall_return()
    );
    let stream = f.host.streams.lock().unwrap()[0].clone();
    stream.connected(None);
    // As much as fits, and nobody ends for the rest.
    let bytes = [7; 20_000];
    let mut given = 0;
    loop {
        let n = stream.receive(&bytes[given..]);
        if n == 0 {
            break;
        }
        given += n;
    }
    assert_eq!(given, 8192);
    assert_eq!(meter.used(), 8192);
    // A read makes room for as much.
    assert_eq!(receive_bytes(&mut f, fd, 0x1000, 0), 0x1000);
    assert_eq!(meter.used(), 0x1000);
    assert_eq!(stream.receive(&bytes[given..]), 0x1000);
    // The guest's own sends count beside what waits, and end it.
    assert!(send_ends(&mut f, fd, 1));
}

#[test]
fn what_nobody_sent_ends_nobody() {
    assert_eq!(
        socket_memory::for_nobody(socket_memory::over),
        Errno::ENOMEM
    );
    assert!(!socket_memory::take_over());
    assert_eq!(socket_memory::over(), Errno::ENOMEM);
    assert!(socket_memory::take_over());
    assert!(!socket_memory::take_over());
}

#[test]
fn a_send_of_the_session_before_ends_nobody_on_the_same_host_thread() {
    let (mut f, _meter) = limited(&[], PLENTY);
    let (from, _to) = connected(&mut f, KINDS[0]);
    // The process that sent it ended before it was told.
    assert_eq!(socket_memory::over(), Errno::ENOMEM);
    f.kernel.enter_thread(f.thread.tid);
    assert_eq!(
        f.next(SENDTO, [from, DATA + 0x1000, 1, 0, 0, 0]),
        Next::Resume
    );
}
